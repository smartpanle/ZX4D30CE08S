#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "driver/i2c_master.h"
#include "hal/gpio_hal.h"
#include "esp_log.h"
#include "esp_err.h"
#include <stdint.h>

typedef struct _i2c_port_obj_t {
    int8_t i2c_num;     /* I2C 总线号 */
    int8_t scl;         /* I2C 总线 SCL 引脚 */
    int8_t sda;         /* I2C 总线 SDA 引脚 */
    uint32_t freq;      /* I2C 总线频率 */
    int timeout;        /* I2C 总线超时时间 */
    intptr_t port;      /* I2C 总线上的设备句柄 */
} i2c_port_obj_t;

typedef struct _i2c_device_t {
    i2c_port_obj_t* i2c_port;   /* I2C 端口对象 */
    uint8_t reg_bit;            /* 寄存器地址模式 */
    uint8_t addr;               /* 设备地址 */
    uint8_t closing;            /* 是否正在关闭 */
    uint32_t op_refcnt;         /* 操作引用计数 */
} i2c_device_t;

#define I2C_OK              ESP_OK
#define I2C_FAIL            ESP_FAIL
#define I2C_ERR_INVALID_ARG ESP_ERR_INVALID_ARG
#define I2C_ERR_BUSY        (0x7001)

// used for thread safe
#define I2C_MUTEX_TYPE_T            SemaphoreHandle_t
#define I2C_MUTEX_CREATE()          xSemaphoreCreateRecursiveMutex()
#define I2C_MUTEX_TAKE(x)           xSemaphoreTakeRecursive(x, portMAX_DELAY)
#define I2C_MUTEX_GIVE(x)           xSemaphoreGiveRecursive(x)           

#define I2C_TIMEOUT_MS (100)
#define I2C_DEVICE_TAG "I2C-Dev"

#ifndef I2C_NUM_MAX
#define I2C_NUM_MAX 3
#endif

// #define CONFIG_I2C_DEVICE_DEBUG_INFO
#define CONFIG_I2C_DEVICE_DEBUG_ERROR
// #define CONFIG_I2C_DEVICE_DEBUG_REG

#ifdef CONFIG_I2C_DEVICE_DEBUG_INFO
#define i2c_log_i(format...) ESP_LOGI(I2C_DEVICE_TAG, format)
#else
#define i2c_log_i(format...)
#endif

#ifdef CONFIG_I2C_DEVICE_DEBUG_ERROR
#define i2c_log_e(format...) ESP_LOGE(I2C_DEVICE_TAG, format)
#else
#define i2c_log_e(format...)
#endif

#ifdef CONFIG_I2C_DEVICE_DEBUG_REG
#define i2c_log_reg(buffer, buffer_len) ESP_LOG_BUFFER_HEX(I2C_DEVICE_TAG, buffer, buffer_len)
#else
#define i2c_log_reg(buffer, buffer_len)
#endif

#define I2C_PORT_NO_INIT ((intptr_t)-1)

/* 写入字节数据 */
int i2c_dev_write_bytes(intptr_t i2c_port, uint8_t device_addr, uint32_t reg_addr, uint8_t reg_len, const uint8_t *data, uint16_t length);

/* 读取字节数据 */
int i2c_dev_read_bytes(intptr_t i2c_port, uint8_t device_addr, uint32_t reg_addr, uint8_t reg_len, uint8_t *data, uint16_t length);

/* 更新引脚 */
// return port, if not update, return old port, if err, return -1
intptr_t i2c_dev_update_pins(int i2c_num, i2c_port_obj_t* select_port, i2c_port_obj_t* old_port);

/* 更新频率 */
// return port, if not update, return old port, if err, return -1
intptr_t i2c_dev_update_freq(int i2c_num, i2c_port_obj_t* port_obj);

/* 初始化 */
// return port, if err, return -1
intptr_t i2c_dev_init(int i2c_num, i2c_port_obj_t* port_obj, uint8_t device_addr);

/* 释放 I2C 端口 */
int i2c_dev_deinit(intptr_t i2c_port);

/* 获取 I2C 总线句柄 */
i2c_master_bus_handle_t i2c_dev_get_bus_handle(int i2c_num);
