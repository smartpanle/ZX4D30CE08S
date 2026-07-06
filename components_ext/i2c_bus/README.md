# i2c_bus 组件说明

`i2c_bus` 是一个面向设备驱动层的 I2C 访问封装，目标是：

- 统一设备对象创建与 I2C 总线切换
- 屏蔽 ESP-IDF 不同版本 I2C HAL 差异
- 提供寄存器/位读写 API
- 在多任务场景下提供基础并发保护

本文档对应当前目录下代码实现（`i2c_device.c` + `i2c_hal*`）。

## 1. 目录结构

- `i2c_device.h/.c`：对外 API 与主逻辑（设备对象、并发控制、寄存器访问）
- `i2c_hal/`：IDF < 5.2 的 HAL 适配（基于 `driver/i2c.h`）
- `i2c_hal_master/`：IDF >= 5.2 的 HAL 适配（基于 `driver/i2c_master.h`）
- `CMakeLists.txt`：根据 IDF 版本选择 HAL 实现

## 2. 版本适配逻辑

组件通过 `CMakeLists.txt` 自动选择 HAL：

- IDF `>= 5.3`：使用 `i2c_hal_master/`
- IDF `>= 5.2 且 < 5.3`：使用 `i2c_hal_master/`
- IDF `< 5.2`：使用 `i2c_hal/`

即：当前主路径是 `i2c_hal_master`。

## 3. 核心对象与并发模型

## 3.1 `I2CDevice_t`

`I2CDevice_t` 是设备句柄（`void*`），内部对应 `i2c_device_t`，包含：

- 设备地址 `addr`
- 寄存器地址模式 `reg_bit`
- 所属总线配置 `i2c_port_obj_t`
- 生命周期状态：
  - `closing`：是否进入销毁阶段
  - `op_refcnt`：正在进行的操作计数

## 3.2 互斥与生命周期保护

组件使用“按总线号（`i2c_num`）”的一把递归互斥锁：

- 所有公开 I/O 和配置 API 在内部先 `op_enter`，结束时 `op_exit`
- `op_enter` 会：
  - 检查参数和总线合法性
  - 检查 `closing`（若已关闭返回 `ESP_ERR_INVALID_STATE`）
  - `op_refcnt++`
  - 保持锁直到 `op_exit`
- `op_exit` 会：
  - `op_refcnt--`
  - 释放总线锁

这保证了：

- 单次 API 调用内总线访问互斥
- `i2c_free_device()` 可依据 `op_refcnt` 判断是否“仍在使用中”

## 3.3 `i2c_free_device()` 新语义（重要）

签名：

```c
int i2c_free_device(I2CDevice_t i2c_device);
```

行为：

- **非阻塞**尝试释放（try-lock）
- 可能返回：
  - `I2C_OK`：释放成功
  - `I2C_ERR_BUSY`：设备正被使用，未释放
  - 其他错误：参数或状态异常

注意：

- `I2C_ERR_BUSY` 表示“现在不能释放”，调用方需重试
- 组件无法防止“释放后仍使用旧指针”这类调用方错误，业务层应清空/失效化句柄

## 4. 公开 API 说明

头文件：`i2c_device.h`

## 4.1 生命周期

- `i2c_malloc_device(i2c_num, sda, scl, freq, device_addr)`
  - 创建设备对象
  - `freq == 0` 会被归一化为默认 `100000`
  - 仅接受 7-bit 设备地址（`<= 0x7F`）
- `i2c_free_device(dev)`
  - 非阻塞释放，忙时返回 `I2C_ERR_BUSY`

## 4.2 参数配置

- `i2c_device_change_freq(dev, freq)`
  - `freq == 0` 归一化为 `100000`
- `i2c_device_change_addr(dev, addr)`
  - 仅支持 7-bit 地址
- `i2c_device_change_timeout(dev, timeout)`
- `i2c_device_set_reg_bits(dev, reg_bit)`
  - 可选：
    - `I2C_REG_8BIT`
    - `I2C_REG_16BIT_BIG`
    - `I2C_REG_16BIT_LITTLE`
    - `I2C_NO_REG`

## 4.3 数据访问

- 字节读写：
  - `i2c_read_bytes`
  - `i2c_write_bytes`
  - `i2c_read_byte`
  - `i2c_write_byte`
- 位操作：
  - `i2c_read_bit`
  - `i2c_read_bits`
  - `i2c_write_bit`
  - `i2c_write_bits`
- 其他：
  - `i2c_device_valid`
  - `i2c_bus_scan_print`
  - `i2c_bus_scan_print_by_read`
  - `i2c_read_bytes_no_stop`（当前实现退化为普通 read）

说明：

- `i2c_write_bit/i2c_write_bits` 在一次锁区间内完成 RMW，避免跨任务写覆盖
- `bit_pos/bit_length` 会做基本边界检查

## 5. 错误码约定

来自组件/IDF 的常见返回值：

- `I2C_OK`：成功（等价 `ESP_OK`）
- `I2C_FAIL`：通用失败
- `I2C_ERR_INVALID_ARG`：参数错误
- `I2C_ERR_BUSY`：设备正被使用（非阻塞释放返回）
- `ESP_ERR_INVALID_STATE`：设备已进入 closing，不接受新操作

建议对 `i2c_free_device` 做专门分支处理：

```c
int ret = i2c_free_device(dev);
if (ret == I2C_ERR_BUSY) {
    // 退避重试
}
```

## 6. HAL 层实现差异

## 6.1 句柄类型统一

`port` 字段已统一为 `intptr_t`，不再用 `int` 保存指针句柄，降低可移植风险。

## 6.2 `i2c_hal_master`（IDF >= 5.2）

- 维护每条总线的：
  - bus handle
  - device handle
  - 当前设备地址
  - 当前速率
- 当地址或速率变化时，内部重建 device handle
- `freq=0` 全路径归一化后比较，避免无意义重建

## 6.3 `i2c_hal`（IDF < 5.2）

- 使用传统 `driver/i2c.h` 接口
- 同样做了 `freq=0` 归一化

## 7. 推荐使用方式

```c
I2CDevice_t dev = i2c_malloc_device(0, sda, scl, 400000, 0x48);
if (!dev) {
    return;
}

uint8_t value = 0;
if (i2c_read_byte(dev, 0x00, &value) != I2C_OK) {
    // handle error
}

// 释放（非阻塞）
for (int i = 0; i < 10; i++) {
    int ret = i2c_free_device(dev);
    if (ret == I2C_OK) {
        dev = NULL;
        break;
    }
    if (ret != I2C_ERR_BUSY) {
        break;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
}
```

## 8. 迁移注意事项（破坏性变更）

相对旧版本，需关注：

1. `i2c_free_device` 从 `void` 改为 `int`
2. `i2c_apply_bus/i2c_free_bus` 已收敛为内部实现，不再对外暴露
3. `freq=0` 语义固定为默认频率 `100kHz`
4. HAL 句柄类型从 `int` 改为 `intptr_t`

## 9. 常见问题

## 9.1 为什么 free 返回 BUSY？

说明当前有线程正在访问该设备对象。该设计是为了避免并发释放导致 UAF。

## 9.2 为什么我 free 成功后还崩溃？

通常是调用方仍持有旧指针并继续使用。请在释放成功后将句柄置空，并确保其他任务不再访问。

## 9.3 `i2c_read_bytes_no_stop` 是否真正 no-stop？

当前不是。它为了兼容接口，内部回退到普通 read。

## 10. 调试建议

- 开启 `CONFIG_I2C_DEVICE_DEBUG_ERROR`（默认已开）观察错误路径
- 若需观察寄存器数据，打开 `CONFIG_I2C_DEVICE_DEBUG_REG`
- 遇到 BUSY 高频出现，优先排查：
  - 是否有长时间占锁的调用
  - 是否在高频任务中循环访问同一设备
  - 是否在销毁阶段仍有并发业务线程未停止
