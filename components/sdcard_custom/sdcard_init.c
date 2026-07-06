#include "sdcard_init.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/gpio.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "sd_pwr_ctrl_by_on_chip_ldo.h"
#include "sd_pwr_ctrl_interface.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

static const char *TAG_SDCARD = "sdcard_init";

/* esp_hosted 在 constructor 里 esp_hosted_init() → SDIO 已 sdmmc_host_init()；IDF6+ 不能再申请整颗主机。
 * host.init/deinit 对 VFS 用 noop（与 host_sdcard_with_hosted 一致）；在 unmount **之后** 再 sdmmc_host_deinit_slot(0)，
 * 避免 VFS 在 call_host_deinit 阶段触发整颗 controller 删除路径（见 SD_HOST sd_host_del_sdmmc_controller 报错）。 */
#if CONFIG_ESP_HOSTED_SDIO_HOST_INTERFACE && (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0))
#define SDCARD_HOSTED_SHARE_SDMMC_HOST 1
#else
#define SDCARD_HOSTED_SHARE_SDMMC_HOST 0
#endif

#if SDCARD_HOSTED_SHARE_SDMMC_HOST
static esp_err_t sdcard_sdmmc_host_init_noop(void)
{
    return ESP_OK;
}

static esp_err_t sdcard_sdmmc_host_deinit_noop(void)
{
    return ESP_OK;
}

/** 仅释放 SD 卡 slot 0；勿 sdmmc_host_deinit()。在 FAT unmount 完成后再调用。 */
static void sdcard_release_slot0_after_unmount(void)
{
    esp_err_t r = sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_0);
    if (r != ESP_OK && r != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG_SDCARD, "sdmmc_host_deinit_slot(0): %s", esp_err_to_name(r));
    }
}
#endif

#define SDCARD_MOUNT_MAX 96

static sdmmc_card_t *s_sdcard_card;
static char s_sdcard_mount[SDCARD_MOUNT_MAX];
/* 片上 LDO 供电 */
#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
static sd_pwr_ctrl_handle_t s_sdcard_pwr_ctrl_handle;
/* true if this module called sd_pwr_ctrl_new_on_chip_ldo (must del on unmount); false if using board-registered shared handle */
static bool s_sdcard_ldo_owned_by_module;
/* 由 main/app_ldo_init 等预先占用同一 LDO 通道时注册，避免二次 acquire 失败 */
static sd_pwr_ctrl_handle_t s_board_shared_ldo;
#endif

#if CONFIG_EXAMPLE_SD_CD_ENABLE && (CONFIG_EXAMPLE_PIN_SD_CD >= 0)

static SemaphoreHandle_t s_sd_hotplug_mutex;
static char s_hotplug_mount[SDCARD_MOUNT_MAX];
static bool s_hotplug_started;

/* 判断 CD/DET 引脚电平是否插入 */
static inline bool sdcard_cd_level_is_inserted(int level)
{
#if CONFIG_EXAMPLE_SD_CD_INSERTED_LOW
    return (level == 0);
#else
    return (level != 0);
#endif
}

/* 配置 CD/DET 引脚 */
static void sdcard_cd_gpio_setup(void)
{
    const int pin = CONFIG_EXAMPLE_PIN_SD_CD;
    gpio_reset_pin((gpio_num_t)pin);
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
#if CONFIG_EXAMPLE_SD_CD_INSERTED_LOW
    gpio_pullup_en((gpio_num_t)pin);
    gpio_pulldown_dis((gpio_num_t)pin);
#else
    gpio_pulldown_en((gpio_num_t)pin);
    gpio_pullup_dis((gpio_num_t)pin);
#endif
}

/* 读取 CD/DET 引脚电平 */
static bool sdcard_cd_raw_inserted(void)
{
    return sdcard_cd_level_is_inserted(gpio_get_level((gpio_num_t)CONFIG_EXAMPLE_PIN_SD_CD));
}

/* 上电瞬间去抖：多数采样一致则认为稳定（CD/DET 引脚电平） */
static bool sdcard_cd_boot_stable_inserted(void)
{
    int low = 0;
    int high = 0;
    for (int i = 0; i < 10; i++) {
        vTaskDelay(pdMS_TO_TICKS(5));
        if (gpio_get_level((gpio_num_t)CONFIG_EXAMPLE_PIN_SD_CD)) {
            high++;
        } else {
            low++;
        }
    }
#if CONFIG_EXAMPLE_SD_CD_INSERTED_LOW
    return low > high;
#else
    return high > low;
#endif
}

/* 热插拔任务：监控 CD/DET 引脚电平，当插入/拔出 SD 卡时，自动挂载/卸载 SD 卡 */
static void sdcard_hotplug_task(void *arg)
{
    (void)arg;
    bool reported_inserted = sdcard_is_ready();
    int mismatch_ticks = 0;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(100));
        const bool phy = sdcard_cd_raw_inserted();
        if (phy == reported_inserted) {
            mismatch_ticks = 0;
            continue;
        }
        mismatch_ticks++;
        if (mismatch_ticks < 5) {
            continue;
        }
        mismatch_ticks = 0;

        if (xSemaphoreTake(s_sd_hotplug_mutex, pdMS_TO_TICKS(2000)) != pdTRUE) {
            ESP_LOGW(TAG_SDCARD, "SD hotplug: mutex timeout, skip this edge");
            reported_inserted = sdcard_is_ready();
            continue;
        }

        if (phy) {
            if (!sdcard_is_ready()) {
                esp_err_t e = sdcard_init(s_hotplug_mount);
                if (e != ESP_OK) {
                    ESP_LOGW(TAG_SDCARD, "SD hotplug: mount failed: %s", esp_err_to_name(e));
                }
            }
        } else {
            if (sdcard_is_ready()) {
                esp_err_t e = sdcard_deinit(NULL, NULL);
                if (e != ESP_OK) {
                    ESP_LOGW(TAG_SDCARD, "SD hotplug: unmount failed: %s", esp_err_to_name(e));
                }
            }
        }
        xSemaphoreGive(s_sd_hotplug_mutex);

        /* 以实际挂载状态为准，便于 mount 失败后仍能再次尝试插卡 */
        reported_inserted = sdcard_is_ready();
    }
}
void sdcard_hotplug_monitor_start(const char *mount_point)
{
    if (!mount_point || mount_point[0] == '\0') {
        return;
    }
    if (s_hotplug_started) {
        return;
    }

    strncpy(s_hotplug_mount, mount_point, sizeof(s_hotplug_mount) - 1);
    s_hotplug_mount[sizeof(s_hotplug_mount) - 1] = '\0';

    if (s_sd_hotplug_mutex == NULL) {
        s_sd_hotplug_mutex = xSemaphoreCreateMutex();
    }
    if (s_sd_hotplug_mutex == NULL) {
        ESP_LOGE(TAG_SDCARD, "SD hotplug: mutex create failed");
        return;
    }

    sdcard_cd_gpio_setup();

    BaseType_t ok = xTaskCreatePinnedToCore(
        sdcard_hotplug_task,
        "sd_hotplug",
        4096,
        NULL,
        5,
        NULL,
        tskNO_AFFINITY);
    if (ok != pdPASS) {
        ESP_LOGE(TAG_SDCARD, "SD hotplug: task create failed");
        return;
    }
    s_hotplug_started = true;
    ESP_LOGI(TAG_SDCARD, "SD hotplug monitor on GPIO %d (inserted=%s)",
             CONFIG_EXAMPLE_PIN_SD_CD,
             CONFIG_EXAMPLE_SD_CD_INSERTED_LOW ? "LOW" : "HIGH");
}
#else
void sdcard_hotplug_monitor_start(const char *mount_point)
{
    (void)mount_point;
}

#endif /* CONFIG_EXAMPLE_SD_CD_ENABLE && (CONFIG_EXAMPLE_PIN_SD_CD >= 0) */

void sdcard_register_shared_ldo_handle(sd_pwr_ctrl_handle_t h)
{
#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
    s_board_shared_ldo = h;
#else
    (void)h;
#endif
}

esp_err_t sdcard_init(const char *mount_point)
{
/* 使能片上 LDO 供电 */
#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
    sd_pwr_ctrl_handle_t pwr_ctrl_handle = NULL;
    bool ldo_owned_here = false;
    /* 使用共用 LDO */
    if (s_board_shared_ldo != NULL) {
        pwr_ctrl_handle = s_board_shared_ldo;
        esp_err_t ret = sd_pwr_ctrl_set_io_voltage(pwr_ctrl_handle, 3300);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG_SDCARD, "SDMMC: set LDO voltage failed (shared handle): %s", esp_err_to_name(ret));
            return ret;
        }
        ESP_LOGI(TAG_SDCARD, "SDMMC: use board shared on-chip LDO handle (no second acquire)");
    } else {
        /* 创建新 LDO */
        sd_pwr_ctrl_ldo_config_t ldo_config = {
            .ldo_chan_id = CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_IO_ID,
        };
        esp_err_t ret = sd_pwr_ctrl_new_on_chip_ldo(&ldo_config, &pwr_ctrl_handle);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG_SDCARD, "Failed to create a new on-chip LDO power control driver");
            return ret;
        }
        ESP_ERROR_CHECK(sd_pwr_ctrl_set_io_voltage(pwr_ctrl_handle, 3300));
        ldo_owned_here = true;
    }
#endif

    if (!mount_point || mount_point[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_sdcard_card != NULL) {
        return ESP_ERR_INVALID_STATE;
    }

#if CONFIG_EXAMPLE_SD_CD_ENABLE && (CONFIG_EXAMPLE_PIN_SD_CD >= 0)
    sdcard_cd_gpio_setup();
    if (!sdcard_cd_boot_stable_inserted()) {
        ESP_LOGW(TAG_SDCARD, "SD CD: no card (GPIO %d, inserted=%s level)",
                 CONFIG_EXAMPLE_PIN_SD_CD,
                 CONFIG_EXAMPLE_SD_CD_INSERTED_LOW ? "LOW" : "HIGH");
        return ESP_ERR_NOT_FOUND;
    }
#endif

    esp_err_t ret;

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {
#ifdef CONFIG_EXAMPLE_FORMAT_IF_MOUNT_FAILED
        .format_if_mount_failed = true,
#else
        .format_if_mount_failed = false,
#endif
        .max_files = 5,
        .allocation_unit_size = 16 * 1024
    };

    sdmmc_card_t *card = NULL;
    ESP_LOGI(TAG_SDCARD, "Initializing SD card, mount point: %s", mount_point);
    ESP_LOGI(TAG_SDCARD, "Using SDMMC peripheral");

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    /* P4 双 slot：SD 卡固定 slot 0；ESP-Hosted WiFi SDIO 为 slot 1（sdkconfig: CONFIG_ESP_HOSTED_SDIO_SLOT）。
     * 与 components/esp_hosted/examples/host_sdcard_with_hosted 一致。 */
    host.slot = SDMMC_HOST_SLOT_0;

#if CONFIG_EXAMPLE_SDMMC_SPEED_HS
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
#elif CONFIG_EXAMPLE_SDMMC_SPEED_UHS_I_SDR50
    host.max_freq_khz = SDMMC_FREQ_SDR50;
    host.flags &= ~SDMMC_HOST_FLAG_DDR;
#elif CONFIG_EXAMPLE_SDMMC_SPEED_UHS_I_DDR50
    host.max_freq_khz = SDMMC_FREQ_DDR50;
#endif

#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
    host.pwr_ctrl_handle = pwr_ctrl_handle;
#endif

#if SDCARD_HOSTED_SHARE_SDMMC_HOST
    host.init = &sdcard_sdmmc_host_init_noop;
    host.deinit = &sdcard_sdmmc_host_deinit_noop;
    ESP_LOGI(TAG_SDCARD, "SDMMC: share controller with ESP-Hosted SDIO (noop init/deinit; release slot0 after unmount)");
#endif

    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();

#if EXAMPLE_IS_UHS1
    slot_config.flags |= SDMMC_SLOT_FLAG_UHS1;
#endif

#ifdef CONFIG_EXAMPLE_SDMMC_BUS_WIDTH_4
    slot_config.width = 4;
#else
    slot_config.width = 1;
#endif

#ifdef CONFIG_SOC_SDMMC_USE_GPIO_MATRIX
    slot_config.clk = CONFIG_EXAMPLE_PIN_CLK;
    slot_config.cmd = CONFIG_EXAMPLE_PIN_CMD;
    slot_config.d0  = CONFIG_EXAMPLE_PIN_D0;
#ifdef CONFIG_EXAMPLE_SDMMC_BUS_WIDTH_4
    slot_config.d1 = CONFIG_EXAMPLE_PIN_D1;
    slot_config.d2 = CONFIG_EXAMPLE_PIN_D2;
    slot_config.d3 = CONFIG_EXAMPLE_PIN_D3;
#endif
#endif

    slot_config.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    ESP_LOGI(TAG_SDCARD, "Mounting filesystem");
    ret = esp_vfs_fat_sdmmc_mount(mount_point, &host, &slot_config, &mount_config, &card);

    if (ret != ESP_OK) {
#if SDCARD_HOSTED_SHARE_SDMMC_HOST
        /* 挂载失败时可能已占用 slot 0 */
        sdcard_release_slot0_after_unmount();
#endif
#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
        if (pwr_ctrl_handle && ldo_owned_here) {
            (void)sd_pwr_ctrl_del_on_chip_ldo(pwr_ctrl_handle);
        }
#endif
        if (ret == ESP_FAIL) {
            ESP_LOGE(TAG_SDCARD, "Failed to mount filesystem. "
                     "If you want the card to be formatted, set the EXAMPLE_FORMAT_IF_MOUNT_FAILED menuconfig option.");
        } else {
            ESP_LOGE(TAG_SDCARD, "Failed to initialize the card (%s). "
                     "Make sure SD card lines have pull-up resistors in place.", esp_err_to_name(ret));
        }
        return ret;
    }

    ESP_LOGI(TAG_SDCARD, "Filesystem mounted");

    // 打印 SD NAND 基础信息（容量、扇区大小、频率等）
    const uint32_t sector_size = card->csd.sector_size;
    const uint64_t sector_count = (uint64_t)card->csd.capacity;
    const uint64_t capacity_bytes = sector_count * (uint64_t)sector_size;
    const uint64_t capacity_mib = capacity_bytes / (1024ULL * 1024ULL);
    ESP_LOGW(TAG_SDCARD,
             "SD card info: sectors=%" PRIu64 ", sector_size=%" PRIu32 "B, capacity=%" PRIu64 " MiB, max_freq=%d kHz",
             sector_count, sector_size, capacity_mib, card->max_freq_khz);
    sdmmc_card_print_info(stdout, card);

    strncpy(s_sdcard_mount, mount_point, sizeof(s_sdcard_mount) - 1);
    s_sdcard_mount[sizeof(s_sdcard_mount) - 1] = '\0';
    s_sdcard_card = card;
#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
    s_sdcard_pwr_ctrl_handle = pwr_ctrl_handle;
    s_sdcard_ldo_owned_by_module = ldo_owned_here;
#endif

    return ESP_OK;
}

esp_err_t sdcard_deinit(const char *mount_point, sdmmc_card_t *card)
{
    const char *mp = mount_point;
    sdmmc_card_t *c = card;

    if ((!mp || mp[0] == '\0') && s_sdcard_mount[0] != '\0') {
        mp = s_sdcard_mount;
    }
    if (!c) {
        c = s_sdcard_card;
    }
    if (!mp || mp[0] == '\0' || !c) {
        return ESP_ERR_INVALID_STATE;
    }

    esp_err_t err = esp_vfs_fat_sdcard_unmount(mp, c);
    if (err != ESP_OK) {
        ESP_LOGE(TAG_SDCARD, "sdcard unmount failed: %s", esp_err_to_name(err));
        return err;
    }

#if SDCARD_HOSTED_SHARE_SDMMC_HOST
    sdcard_release_slot0_after_unmount();
#endif

#if CONFIG_EXAMPLE_SD_PWR_CTRL_LDO_INTERNAL_IO
    if (s_sdcard_pwr_ctrl_handle) {
        if (s_sdcard_ldo_owned_by_module) {
            ESP_ERROR_CHECK(sd_pwr_ctrl_set_io_voltage(s_sdcard_pwr_ctrl_handle, 500));
            (void)sd_pwr_ctrl_del_on_chip_ldo(s_sdcard_pwr_ctrl_handle);
        }
        /* 共用 LDO：由 app_ldo 持有，拔卡只卸载 FAT，不改整机 LDO 电压 */
        s_sdcard_pwr_ctrl_handle = NULL;
        s_sdcard_ldo_owned_by_module = false;
    }
#endif
    memset(s_sdcard_mount, 0, sizeof(s_sdcard_mount));
    s_sdcard_card = NULL;
    return ESP_OK;
}

bool sdcard_is_ready(void)
{
    return (s_sdcard_card != NULL && s_sdcard_mount[0] != '\0');
}
