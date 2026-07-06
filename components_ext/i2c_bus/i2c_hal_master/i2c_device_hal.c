#include <inttypes.h>

#include "i2c_device_hal.h"
#include "i2c_device.h"
#include "driver/i2c_types.h"
#include "string.h"

#define WRITE_DATA_STASH_SIZE 200
#define I2C_DEFAULT_SPEED_HZ 100000

static i2c_master_bus_handle_t g_bus_handle[I2C_NUM_MAX] = {NULL};    // I2C 总线句柄
static i2c_master_dev_handle_t g_dev_handle[I2C_NUM_MAX] = {NULL};    // I2C 设备句柄
static int8_t g_bus_sda[I2C_NUM_MAX] = {0};                           // I2C 总线 SDA 引脚
static int8_t g_bus_scl[I2C_NUM_MAX] = {0};                           // I2C 总线 SCL 引脚
static uint8_t g_dev_addr[I2C_NUM_MAX] = {0};                         // I2C 设备地址
static uint32_t g_dev_speed[I2C_NUM_MAX] = {0};                       // I2C 设备速率

static inline uint32_t i2c_normalize_freq(uint32_t freq)
{
    return freq ? freq : I2C_DEFAULT_SPEED_HZ;
}

/* 查找 I2C 设备句柄对应的 I2C 总线索引 */
static int i2c_dev_find_index_by_handle(intptr_t i2c_port)
{
    /* 遍历 I2C 总线句柄数组，查找与传入句柄匹配的设备句柄 */
    for (int i = 0; i < I2C_NUM_MAX; i++) {
        if (g_dev_handle[i] != NULL && (intptr_t)g_dev_handle[i] == i2c_port) {
            return i;
        }
    }
    return -1;
}

/* 重新创建 I2C 设备句柄 */
static esp_err_t i2c_dev_recreate_handle(int i2c_num, uint8_t device_addr, uint32_t scl_speed_hz)
{
    if (i2c_num < 0 || i2c_num >= I2C_NUM_MAX || g_bus_handle[i2c_num] == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (g_dev_handle[i2c_num] != NULL) {
        /* 移除 I2C 总线上的对应设备 */
        esp_err_t err = i2c_master_bus_rm_device(g_dev_handle[i2c_num]);
        if (err != ESP_OK) {
            return err;
        }
        g_dev_handle[i2c_num] = NULL;
    }
    
    /* I2C 设备配置 */
    i2c_device_config_t i2c_dev_conf = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .scl_speed_hz = scl_speed_hz,
        .device_address = device_addr,
    };
    /* 添加 I2C 设备到 I2C 总线 */
    esp_err_t err = i2c_master_bus_add_device(g_bus_handle[i2c_num], &i2c_dev_conf, &g_dev_handle[i2c_num]);
    if (err != ESP_OK) {
        return err;
    }

    /* 设置 I2C 设备地址和速率 */
    g_dev_addr[i2c_num] = device_addr;
    g_dev_speed[i2c_num] = scl_speed_hz;
    return ESP_OK;
}

/* 初始化 I2C 端口 */
intptr_t i2c_dev_init(int i2c_num, i2c_port_obj_t* port_obj, uint8_t device_addr) {
    /* 检查 I2C 总线号和端口对象是否合法 */
    if (i2c_num < 0 || i2c_num >= I2C_NUM_MAX || port_obj == NULL) {
        return I2C_PORT_NO_INIT;
    }

    /* 归一化频率 */
    uint32_t effective_speed = i2c_normalize_freq(port_obj->freq);

    /* 检查 I2C 总线句柄是否为 NULL */
    if (g_bus_handle[i2c_num] == NULL) {
        /* 初始化 I2C 总线 */
        i2c_master_bus_config_t i2c_bus_config = {
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .i2c_port = i2c_num,
            .scl_io_num = port_obj->scl,
            .sda_io_num = port_obj->sda,
            .glitch_ignore_cnt = 7,
            .flags.enable_internal_pullup = true,
        };
        /* 创建 I2C 总线 */
        if (i2c_new_master_bus(&i2c_bus_config, &g_bus_handle[i2c_num]) != ESP_OK) {
            return I2C_PORT_NO_INIT;
        }
        /* 设置 I2C 总线 SDA 引脚 */
        g_bus_sda[i2c_num] = port_obj->sda;
        /* 设置 I2C 总线 SCL 引脚 */
        g_bus_scl[i2c_num] = port_obj->scl;
    } else {
        /* 检查 I2C 总线 SDA 引脚和 SCL 引脚是否匹配 */
        if (g_bus_sda[i2c_num] != port_obj->sda || g_bus_scl[i2c_num] != port_obj->scl) {
            i2c_log_e("i2c num %d pin mismatch, configured sda=%d scl=%d, request sda=%d scl=%d",
                      i2c_num, g_bus_sda[i2c_num], g_bus_scl[i2c_num], port_obj->sda, port_obj->scl);
            return I2C_PORT_NO_INIT;
        }
    }

    /* 检查 I2C 设备句柄是否为 NULL */
    if (g_dev_handle[i2c_num] == NULL) {
        /* 重新创建 I2C 设备句柄 */
        if (i2c_dev_recreate_handle(i2c_num, device_addr, effective_speed) != ESP_OK) {
            return I2C_PORT_NO_INIT;
        }
    } else if (g_dev_speed[i2c_num] != effective_speed || g_dev_addr[i2c_num] != device_addr) {
        /* 检查 I2C 设备速率/地址是否匹配，不匹配则重建句柄 */
        /* 重新创建 I2C 设备句柄 */
        if (i2c_dev_recreate_handle(i2c_num, device_addr, effective_speed) != ESP_OK) {
            return I2C_PORT_NO_INIT;
        }
    }

    /* 设置 I2C 端口频率 */
    port_obj->freq = effective_speed;
    port_obj->port = (intptr_t)g_dev_handle[i2c_num];
    return port_obj->port;
}

/* 更新 I2C 端口引脚 */
intptr_t i2c_dev_update_pins(int i2c_num, i2c_port_obj_t* select_port, i2c_port_obj_t* old_port) {
    (void)select_port;
    (void)old_port;
    i2c_log_e("i2c num %d does not support runtime pin switch", i2c_num);    // 不支持运行时引脚切换
    return I2C_PORT_NO_INIT;
}

/* 更新 I2C 端口频率 */
intptr_t i2c_dev_update_freq(int i2c_num, i2c_port_obj_t* port_obj) {
    /* 检查 I2C 端口对象是否合法 */
    if (port_obj == NULL || port_obj->port == I2C_PORT_NO_INIT) {
        return I2C_PORT_NO_INIT;
    }

    /* 归一化频率 */
    (void)i2c_num;
    uint32_t effective_speed = i2c_normalize_freq(port_obj->freq);
    /* 查找 I2C 设备句柄对应的 I2C 总线索引 */
    int idx = i2c_dev_find_index_by_handle(port_obj->port);
    if (idx < 0) {
        i2c_log_e("invalid i2c dev handle: 0x%" PRIxPTR, port_obj->port);    // 无效的 I2C 设备句柄
        return I2C_PORT_NO_INIT;
    }

    /* 检查 I2C 设备速率是否匹配 */
    if (g_dev_speed[idx] == effective_speed) {
        return port_obj->port;
    }

    /* 重新创建 I2C 设备句柄 */
    if (i2c_dev_recreate_handle(idx, g_dev_addr[idx], effective_speed) != ESP_OK) {
        return I2C_PORT_NO_INIT;
    }

    /* 设置 I2C 端口频率 */
    port_obj->freq = effective_speed;
    /* 设置 I2C 端口句柄 */
    port_obj->port = (intptr_t)g_dev_handle[idx];
    return port_obj->port;
}

/* 释放 I2C 端口 */
int i2c_dev_deinit(intptr_t i2c_port) {
    // not support now
    (void)i2c_port;
    return -1;
}

// reg len (byte): 0, 1, 2
// data: NULL or data
// return:
int i2c_dev_write_bytes(intptr_t i2c_port, uint8_t device_addr, uint32_t reg_addr, uint8_t reg_len, const uint8_t* data, uint16_t length) {
    if (i2c_port == I2C_PORT_NO_INIT || (length > 0 && data == NULL)) {
        return I2C_FAIL;
    }

    /* 查找 I2C 设备句柄对应的 I2C 总线索引 */
    int idx = i2c_dev_find_index_by_handle(i2c_port);
    if (idx < 0) {
        i2c_log_e("invalid i2c dev handle: 0x%" PRIxPTR, i2c_port);
        return I2C_FAIL;
    }

    /* 检查是否为 I2C 总线扫描 */
    if (reg_len + length == 0) { // i2c_scan
        return i2c_master_probe(g_bus_handle[idx], device_addr, I2C_TIMEOUT_MS) == ESP_OK ? I2C_OK : I2C_FAIL;
    }

    /* 检查 I2C 设备地址是否匹配 */
    if (g_dev_addr[idx] != device_addr) {
        /* 重新创建 I2C 设备句柄 */
        if (i2c_dev_recreate_handle(idx, device_addr, g_dev_speed[idx]) != ESP_OK) {
            return I2C_FAIL;
        }
    }

    /* 获取 I2C 设备句柄 */
    i2c_master_dev_handle_t dev = g_dev_handle[idx];
    /* 检查是否为 I2C 总线扫描 */
    if (reg_len == 0) {
        return i2c_master_transmit(dev, data, length, I2C_TIMEOUT_MS) == ESP_OK ? I2C_OK : I2C_FAIL;
    }

    /* 检查数据缓冲区大小是否足够 */
    if (reg_len + length >= WRITE_DATA_STASH_SIZE) {
        i2c_log_e("data stash size is not enough, reg_len:%d, length:%d, pls used no reg setting", reg_len, length);
        return I2C_FAIL;
    }

    /* 创建数据缓冲区 */
    uint8_t data_stash[WRITE_DATA_STASH_SIZE] = {0};
    memcpy(data_stash, &reg_addr, reg_len);
    memcpy(data_stash + reg_len, data, length);
    /* 发送数据 */
    return i2c_master_transmit(dev, data_stash, reg_len + length, I2C_TIMEOUT_MS) == ESP_OK ? I2C_OK : I2C_FAIL;
}

/* 读取字节数据 */
int i2c_dev_read_bytes(intptr_t i2c_port, uint8_t device_addr, uint32_t reg_addr, uint8_t reg_len, uint8_t* data, uint16_t length) {
    if (i2c_port == I2C_PORT_NO_INIT || (length > 0 && data == NULL)) {
        return I2C_FAIL;
    }

    /* 查找 I2C 设备句柄对应的 I2C 总线索引 */
    int idx = i2c_dev_find_index_by_handle(i2c_port);
    if (idx < 0) {
        i2c_log_e("invalid i2c dev handle: 0x%" PRIxPTR, i2c_port);
        return I2C_FAIL;
    }

    /* 检查 I2C 设备地址是否匹配 */
    if (g_dev_addr[idx] != device_addr) {
        /* 重新创建 I2C 设备句柄 */
        if (i2c_dev_recreate_handle(idx, device_addr, g_dev_speed[idx]) != ESP_OK) {
            return I2C_FAIL;
        }
    }

    /* 获取 I2C 设备句柄 */
    i2c_master_dev_handle_t dev = g_dev_handle[idx];
    /* 检查是否为 I2C 总线扫描 */
    if (reg_len == 0) {
        return i2c_master_receive(dev, data, length, I2C_TIMEOUT_MS) == ESP_OK ? I2C_OK : I2C_FAIL;
    }

    /* 发送数据 */
    return i2c_master_transmit_receive(dev, (uint8_t *)&reg_addr, reg_len, data, length, I2C_TIMEOUT_MS) == ESP_OK ? I2C_OK : I2C_FAIL;
}

/* 获取 I2C 总线句柄 */
i2c_master_bus_handle_t i2c_dev_get_bus_handle(int i2c_num) {
    /* 检查 I2C 总线号是否合法 */
    if (i2c_num < 0 || i2c_num >= I2C_NUM_MAX) {
        return NULL;
    }
    /* 返回 I2C 总线句柄 */
    return g_bus_handle[i2c_num];
}
