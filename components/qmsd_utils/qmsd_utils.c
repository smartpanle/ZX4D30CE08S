#include <sys/time.h>
#include <inttypes.h>
#include <string.h>
#include <stdio.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/FreeRTOSConfig.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_log.h"
#include "esp_mac.h"

#define TAG "qmsd_utils"
#define REF_TIME        1577808000 /* 2020-01-01 00:00:00 */
/* 是否开启emoji显示 */
#define QMSD_EMOJI_ON 1

#if QMSD_EMOJI_ON
/* Emoji辅助函数 - 使用固定宽度，确保对齐（全部4字节） */
static inline const char* qmsd_emoji_state(eTaskState s) {
    switch (s) {
        case eRunning:  return "🚀";   // 4字节
        case eReady:    return "🟢";   // 4字节
        case eBlocked:  return "🔒";   // 4字节（锁，表示阻塞）
        case eSuspended:return "💤";   // 4字节
        case eDeleted:  return "🧹";    // 5字节（包含VS16），但显示宽度一致
        default:        return "";
    }
}

static inline const char* qmsd_emoji_cpu(uint32_t percent) {
    if (percent >= 80) return "🔥";
    if (percent >= 20) return "⚙️";
    if (percent >= 1)  return "▫️";
    return "🐢";
}
static void esp_mem_print_task() {
    TaskStatus_t *pxTaskStatusArray = NULL;
    volatile UBaseType_t uxArraySize = 0;
    uint32_t ulTotalRunTime = 0, ulStatsAsPercentage = 0, ulRunTimeCounte = 0;
    const char task_status_char[] = {'r', 'R', 'B', 'S', 'D'};
    
    /* 记录栈溢出的任务信息 */
    typedef struct {
        char task_name[configMAX_TASK_NAME_LEN + 1];
        uint32_t hwm;
        uint32_t stack_size;
        uint32_t used_size;
    } stack_overflow_info_t;
    stack_overflow_info_t overflow_tasks[32];  /* 最多记录32个溢出任务 */
    int overflow_count = 0;

    /* Take a snapshot of the number of tasks in case it changes while this
    function is executing. */
    uxArraySize = uxTaskGetNumberOfTasks();
    pxTaskStatusArray = malloc(uxTaskGetNumberOfTasks() * sizeof(TaskStatus_t));

    if (!pxTaskStatusArray) {
        return ;
    }

    /* Generate the (binary) data. */
    uxArraySize = uxTaskGetSystemState(pxTaskStatusArray, uxArraySize, &ulTotalRunTime);
    ulTotalRunTime /= 100UL;

    /* 表头用柔和的蓝色突出显示，重置ESP_LOG自带颜色 */
    ESP_LOGI(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_BLUE) "============================== 🧾 任务状态列表 ==============================" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- HWM   : 栈最低水位（字节），表示剩余栈空间的最小值，即栈使用达到最高点时剩余的空间" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "        HWM越小说明栈使用率越高，曾经使用的最大栈深度 = 分配的栈大小 - HWM" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- Status: 运行中(🚀/r), 就绪(🟢/R), 阻塞(🔒/B), 挂起(💤/S), 已删除(🗑️/D)" LOG_RESET_COLOR);
    
    /* 根据核心数量显示不同的说明 */
#if (configNUMBER_OF_CORES > 1)
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- CoreID : 0=核心0, 1=核心1, -1=未绑定(调度器自动分配)" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- 核心0 : 通常运行协议层任务(WiFi协议栈、蓝牙协议栈、网络协议等)" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- 核心1 : 通常运行应用层任务(音频处理、AI任务、业务逻辑等)" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- 系统: 双核心系统 (核心0 + 核心1)" LOG_RESET_COLOR);
#else
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- CoreID : 0=单核心, -1=未绑定" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- 系统: 单核心系统" LOG_RESET_COLOR);
#endif
    // ESP_LOGI(TAG, LOG_RESET_COLOR "");
    /* 使用固定宽度格式化，考虑中文字符显示宽度：TaskName(20) Status(6) Prio(6) HWM(8) TaskNum(7) CoreID(6) RunTimeCounter(16) CPU%(5) */
    /* 中文表头和英文表头使用相同的格式字符串，中文会自动占用更多显示宽度但列对齐保持一致 */
    ESP_LOGI(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_BLUE) "%-24s %-10s %-11s %-13s %-12s %-10s %-20s %-10s" LOG_RESET_COLOR,
             "任务名称", "状态", "优先级", "栈最低水位", "任务号", "核心", "运行计数", "CPU%");
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "%-20s %-8s %-8s %-9s %-9s %-8s %-14s %-5s" LOG_RESET_COLOR,
             "TaskName", "Status", "Prio", "HWM", "TaskNum", "CoreID", "RunTimeCounter", "Percentage");

    for (int i = 0; i < uxArraySize; i++) {
#if( configGENERATE_RUN_TIME_STATS == 1 )
        ulRunTimeCounte = pxTaskStatusArray[i].ulRunTimeCounter;
        ulStatsAsPercentage = ulRunTimeCounte / ulTotalRunTime;
#endif

        int core_id = -1;

#if ( configTASKLIST_INCLUDE_COREID == 1 )
        core_id = (int) pxTaskStatusArray[ i ].xCoreID;
#endif

        /* 根据任务状态选择不同颜色：避免与ESP_LOG的红绿黄冲突，使用紫亮蓝灰 */
        const char* status_color = "";
        eTaskState task_state = pxTaskStatusArray[i].eCurrentState;
        if (task_state == eRunning || task_state == eReady) {
            status_color = "\033[35m";  // Running/Ready: 洋红色/紫色（与红绿黄不冲突）
        } else if (task_state == eBlocked) {
            status_color = "\033[94m";  // Blocked: 亮蓝色（与表头深蓝区分，与红绿黄不冲突）
        } else if (task_state == eSuspended) {
            status_color = "\033[90m";  // Suspended: 灰色
        } else {
            status_color = "";  // Deleted: 默认色
        }

        /* 准备emoji和格式化字符串 */
        const char* e_state = qmsd_emoji_state(task_state);
        char status_str[16];
        snprintf(status_str, sizeof(status_str), "%c %s", task_status_char[task_state], e_state);
        
        uint32_t percent_val = (ulStatsAsPercentage <= 0) ? 0 : (uint32_t)ulStatsAsPercentage;
        const char* e_cpu = qmsd_emoji_cpu(percent_val);
        char cpu_str[16];
        if (percent_val == 0) {
            snprintf(cpu_str, sizeof(cpu_str), "<1%% %s", e_cpu);
        } else {
            snprintf(cpu_str, sizeof(cpu_str), "%" PRIu32 "%% %s", percent_val, e_cpu);
        }
  
        ESP_LOGI(TAG, LOG_RESET_COLOR "%s%-20s %-10s %-8" PRIu32 " %-10" PRIu32 " %-9" PRIu32 " %-8hd %-14" PRIu32 " %-10s" LOG_RESET_COLOR,
                 status_color,
                 pxTaskStatusArray[i].pcTaskName, status_str,
                 (uint32_t) pxTaskStatusArray[i].uxCurrentPriority,
                 (uint32_t) pxTaskStatusArray[i].usStackHighWaterMark,
                 (uint32_t) pxTaskStatusArray[i].xTaskNumber, core_id,
                 ulRunTimeCounte, cpu_str);
        
        /* 检测栈溢出：
         * HWM (High Water Mark) = usStackHighWaterMark
         * 虽然API名叫"High Water Mark"（高水位），但返回的是"剩余栈空间的最小值"（栈最低水位）
         * FreeRTOS返回的是"自任务创建以来剩余的最小栈空间"（the minimum free stack space）
         * 
         * 关系：
         * - 栈最低水位（HWM）= 剩余栈空间的最小值
         * - 曾经使用的最大栈深度 = 分配的栈大小 - HWM（剩余空间）
         * - HWM越小 → 剩余空间越小 → 曾经使用的最大栈深度越大 → 栈使用率越高 → 可能溢出
         * 
         * 例如：如果分配的栈是2048字节，HWM=100，说明：
         * - 栈最低水位（剩余空间最小值）= 100字节
         * - 曾经使用的最大栈深度 = 2048 - 100 = 1948字节（95%使用率）
         * 
         * 注意：ESP-IDF的FreeRTOS没有提供获取栈大小的API，所以使用固定阈值判断
         */
        uint32_t hwm = pxTaskStatusArray[i].usStackHighWaterMark;
        
        /* 如果HWM（栈最低水位）小于100字节，说明栈使用率很高，可能溢出 */
        if (hwm < 100 && overflow_count < 32) {
            strncpy(overflow_tasks[overflow_count].task_name, pxTaskStatusArray[i].pcTaskName, 
                   configMAX_TASK_NAME_LEN);
            overflow_tasks[overflow_count].task_name[configMAX_TASK_NAME_LEN] = '\0';
            overflow_tasks[overflow_count].hwm = hwm;
            overflow_tasks[overflow_count].stack_size = 0;  /* ESP-IDF无法获取栈大小 */
            overflow_tasks[overflow_count].used_size = 0;   /* 无法计算已使用大小 */
            overflow_count++;
        }
    }

    /* 打印栈溢出警告 */
    if (overflow_count > 0) {
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "============================== ⚠️  栈溢出警告 ⚠️  ==============================" LOG_RESET_COLOR);
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "检测到 %d 个任务的栈使用率很高（剩余空间<100字节）！" LOG_RESET_COLOR, overflow_count);
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "%-20s %-12s" LOG_RESET_COLOR,
                 "任务名称", "栈最低水位");
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "%-20s %-12s" LOG_RESET_COLOR,
                 "TaskName", "HWM(最低)");
        for (int i = 0; i < overflow_count; i++) {
            ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "%-20s %-12" PRIu32 LOG_RESET_COLOR,
                     overflow_tasks[i].task_name,
                     overflow_tasks[i].hwm);
        }
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "说明：HWM表示栈最低水位（剩余栈空间的最小值），HWM<100字节说明栈使用率很高，曾经使用的最大栈深度接近分配的栈大小" LOG_RESET_COLOR);
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "建议：增加这些任务的栈大小配置！" LOG_RESET_COLOR);
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "======================================================================" LOG_RESET_COLOR);
    }

    free(pxTaskStatusArray);
}
#else
static void esp_mem_print_task() {
    TaskStatus_t *pxTaskStatusArray = NULL;
    volatile UBaseType_t uxArraySize = 0;
    uint32_t ulTotalRunTime = 0, ulStatsAsPercentage = 0, ulRunTimeCounte = 0;
    const char task_status_char[] = {'r', 'R', 'B', 'S', 'D'};
    
    /* 记录栈溢出的任务信息 */
    typedef struct {
        char task_name[configMAX_TASK_NAME_LEN + 1];
        uint32_t hwm;
        uint32_t stack_size;
        uint32_t used_size;
    } stack_overflow_info_t;
    stack_overflow_info_t overflow_tasks[32];  /* 最多记录32个溢出任务 */
    int overflow_count = 0;

    /* Take a snapshot of the number of tasks in case it changes while this
    function is executing. */
    uxArraySize = uxTaskGetNumberOfTasks();
    pxTaskStatusArray = malloc(uxTaskGetNumberOfTasks() * sizeof(TaskStatus_t));

    if (!pxTaskStatusArray) {
        return ;
    }

    /* Generate the (binary) data. */
    uxArraySize = uxTaskGetSystemState(pxTaskStatusArray, uxArraySize, &ulTotalRunTime);
    ulTotalRunTime /= 100UL;

    /* 表头用柔和的蓝色突出显示，重置ESP_LOG自带颜色 */
    ESP_LOGI(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_BLUE) "============================== 任务状态列表 ==============================" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- HWM   : 栈最低水位（字节），表示剩余栈空间的最小值，即栈使用达到最高点时剩余的空间" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "        HWM越小说明栈使用率越高，曾经使用的最大栈深度 = 分配的栈大小 - HWM" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- Status: 运行中(r), 就绪(R), 阻塞(B), 挂起(S), 已删除(D)" LOG_RESET_COLOR);
    
    /* 根据核心数量显示不同的说明 */
#if (configNUMBER_OF_CORES > 1)
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- CoreID : 0=核心0, 1=核心1, -1=未绑定(调度器自动分配)" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- 核心0 : 通常运行协议层任务(WiFi协议栈、蓝牙协议栈、网络协议等)" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- 核心1 : 通常运行应用层任务(音频处理、AI任务、业务逻辑等)" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- 系统: 双核心系统 (核心0 + 核心1)" LOG_RESET_COLOR);
#else
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- CoreID : 0=单核心, -1=未绑定" LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "- 系统: 单核心系统" LOG_RESET_COLOR);
#endif
    // ESP_LOGI(TAG, LOG_RESET_COLOR "");
    /* 使用固定宽度格式化，考虑中文字符显示宽度：TaskName(20) Status(6) Prio(6) HWM(8) TaskNum(7) CoreID(6) RunTimeCounter(16) CPU%(5) */
    /* 中文表头和英文表头使用相同的格式字符串，中文会自动占用更多显示宽度但列对齐保持一致 */
    ESP_LOGI(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_BLUE) "%-24s %-10s %-11s %-13s %-12s %-10s %-20s %-10s" LOG_RESET_COLOR,
             "任务名称", "状态", "优先级", "栈最低水位", "任务号", "核心", "运行计数", "CPU%");
    ESP_LOGI(TAG, LOG_RESET_COLOR "\033[90m" "%-20s %-8s %-8s %-9s %-9s %-8s %-14s %-5s" LOG_RESET_COLOR,
             "TaskName", "Status", "Prio", "HWM", "TaskNum", "CoreID", "RunTimeCounter", "Percentage");

    for (int i = 0; i < uxArraySize; i++) {
#if( configGENERATE_RUN_TIME_STATS == 1 )
        ulRunTimeCounte = pxTaskStatusArray[i].ulRunTimeCounter;
        ulStatsAsPercentage = ulRunTimeCounte / ulTotalRunTime;
#endif

        int core_id = -1;
        char precentage_char[4] = {0};

#if ( configTASKLIST_INCLUDE_COREID == 1 )
        core_id = (int) pxTaskStatusArray[ i ].xCoreID;
#endif

        /* 根据任务状态选择不同颜色：避免与ESP_LOG的红绿黄冲突，使用紫亮蓝灰 */
        const char* status_color = "";
        eTaskState task_state = pxTaskStatusArray[i].eCurrentState;
        if (task_state == eRunning || task_state == eReady) {
            status_color = "\033[35m";  // Running/Ready: 洋红色/紫色（与红绿黄不冲突）
        } else if (task_state == eBlocked) {
            status_color = "\033[94m";  // Blocked: 亮蓝色（与表头深蓝区分，与红绿黄不冲突）
        } else if (task_state == eSuspended) {
            status_color = "\033[90m";  // Suspended: 灰色
        } else {
            status_color = "";  // Deleted: 默认色
        }

  
        ESP_LOGI(TAG, LOG_RESET_COLOR "%s%-20s %-8c %-8" PRIu32 " %-10" PRIu32 " %-9" PRIu32 " %-8hd %-8" PRIu32 " %10s%%" LOG_RESET_COLOR,
                 status_color,
                 pxTaskStatusArray[i].pcTaskName, task_status_char[pxTaskStatusArray[i].eCurrentState],
                 (uint32_t) pxTaskStatusArray[i].uxCurrentPriority,
                 (uint32_t) pxTaskStatusArray[i].usStackHighWaterMark,
                 (uint32_t) pxTaskStatusArray[i].xTaskNumber, core_id,
                 ulRunTimeCounte, (ulStatsAsPercentage <= 0) ? "<1" : itoa(ulStatsAsPercentage, precentage_char, 10));
        
        /* 检测栈溢出：
         * HWM (High Water Mark) = usStackHighWaterMark
         * 虽然API名叫"High Water Mark"（高水位），但返回的是"剩余栈空间的最小值"（栈最低水位）
         * FreeRTOS返回的是"自任务创建以来剩余的最小栈空间"（the minimum free stack space）
         * 
         * 关系：
         * - 栈最低水位（HWM）= 剩余栈空间的最小值
         * - 曾经使用的最大栈深度 = 分配的栈大小 - HWM（剩余空间）
         * - HWM越小 → 剩余空间越小 → 曾经使用的最大栈深度越大 → 栈使用率越高 → 可能溢出
         * 
         * 例如：如果分配的栈是2048字节，HWM=100，说明：
         * - 栈最低水位（剩余空间最小值）= 100字节
         * - 曾经使用的最大栈深度 = 2048 - 100 = 1948字节（95%使用率）
         * 
         * 注意：ESP-IDF的FreeRTOS没有提供获取栈大小的API，所以使用固定阈值判断
         */
        uint32_t hwm = pxTaskStatusArray[i].usStackHighWaterMark;
        
        /* 如果HWM（栈最低水位）小于100字节，说明栈使用率很高，可能溢出 */
        if (hwm < 100 && overflow_count < 32) {
            strncpy(overflow_tasks[overflow_count].task_name, pxTaskStatusArray[i].pcTaskName, 
                   configMAX_TASK_NAME_LEN);
            overflow_tasks[overflow_count].task_name[configMAX_TASK_NAME_LEN] = '\0';
            overflow_tasks[overflow_count].hwm = hwm;
            overflow_tasks[overflow_count].stack_size = 0;  /* ESP-IDF无法获取栈大小 */
            overflow_tasks[overflow_count].used_size = 0;   /* 无法计算已使用大小 */
            overflow_count++;
        }
    }

    /* 打印栈溢出警告 */
    if (overflow_count > 0) {
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "============================== ⚠️  栈溢出警告 ⚠️  ==============================" LOG_RESET_COLOR);
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "检测到 %d 个任务的栈使用率很高（剩余空间<100字节）！" LOG_RESET_COLOR, overflow_count);
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "%-20s %-12s" LOG_RESET_COLOR,
                 "任务名称", "栈最低水位");
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "%-20s %-12s" LOG_RESET_COLOR,
                 "TaskName", "HWM(最低)");
        for (int i = 0; i < overflow_count; i++) {
            ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "%-20s %-12" PRIu32 LOG_RESET_COLOR,
                     overflow_tasks[i].task_name,
                     overflow_tasks[i].hwm);
        }
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "说明：HWM表示栈最低水位（剩余栈空间的最小值），HWM<100字节说明栈使用率很高，曾经使用的最大栈深度接近分配的栈大小" LOG_RESET_COLOR);
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "建议：增加这些任务的栈大小配置！" LOG_RESET_COLOR);
        ESP_LOGW(TAG, LOG_RESET_COLOR LOG_COLOR(LOG_COLOR_RED) "======================================================================" LOG_RESET_COLOR);
    }

    free(pxTaskStatusArray);
}
#endif

uint64_t qmsd_get_time_ms() {
    struct timeval tv = { 0 };
    gettimeofday(&tv, NULL);
    if (tv.tv_sec < REF_TIME) {
        return 0;
    }

    return (uint64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

uint32_t qmsd_get_time_sec() {
    struct timeval tv = { 0 };
    gettimeofday(&tv, NULL);
    if (tv.tv_sec < REF_TIME) {
        return 0;
    }

    return (uint32_t)tv.tv_sec;
}

/* 设置时区为中国标准时间 */
void qmsd_time_set_timezone_cst_8() {
    setenv("TZ", "CST-8", 1);
    /* 通知 C 库重新加载时区设置 */
    tzset();
}

struct tm* qmsd_time_get_tm() {
    time_t current_time;
    current_time = time(NULL);
    return localtime(&current_time);
}

void qmsd_time_set_time(time_t timestamp) {
    struct timeval tv;

    tv.tv_sec = timestamp;
    tv.tv_usec = 0;

    settimeofday(&tv, NULL);
}

char* qmsd_get_device_mac_id() {
    static char mac_id[13] = {0x0};
    if (mac_id[0]) {
        return mac_id;
    }

    uint8_t mac[6] = {0};
    esp_read_mac(mac, ESP_MAC_BASE);
    sprintf(mac_id, "%02x%02x%02x%02x%02x%02x", MAC2STR(mac));
    return mac_id;
}


void qmsd_debug_task_print(uint32_t interval_time) {
    static uint32_t time_last = 0;
    if (xTaskGetTickCount() - time_last > interval_time) {
        time_last = xTaskGetTickCount();
        esp_mem_print_task();
    }
}
volatile uint32_t qmsd_malloc_count = 0;
volatile uint32_t qmsd_free_count = 0;

static void qmsd_debug_heap_info_dump(const multi_heap_info_t *info)
{
    /* 使用定宽对齐：英文键左对齐24列，数值右对齐10列；中文释义用灰色弱化显示 */
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10u  " "\033[90m" "(当前可用空闲内存总量)" LOG_RESET_COLOR,
             "total_free_bytes", info->total_free_bytes);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10u  " "\033[90m" "(已分配的内存总量)" LOG_RESET_COLOR,
             "total_allocated_bytes", info->total_allocated_bytes);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10u  " "\033[90m" "(最大连续空闲内存块)" LOG_RESET_COLOR,
             "largest_free_block", info->largest_free_block);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10u  " "\033[90m" "(历史最小空闲内存总量)" LOG_RESET_COLOR,
             "minimum_free_bytes", info->minimum_free_bytes);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10u  " "\033[90m" "(已分配的内存块数量)" LOG_RESET_COLOR,
             "allocated_blocks", info->allocated_blocks);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10u  " "\033[90m" "(空闲的内存块数量)" LOG_RESET_COLOR,
             "free_blocks", info->free_blocks);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10u  " "\033[90m" "(总内存块数量)" LOG_RESET_COLOR,
             "total_blocks", info->total_blocks);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10u  " "\033[90m" "(总内存大小)" LOG_RESET_COLOR,
             "total_mem", info->total_free_bytes + info->total_allocated_bytes);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10" PRIu32 "\033[90m" "(malloc计数)" LOG_RESET_COLOR,
             "malloc_count", qmsd_malloc_count);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "😭 %-24s %10" PRIu32 "\033[90m" "(free计数)" LOG_RESET_COLOR,
             "free_count", qmsd_free_count);
}

void qmsd_debug_heap_print(uint32_t caps, uint32_t interval_time) {
    static uint32_t time_last = 0;
    if (xTaskGetTickCount() - time_last > interval_time) {
        time_last = xTaskGetTickCount();
        multi_heap_info_t info;
        heap_caps_get_info(&info, caps);
        if(caps == MALLOC_CAP_INTERNAL) {
            ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "------------------- 😭 Internal Memory 😭 ------------------- " LOG_RESET_COLOR);
        } else if(caps == MALLOC_CAP_SPIRAM) {
            ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "------------------- 😭 PSRAM Memory 😭 ------------------- " LOG_RESET_COLOR);
        } else {
            ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "------------------- 😭 Memory 😭 ------------------- " LOG_RESET_COLOR);
        }
        qmsd_debug_heap_info_dump(&info);
    }
}

void qmsd_debug_dma_heap_print(uint32_t interval_time)
{
    static uint32_t time_last_dma = 0;
    if (xTaskGetTickCount() - time_last_dma <= interval_time) {
        return;
    }
    time_last_dma = xTaskGetTickCount();

    multi_heap_info_t info;

    // ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "------------------- 😭 DMA INTERNAL 😭 ------------------- " LOG_RESET_COLOR);
    // ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "\033[90m" "(MALLOC_CAP_DMA|INTERNAL，外设DMA读写的内部缓冲)" LOG_RESET_COLOR);
    // heap_caps_get_info(&info, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    // qmsd_debug_heap_info_dump(&info);

    // ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "------------------- 😭 DMA PSRAM 😭 ------------------- " LOG_RESET_COLOR);
    // ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "\033[90m" "(MALLOC_CAP_DMA|SPIRAM，依赖芯片是否支持PSRAM DMA)" LOG_RESET_COLOR);
    // heap_caps_get_info(&info, MALLOC_CAP_DMA | MALLOC_CAP_SPIRAM);
    // qmsd_debug_heap_info_dump(&info);

    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "------------------- 😭 DMA ALL 😭 ------------------- " LOG_RESET_COLOR);
    ESP_LOGI(TAG, LOG_COLOR(LOG_COLOR_PURPLE) "\033[90m" "(MALLOC_CAP_DMA，凡标为DMA能力的堆合计)" LOG_RESET_COLOR);
    heap_caps_get_info(&info, MALLOC_CAP_DMA);
    qmsd_debug_heap_info_dump(&info);
}

//static int __malloc_cont =0;
void* qmsd_malloc(size_t size) {
    qmsd_malloc_count++;
    return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void qmsd_free(void* p)
{
    free(p);
    qmsd_free_count++;
}

esp_err_t qmsd_thread_create(TaskFunction_t main_func, const char* const name, const uint32_t stack_size, void* const arg,
                             UBaseType_t prio, TaskHandle_t* const p_handle, BaseType_t core_id, uint8_t stack_in_ext) {
#if CONFIG_SOC_CPU_CORES_NUM < 2
    core_id = 0;
#endif
#ifndef CONFIG_SPIRAM
    stack_in_ext = false;
#endif

    if (stack_in_ext) {
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 2, 0)
        assert(false && "thread in psarm only support idf version >= 5.2.0 !");
#else
#if (configSUPPORT_STATIC_ALLOCATION == 1 && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY == 1)
        if (xTaskCreatePinnedToCoreWithCaps(main_func, name, stack_size, arg, prio, p_handle, core_id, MALLOC_CAP_8BIT | MALLOC_CAP_SPIRAM) != pdPASS) {
            ESP_LOGE(TAG, "Error creating task %s", name);
            goto qmsd_thread_create_error;
        } else {
            ESP_LOGI(TAG, "The %s task allocate stack on external memory", name);
        }
#else
        ESP_LOGE(TAG, "The %s task allocate stack on external memory failed, please enable CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY", name);
        return ESP_FAIL;
#endif
#endif
    } else {
        if (xTaskCreatePinnedToCore(main_func, name, stack_size, arg, prio, p_handle, core_id) != pdPASS) {
            ESP_LOGE(TAG, "Error creating task %s", name);
            goto qmsd_thread_create_error;
        } else {
            ESP_LOGI(TAG, "The %s task allocate stack on internal memory", name);
        }
    }
    return ESP_OK;

qmsd_thread_create_error:
    return ESP_FAIL;
}

void qmsd_thread_delete(TaskHandle_t* p_handle) {
    // 只允许删除当前线程自身
    if (p_handle != NULL) {
        ESP_LOGE(TAG, "qmsd_thread_delete only supports deleting current task (p_handle must be NULL)");
        return;
    }

    // 获取当前任务句柄
    TaskHandle_t current_task = xTaskGetCurrentTaskHandle();

#ifdef CONFIG_SPIRAM
    // 获取当前堆栈指针，通过检查堆栈指针地址来判断是否在PSRAM中
    void* current_stack_ptr = __builtin_frame_address(0);

    // 检查当前堆栈指针是否在PSRAM范围内
    bool stack_in_spiram = esp_ptr_external_ram(current_stack_ptr);

    if (stack_in_spiram) {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
#if (configSUPPORT_STATIC_ALLOCATION == 1 && CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY == 1)
        ESP_LOGI(TAG, "Deleting current task with PSRAM stack using vTaskDeleteWithCaps");
        vTaskDeleteWithCaps(current_task);
#else
        ESP_LOGW(TAG, "PSRAM stack detected but CONFIG_SPIRAM_ALLOW_STACK_EXTERNAL_MEMORY not enabled, using vTaskDelete");
        vTaskDelete(current_task);
#endif
#else
        ESP_LOGW(TAG, "PSRAM stack detected but IDF version < 5.2.0, using vTaskDelete (may cause memory leak)");
        vTaskDelete(current_task);
#endif
    } else {
        ESP_LOGI(TAG, "Deleting current task with internal RAM stack");
        vTaskDelete(current_task);
    }
#else
    ESP_LOGI(TAG, "Deleting current task (SPIRAM not configured)");
    vTaskDelete(current_task);
#endif
}
