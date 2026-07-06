/*
 * SPDX-FileCopyrightText: 2025
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 收到一行输入时的回调，line 以 '\0' 结尾，不含换行 */
typedef void (*debug_terminal_line_cb_t)(const char *line);

/**
 * 设置行回调（在 init 前或 init 后调用均可）
 * @param cb 收到完整一行时调用；传 NULL 表示不处理
 */
void debug_terminal_set_line_callback(debug_terminal_line_cb_t cb);

/**
 * 启动调试终端任务：从 stdin 读入，按行回调
 * @param stack_size 任务栈大小
 * @param priority 任务优先级
 * @return 0 成功，非 0 失败
 */
int debug_terminal_init(size_t stack_size, unsigned priority);

#ifdef __cplusplus
}
#endif
