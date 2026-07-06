#ifndef SDCARD_INIT_H
#define SDCARD_INIT_H

#pragma once

#include <stdbool.h>
#include "esp_err.h"
#include "sdmmc_cmd.h"
#include "sd_pwr_ctrl_interface.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 初始化 SD 卡并挂载 FATFS 到给定挂载点。
 *
 * @param h 片上 LDO 句柄
 */
void sdcard_register_shared_ldo_handle(sd_pwr_ctrl_handle_t h);

/**
 * @brief 初始化 SD 卡并挂载 FATFS 到给定挂载点。
 *
 * @param mount_point 挂载点路径，例如 "/sdcard"
 * @return ESP_OK 成功，其它为错误码
 */
esp_err_t sdcard_init(const char *mount_point);

/**
 * @brief 卸载 SD 并销毁全局文件锁。
 *
 * @param mount_point 与 sdcard_init 一致；可为 NULL，则使用最近一次 sdcard_init 记录的挂载点
 * @param card        esp_vfs_fat_sdmmc_mount 得到的卡指针；可为 NULL，则使用 sdcard_init 内部保存的指针
 * @return ESP_OK 卸载成功；未挂载过或参数无法解析时返回 ESP_ERR_INVALID_STATE
 */
esp_err_t sdcard_deinit(const char *mount_point, sdmmc_card_t *card);

/**
 * @brief SD 是否处于可用状态（已成功挂载且未卸载）
 */
bool sdcard_is_ready(void);

/**
 * @brief 启动 SD 卡座 CD/DET 热插拔监控（需 menuconfig 打开 CONFIG_EXAMPLE_SD_CD_ENABLE 并配置 CONFIG_EXAMPLE_PIN_SD_CD）
 *
 * @param mount_point 与 sdcard_init 一致
 */
void sdcard_hotplug_monitor_start(const char *mount_point);

#ifdef __cplusplus
}
#endif

#endif