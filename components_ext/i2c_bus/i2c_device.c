#include <inttypes.h>
#include "string.h"
#include "i2c_device_hal.h"
#include "i2c_device.h"

/* I2C 互斥锁 */
static I2C_MUTEX_TYPE_T i2c_mutex[I2C_NUM_MAX];
/* 当前使用的 I2C 端口 */
static i2c_port_obj_t *i2c_port_used[I2C_NUM_MAX] = { NULL };
/* I2C 互斥锁初始化标志 */
static uint8_t s_i2c_mutex_initialized = 0;
/* I2C 互斥锁初始化锁 */
static portMUX_TYPE s_i2c_init_lock = portMUX_INITIALIZER_UNLOCKED;
/* I2C 互斥锁初始化互斥锁缓冲区 */
static StaticSemaphore_t s_i2c_init_mutex_buf;
/* I2C 互斥锁初始化互斥锁 */
static SemaphoreHandle_t s_i2c_init_mutex = NULL;
/* I2C 默认频率 */
#define I2C_DEVICE_DEFAULT_FREQ_HZ 100000

static inline uint32_t i2c_normalize_freq(uint32_t freq)
{
    return freq ? freq : I2C_DEVICE_DEFAULT_FREQ_HZ;
}

static int i2c_init_mutex_get(void)
{
    portENTER_CRITICAL(&s_i2c_init_lock);
    if (s_i2c_init_mutex == NULL) {
        s_i2c_init_mutex = xSemaphoreCreateMutexStatic(&s_i2c_init_mutex_buf);
    }
    portEXIT_CRITICAL(&s_i2c_init_lock);
    return s_i2c_init_mutex ? I2C_OK : I2C_FAIL;
}

/* 初始化 I2C 互斥锁 */
static int i2c_mutex_init_once(void)
{
    /* 判断 I2C 互斥锁是否初始化 */
    if (i2c_init_mutex_get() != I2C_OK) {
        i2c_log_e("Create i2c init mutex failed");
        return I2C_FAIL;
    }

    /* 获取 I2C 互斥锁 */
    xSemaphoreTake(s_i2c_init_mutex, portMAX_DELAY);
    if (s_i2c_mutex_initialized) {
        xSemaphoreGive(s_i2c_init_mutex);
        return I2C_OK;
    }

    /* 初始化 I2C 互斥锁 */
    for (uint8_t i = 0; i < I2C_NUM_MAX; i++) {
        /* 创建对应 I2C 总线的互斥锁 */
        i2c_mutex[i] = I2C_MUTEX_CREATE();
        if (i2c_mutex[i] == NULL) {
            i2c_log_e("Create i2c mutex[%d] failed", i);
            for (uint8_t j = 0; j < i; j++) {
                if (i2c_mutex[j]) {
                    vSemaphoreDelete(i2c_mutex[j]);
                    i2c_mutex[j] = NULL;
                }
            }
            xSemaphoreGive(s_i2c_init_mutex);
            return I2C_FAIL;
        }
    }
    /* 设置 I2C 互斥锁初始化标志 */
    s_i2c_mutex_initialized = 1;
    /* 释放 I2C 互斥锁 */
    xSemaphoreGive(s_i2c_init_mutex);
    return I2C_OK;
}

/* 分配 I2C 设备对象 */
I2CDevice_t i2c_malloc_device(int i2c_num, int8_t sda, int8_t scl, uint32_t freq, uint8_t device_addr) {
    /* 检查 I2C 总线号是否合法 */
    if (i2c_num < 0 || i2c_num >= I2C_NUM_MAX) {
        i2c_log_e("Invalid i2c num: %d (range: 0 ~ %d)", i2c_num, I2C_NUM_MAX - 1);
        return NULL;
    }
    /* 检查设备地址是否合法 */
    if (device_addr > 0x7F) {
        i2c_log_e("Invalid i2c addr: 0x%02x (7-bit expected)", device_addr);
        return NULL;
    }

    /* 初始化各 I2C 总线的互斥锁（只需要初始化一次） */
    if (i2c_mutex_init_once() != I2C_OK) {
        return NULL;
    }

    /* 分配 I2C 端口对象 */
    i2c_port_obj_t* new_device_port = (i2c_port_obj_t *)malloc(sizeof(i2c_port_obj_t));
    if (new_device_port == NULL) {
        return NULL;
    }

    /* 设置 I2C 端口对象 */
    new_device_port->sda = sda;                         // 设置 I2C 端口对象的 SDA 引脚
    new_device_port->scl = scl;                         // 设置 I2C 端口对象的 SCL 引脚
    new_device_port->freq = i2c_normalize_freq(freq);   // 设置 I2C 端口对象的频率
    new_device_port->i2c_num = i2c_num;                 // 设置 I2C 端口对象的 I2C 总线号
    new_device_port->timeout = -1;                      // 设置 I2C 端口对象的超时时间为 -1（永久超时）
    new_device_port->port = I2C_PORT_NO_INIT;           // 设置 I2C 端口对象的端口为未初始化

    /* 分配 I2C 设备对象 */
    i2c_device_t* device = (i2c_device_t *)malloc(sizeof(i2c_device_t));
    if (device == NULL) {
        free(new_device_port);
        return NULL;
    }
    /* 设置 I2C 设备对象 */
    device->i2c_port = new_device_port;       // 设置 I2C 端口对象
    device->addr = device_addr;               // 设置设备地址
    device->reg_bit = I2C_REG_8BIT;           // 默认使用 8 位寄存器地址模式
    device->closing = 0;                      // 初始化时设备未关闭
    device->op_refcnt = 0;                    // 初始化时设备未被使用

    i2c_log_i("New device malloc, scl: %d, sda: %d, freq: %"PRIx32" HZ",
        device->i2c_port->scl, device->i2c_port->sda, device->i2c_port->freq);

    return (I2CDevice_t)device;
}

/* 进入 I2C 设备操作（这部分会获取对应 I2C 总线互斥锁） */
static int i2c_device_op_enter(i2c_device_t *device)
{
    /* 检查设备对象是否合法 */
    if (device == NULL || device->i2c_port == NULL) {
        i2c_log_e("Invalid device object");
        return I2C_ERR_INVALID_ARG;
    }
    /* 检查 I2C 总线号是否合法 */
    if (device->i2c_port->i2c_num < 0 || device->i2c_port->i2c_num >= I2C_NUM_MAX) {
        i2c_log_e("Invalid i2c num: %d", device->i2c_port->i2c_num);
        return I2C_ERR_INVALID_ARG;
    }
    /* 检查 I2C 互斥锁是否初始化 */
    if (i2c_mutex[device->i2c_port->i2c_num] == NULL) {
        i2c_log_e("I2C mutex not initialized for bus %d", device->i2c_port->i2c_num);
        return I2C_FAIL;
    }
    /* 获取对应 I2C 总线互斥锁 */
    I2C_MUTEX_TAKE(i2c_mutex[device->i2c_port->i2c_num]);
    /* 检查设备是否正在关闭 */
    if (device->closing) {
        /* 释放对应 I2C 总线互斥锁 */
        I2C_MUTEX_GIVE(i2c_mutex[device->i2c_port->i2c_num]);
        return ESP_ERR_INVALID_STATE;
    }
    /* 增加设备操作引用计数 */
    device->op_refcnt++;
    return I2C_OK;
}

/* 退出 I2C 设备操作（这部分会释放对应 I2C 总线互斥锁） */
static void i2c_device_op_exit(i2c_device_t *device)
{
    /* 检查设备对象是否合法 */
    if (device == NULL || device->i2c_port == NULL) {
        return;
    }
    /* 检查 I2C 总线号是否合法 */
    if (device->i2c_port->i2c_num < 0 || device->i2c_port->i2c_num >= I2C_NUM_MAX) {
        return;
    }
    /* 检查 I2C 互斥锁是否初始化 */
    if (i2c_mutex[device->i2c_port->i2c_num] == NULL) {
        return;
    }
    /* 减少设备操作引用计数 */
    if (device->op_refcnt > 0) {
        device->op_refcnt--;
    }
    /* 释放对应 I2C 总线互斥锁 */
    I2C_MUTEX_GIVE(i2c_mutex[device->i2c_port->i2c_num]);
}

/* 释放 I2C 设备对象 */
int i2c_free_device(I2CDevice_t i2c_device)
{
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        return I2C_ERR_INVALID_ARG;
    }

    i2c_device_t *device = (i2c_device_t *)i2c_device;
    /* 检查 I2C 端口对象是否合法 */
    if (device->i2c_port == NULL) {
        return I2C_ERR_INVALID_ARG;
    }
    /* 检查 I2C 总线号是否合法 */
    int i2c_num = device->i2c_port->i2c_num;
    if (i2c_num < 0 || i2c_num >= I2C_NUM_MAX) {
        return I2C_ERR_INVALID_ARG;
    }
    /* 检查 I2C 互斥锁是否初始化 */
    if (i2c_mutex[i2c_num] == NULL) {
        return I2C_FAIL;
    }

    /* 获取对应 I2C 总线互斥锁 */
    if (xSemaphoreTakeRecursive(i2c_mutex[i2c_num], 0) != pdTRUE) {
        return I2C_ERR_BUSY;
    }
    /* 检查设备操作引用计数是否大于 0 */
    if (device->op_refcnt > 0) {
        I2C_MUTEX_GIVE(i2c_mutex[i2c_num]);
        return I2C_ERR_BUSY;
    }
    /* 设置设备正在关闭 */
    device->closing = 1;
    /* 检查当前使用的 I2C 端口是否为设备对应的 I2C 端口 */
    if (i2c_port_used[i2c_num] == device->i2c_port) {
        /* 设置当前使用的 I2C 端口为 NULL */
        i2c_port_used[i2c_num] = NULL;
    }
    /* 释放对应 I2C 总线互斥锁 */
    I2C_MUTEX_GIVE(i2c_mutex[i2c_num]);

    /* 释放 I2C 端口对象 */
    free(device->i2c_port);
    /* 释放 I2C 设备对象 */
    free(device);
    return I2C_OK;
}

/* 应用 I2C 总线 */
static int i2c_apply_bus_locked(i2c_device_t *device, uint8_t device_addr)
{
    /* 检查设备对象是否合法 */
    if (device == NULL || device->i2c_port == NULL) {
        i2c_log_e("Invalid device object");
        return I2C_ERR_INVALID_ARG;
    }
    /* 检查 I2C 总线号是否合法 */
    if (device->i2c_port->i2c_num < 0 || device->i2c_port->i2c_num >= I2C_NUM_MAX) {
        i2c_log_e("Invalid i2c num: %d", device->i2c_port->i2c_num);
        return I2C_ERR_INVALID_ARG;
    }

    /* 检查当前使用的 I2C 端口是否为设备对应的 I2C 端口 */
    i2c_port_obj_t *used_port = i2c_port_used[device->i2c_port->i2c_num];
    /* 检查选择的 I2C 端口是否为设备对应的 I2C 端口 */
    i2c_port_obj_t *select_port = device->i2c_port;
    intptr_t port_new = I2C_PORT_NO_INIT;

    /* 同一设备对象重复进入时，也要校正底层句柄（地址/频率变化可能导致句柄重建） */
    if (used_port == select_port) {
        port_new = i2c_dev_init(select_port->i2c_num, select_port, device_addr);
        goto exit;
    }

    /* 检查当前使用的 I2C 端口是否为设备对应的 I2C 端口 */
    if ((used_port != NULL) && (select_port->sda == used_port->sda) && (select_port->scl == used_port->scl) &&
        (select_port->freq == used_port->freq)) {
        /* 初始化选择的 I2C 端口 */
        port_new = i2c_dev_init(select_port->i2c_num, select_port, device_addr);
        goto exit;
    }
    /* 检查当前使用的 I2C 端口是否为 NULL 或未初始化 */
    if (used_port == NULL || used_port->port == I2C_PORT_NO_INIT) {
        port_new = i2c_dev_init(select_port->i2c_num, select_port, device_addr);
        goto exit;
    }
    /* 检查当前使用的 I2C 端口频率是否与选择的 I2C 端口频率相同 */
    if (used_port->freq != select_port->freq) {
        port_new = i2c_dev_init(select_port->i2c_num, select_port, device_addr);
        goto exit;
    }
    /* 检查当前使用的 I2C 端口引脚是否与选择的 I2C 端口引脚相同 */
    if (used_port->sda != select_port->sda || used_port->scl != select_port->scl) {
        port_new = i2c_dev_update_pins(select_port->i2c_num, select_port, used_port);
        goto exit;
    }

exit:
    /* 检查 I2C 端口是否初始化失败 */
    if (port_new == I2C_PORT_NO_INIT) {
        i2c_log_e("I2C config apply failed, scl: %d, sda: %d, freq: %" PRIx32 " HZ",
                  select_port->scl, select_port->sda, select_port->freq);
        return I2C_FAIL;
    }
    /* 设置选择的 I2C 端口端口 */
    select_port->port = port_new;
    /* 设置当前使用的 I2C 端口为选择的 I2C 端口 */
    i2c_port_used[select_port->i2c_num] = select_port;
    /* 打印 I2C 端口配置更新 */
    i2c_log_i("I2C config update, scl: %d, sda: %d, freq: %" PRIx32 " HZ",
              select_port->scl, select_port->sda, select_port->freq);
    return I2C_OK;
}

/* 调整寄存器地址为 8 位或 16 位 */
static inline uint32_t i2c_adjust_reg(i2c_device_t* device, uint32_t reg_addr, uint8_t* len_out) {
    /* 只支持最大 16 位寄存器地址 */
    uint32_t reg_addr_adjust = reg_addr & 0xffff;
    uint8_t reg_len = 0;

    /* 检查寄存器地址模式 */
    if (device->reg_bit == I2C_NO_REG) {                        // 无寄存器模式
        reg_addr_adjust = 0xfff;
        reg_len = 0;
    } else if (device->reg_bit == I2C_REG_16BIT_LITTLE) {       // 小端模式
        reg_len = 2;
    } else if(device->reg_bit == I2C_REG_16BIT_BIG) {           // 大端模式，将低 8 位和高 8 位交换
        reg_addr_adjust = (reg_addr_adjust >> 8) | ((reg_addr_adjust & 0xff) << 8) ;
        reg_len = 2;
    } else {    // 8 位模式
        reg_addr_adjust = reg_addr_adjust & 0xff;
        reg_len = 1;
    }
    *len_out = reg_len;    // 设置寄存器长度
    return reg_addr_adjust;
}

/* 读取字节数据 */
static inline int i2c_read_bytes_locked(i2c_device_t *device, uint32_t reg_addr, uint8_t *data, uint16_t length)
{
    uint8_t reg_len = 0;
    reg_addr = i2c_adjust_reg(device, reg_addr, &reg_len);    // 调整寄存器地址
    return i2c_dev_read_bytes(device->i2c_port->port, device->addr, reg_addr, reg_len, data, length);
}

/* 写入字节数据 */
static inline int i2c_write_bytes_locked(i2c_device_t *device, uint32_t reg_addr, const uint8_t *data, uint16_t length)
{
    uint8_t reg_len = 0;
    reg_addr = i2c_adjust_reg(device, reg_addr, &reg_len);    // 调整寄存器地址
    return i2c_dev_write_bytes(device->i2c_port->port, device->addr, reg_addr, reg_len, data, length);
}

/* 读取字节数据 */
int i2c_read_bytes(I2CDevice_t i2c_device, uint32_t reg_addr, uint8_t *data, uint16_t length) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL || (length > 0 && data == NULL)) {
        i2c_log_e("Invalid i2c device or data");
        return I2C_FAIL;
    }

    i2c_device_t* device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 应用 I2C 总线 */
    err = i2c_apply_bus_locked(device, device->addr);
    if (err != I2C_OK) {
        i2c_device_op_exit(device);
        return err;
    }
    /* 读取字节数据 */
    err = i2c_read_bytes_locked(device, reg_addr, data, length);
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);

    if (err != I2C_OK) {
        i2c_log_e("I2C Read Error, addr: 0x%02x, reg: 0x%04" PRIx32 ", length: %" PRIu16 ", Code: 0x%x", device->addr, reg_addr, length, err);
    } else {
        i2c_log_i("I2C Read Success, addr: 0x%02x, reg: 0x%04" PRIx32 ", length: %" PRIu16, device->addr, reg_addr, length);
        i2c_log_reg(data, length);
    }

    return err;
}

/* 读取字节数据 */
int i2c_read_byte(I2CDevice_t i2c_device, uint32_t reg_addr, uint8_t* data) {
    return i2c_read_bytes(i2c_device, reg_addr, data, 1);
}

/* 读取 8 位寄存器中的某一位数据 */
int i2c_read_bit(I2CDevice_t i2c_device, uint32_t reg_addr, uint8_t *data, uint8_t bit_pos) {
    if (data == NULL || bit_pos >= 8) {
        return I2C_FAIL;
    }

    int err = I2C_FAIL;
    uint8_t bit_data = 0x00;
    err = i2c_read_byte(i2c_device, reg_addr, &bit_data);
    if (err != I2C_OK) {
        return err;
    }

    *data = (bit_data >> bit_pos) & 0x01;
    return I2C_OK; 
}

/* 读取 8 位寄存器中的某几位数据 */
int i2c_read_bits(I2CDevice_t i2c_device, uint32_t reg_addr, uint8_t *data, uint8_t bit_pos, uint8_t bit_length) {
    if ((bit_pos >= 8) || (bit_length == 0) || (bit_length > 8) || (bit_pos + bit_length > 8) || data == NULL) {
        return I2C_FAIL;
    }

    uint8_t bit_data = 0x00;
    int err = I2C_FAIL;
    err = i2c_read_byte(i2c_device, reg_addr, &bit_data);
    if (err != I2C_OK) {
        return err;
    }

    bit_data = bit_data >> bit_pos;
    bit_data &= (1 << bit_length) - 1;
    *data = bit_data;
    return I2C_OK;
}

/* 写入字节数据 */
int i2c_write_bytes(I2CDevice_t i2c_device, uint32_t reg_addr, uint8_t *data, uint16_t length) {
    if (i2c_device == NULL || (length > 0 && data == NULL)) {
        return I2C_FAIL;
    }

    i2c_device_t* device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 应用 I2C 总线 */
    err = i2c_apply_bus_locked(device, device->addr);
    if (err != I2C_OK) {
        i2c_device_op_exit(device);
        return err;
    }
    /* 写入字节数据 */
    err = i2c_write_bytes_locked(device, reg_addr, data, length);
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);

    if (err != I2C_OK) {
        i2c_log_e("I2C Write Error, addr: 0x%02x, reg: 0x%04" PRIx32 ", length: %" PRIu16 ", Code: 0x%x", device->addr, reg_addr, length, err);
    } else {
        i2c_log_i("I2C Write Success, addr: 0x%02x, reg: 0x%04" PRIx32 ", length: %" PRIu16, device->addr, reg_addr, length);
        if (length) {
            i2c_log_reg(data, length);
        }
    }

    return err;
}

/* 写入字节数据 */
int i2c_write_byte(I2CDevice_t i2c_device, uint32_t reg_addr, uint8_t data) {
    return i2c_write_bytes(i2c_device, reg_addr, &data, 1);
}

/* 写入 8 位寄存器中的某一位数据 */
int i2c_write_bit(I2CDevice_t i2c_device, uint32_t reg_addr, uint8_t data, uint8_t bit_pos) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        i2c_log_e("Invalid i2c device");
        return I2C_ERR_INVALID_ARG;
    }
    if (bit_pos >= 8) {
        i2c_log_e("Invalid bit pos: %d", bit_pos);
        return I2C_FAIL;
    }
    i2c_device_t *device = (i2c_device_t *)i2c_device;
    uint8_t value = 0x00;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 应用 I2C 总线 */
    err = i2c_apply_bus_locked(device, device->addr);
    if (err != I2C_OK) {
        i2c_device_op_exit(device);
        return err;
    }
    /* 读取字节数据 */
    err = i2c_read_bytes_locked(device, reg_addr, &value, 1);
    if (err != I2C_OK) {
        i2c_device_op_exit(device);
        i2c_log_e("I2C Read Error, addr: 0x%02x, reg: 0x%04" PRIx32 ", length: %" PRIu16 ", Code: 0x%x", device->addr, reg_addr, 1, err);
        return err;
    }

    value &= ~(1 << bit_pos);
    value |= (data & 0x01) << bit_pos;
    /* 写入字节数据 */
    err = i2c_write_bytes_locked(device, reg_addr, &value, 1);
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);
    return err;
}

/* 写入 8 位寄存器中的某几位数据 */
int i2c_write_bits(I2CDevice_t i2c_device, uint32_t reg_addr, uint8_t data, uint8_t bit_pos, uint8_t bit_length) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        i2c_log_e("Invalid i2c device");
        return I2C_ERR_INVALID_ARG;
    }
    /* 检查位位置和长度是否合法 */
    if ((bit_pos >= 8) || (bit_length == 0) || (bit_length > 8) || ((bit_pos + bit_length) > 8)) {
        i2c_log_e("Invalid bit pos or length: %d, %d", bit_pos, bit_length);
        return I2C_FAIL;
    }
    i2c_device_t *device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    uint8_t value = 0x00;
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 应用 I2C 总线 */
    err = i2c_apply_bus_locked(device, device->addr);
    if (err != I2C_OK) {
        i2c_device_op_exit(device);
        return err;
    }
    /* 读取字节数据 */
    err = i2c_read_bytes_locked(device, reg_addr, &value, 1);
    if (err != I2C_OK) {
        i2c_device_op_exit(device);
        i2c_log_e("I2C Read Error, addr: 0x%02x, reg: 0x%04" PRIx32 ", length: %" PRIu16 ", Code: 0x%x", device->addr, reg_addr, 1, err);
        return err;
    }

    value &= ~(((1 << bit_length) - 1) << bit_pos);
    data &= (1 << bit_length) - 1;
    value |= data << bit_pos;

    /* 写入字节数据 */
    err = i2c_write_bytes_locked(device, reg_addr, &value, 1);
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);
    return err;
}

/* 读取字节数据（不停止） */
int i2c_read_bytes_no_stop(I2CDevice_t i2c_device, uint32_t reg_addr, uint8_t *data, uint16_t length) {
    // Current HAL path does not expose a no-stop variant; fallback to standard read.
    return i2c_read_bytes(i2c_device, reg_addr, data, length);
}

/* 修改 I2C 设备频率 */
int i2c_device_change_freq(I2CDevice_t i2c_device, uint32_t freq) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        i2c_log_e("Invalid i2c device");
        return I2C_ERR_INVALID_ARG;
    }
    /* 归一化频率 */
    uint32_t effective_freq = i2c_normalize_freq(freq);
    i2c_device_t* device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 检查设备频率是否相同 */
    if (device->i2c_port->freq == effective_freq) {
        i2c_device_op_exit(device);
        return I2C_OK;
    }

    /* 检查当前使用的 I2C 端口是否为设备对应的 I2C 端口 */
    if (i2c_port_used[device->i2c_port->i2c_num] == device->i2c_port) {
        i2c_port_used[device->i2c_port->i2c_num] = NULL;
    }
    /* 设置设备频率 */
    device->i2c_port->freq = effective_freq;

    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);
    return I2C_OK;
}

/* 修改 I2C 设备地址 */
int i2c_device_change_addr(I2CDevice_t i2c_device, uint32_t addr) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        return I2C_ERR_INVALID_ARG;
    }
    /* 检查地址是否合法 */
    if (addr > 0x7F) {
        return I2C_ERR_INVALID_ARG;
    }
    i2c_device_t* device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 设置设备地址 */
    device->addr = addr;
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);
    return I2C_OK;
}

/* 修改 I2C 设备超时时间 */
int i2c_device_change_timeout(I2CDevice_t i2c_device, int32_t timeout) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        return I2C_ERR_INVALID_ARG;
    }
    i2c_device_t* device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 检查设备超时时间是否相同 */
    if (device->i2c_port->timeout == timeout) {
        i2c_device_op_exit(device);
        return I2C_OK;
    }

    /* 检查当前使用的 I2C 端口是否为设备对应的 I2C 端口 */
    if (i2c_port_used[device->i2c_port->i2c_num] == device->i2c_port) {
        i2c_port_used[device->i2c_port->i2c_num] = NULL;
    }
    /* 设置设备超时时间 */
    device->i2c_port->timeout = timeout;
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);
    return I2C_OK;
}

/* 设置 I2C 设备寄存器地址模式 */
int i2c_device_set_reg_bits(I2CDevice_t i2c_device, uint32_t reg_bit) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        return I2C_ERR_INVALID_ARG;
    }
    i2c_device_t* device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 设置设备寄存器地址模式 */
    device->reg_bit = reg_bit;
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);
    return I2C_OK;
}

/* 检查 I2C 设备是否有效 */
int i2c_device_valid(I2CDevice_t i2c_device) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        return I2C_ERR_INVALID_ARG;
    }
    i2c_device_t* device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 应用 I2C 总线 */
    err = i2c_apply_bus_locked(device, device->addr);
    if (err != I2C_OK) {
        i2c_device_op_exit(device);
        return err;
    }
    /* 写入字节数据 */
    err = i2c_dev_write_bytes(device->i2c_port->port, device->addr, 0xff, 0, NULL, 0);
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);

    return err;
}

/* 打印 I2C 总线扫描结果 */
int i2c_bus_scan_print(I2CDevice_t i2c_device) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        return I2C_ERR_INVALID_ARG;
    }

    i2c_device_t* device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 应用 I2C 总线 */
    err = i2c_apply_bus_locked(device, device->addr);
    if (err != I2C_OK) {
        i2c_device_op_exit(device);
        return err;
    }
    printf("--- I2C Scan By Write Method --- \r\n ");
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        /* 写入字节数据 */
        err = i2c_dev_write_bytes(device->i2c_port->port, addr, 0xff, 0, NULL, 0);
        if (err == I2C_OK) {
            printf("0x%02x, ", addr);
        }
    }
    printf("\r\n--- I2C Scan End --- \r\n");
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);
    return I2C_OK;
}

/* 打印 I2C 总线扫描结果（通过读取） */
int i2c_bus_scan_print_by_read(I2CDevice_t i2c_device) {
    /* 检查设备对象是否合法 */
    if (i2c_device == NULL) {
        return I2C_ERR_INVALID_ARG;
    }

    i2c_device_t* device = (i2c_device_t *)i2c_device;
    /* 获取对应 I2C 总线互斥锁 */
    int err = i2c_device_op_enter(device);
    if (err != I2C_OK) {
        return err;
    }
    /* 应用 I2C 总线 */
    err = i2c_apply_bus_locked(device, device->addr);
    if (err != I2C_OK) {
        i2c_device_op_exit(device);
        return err;
    }
    printf("--- I2C Scan By Read Method --- \r\n ");
    for (uint8_t addr = 0x08; addr < 0x78; addr++) {
        /*
         * Debug scan: use ACK probe instead of actual receive.
         * In current environment, raw i2c_master_receive() scan can trigger
         * an IDF I2C ISR crash when the bus is in an error/timing state.
         */
        /* 写入字节数据 */
        err = i2c_dev_write_bytes(device->i2c_port->port, addr, 0xff, 0, NULL, 0);
        if (err == I2C_OK) {
            printf("0x%02x, ", addr);
        }
    }
    printf("\r\n--- I2C Scan End --- \r\n");
    /* 释放对应 I2C 总线互斥锁 */
    i2c_device_op_exit(device);
    return I2C_OK;
}
