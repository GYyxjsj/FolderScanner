#ifndef FOLDER_SCANNER_SCANNER_API_H
#define FOLDER_SCANNER_SCANNER_API_H

/*
 * FolderScanner C ABI
 *
 * 约定：
 *  - 所有路径与文本均为 UTF-16（wchar_t），以 '\0' 结尾。
 *  - 跨 DLL 边界不传递 STL 类型或 C++ 异常。
 *  - 1.x 内不修改既有结构体布局；新增能力通过追加函数或结构体表达。
 *  - 标注为 borrowed 的指针在任务销毁前有效，调用方不得释放。
 */

#include <stdint.h>

#if defined(_WIN32)
#  if defined(FOLDER_SCANNER_BUILD)
#    define FS_API __declspec(dllexport)
#  elif defined(FOLDER_SCANNER_STATIC)
#    define FS_API
#  else
#    define FS_API __declspec(dllimport)
#  endif
#  define FS_CALL __cdecl
#else
#  define FS_API __attribute__((visibility("default")))
#  define FS_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define FS_API_VERSION_MAJOR 1u
#define FS_API_VERSION_MINOR 0u
#define FS_API_VERSION_PATCH 0u
#define FS_API_VERSION ((FS_API_VERSION_MAJOR << 16) | (FS_API_VERSION_MINOR << 8) | FS_API_VERSION_PATCH)

// fs_task_wait 的无限等待值。
#define FS_WAIT_INFINITE 0xFFFFFFFFu

/*
 * 默认不排序结果，扫描结束后按工作线程完成顺序返回，避免在关键路径上做 O(N log N) 比较。
 * 需要确定性排序（按路径不区分大小写）的调用方设置此标志。
 */
#define FS_FLAG_SORT_RESULTS 0x00000001u

typedef struct FS_Task FS_Task;

typedef enum FS_Status {
    FS_STATUS_IDLE = 0,
    FS_STATUS_SCANNING = 1,
    FS_STATUS_COMPLETED = 2,
    FS_STATUS_CANCELLED = 3,
    FS_STATUS_FAILED = 4
} FS_Status;

typedef enum FS_Result {
    FS_OK = 0,
    FS_WAIT_TIMEOUT = 1,
    FS_ERR_INVALID_ARGUMENT = -1,
    FS_ERR_INVALID_STATE = -2,
    FS_ERR_NOT_FOUND = -3,
    FS_ERR_NOT_DIRECTORY = -4,
    FS_ERR_ACCESS_DENIED = -5,
    FS_ERR_OUT_OF_MEMORY = -6,
    FS_ERR_NOT_READY = -7,
    FS_ERR_INDEX_OUT_OF_RANGE = -8,
    FS_ERR_PATH_TOO_LONG = -10,
    FS_ERR_UNKNOWN = -99
} FS_Result;

/*
 * 创建选项。struct_size 必须初始化为 sizeof(FS_Options)；
 * 旧版本调用方传入更小的结构体时，缺失字段按默认值处理。
 */
typedef struct FS_Options {
    uint32_t struct_size;
    uint32_t thread_count;          /* 0 = 自动 */
    uint32_t progress_interval_ms;  /* 0 = 默认 33 ms */
    uint32_t flags;                 /* FS_FLAG_* 位或；未知位返回失败 */
    uint32_t reserved[4];
} FS_Options;

#define FS_OPTIONS_INIT { (uint32_t)sizeof(FS_Options), 0u, 0u, 0u, { 0u, 0u, 0u, 0u } }

typedef struct FS_ProgressInfo {
    FS_Status status;
    uint32_t error_count;               /* 已发生的非致命错误总数 */
    uint64_t files_scanned;
    uint64_t directories_scanned;       /* 已成功枚举的目录数，含根目录 */
    uint64_t total_bytes;
    uint64_t skipped_reparse_points;    /* 未展开的目录重解析点数量 */
    uint64_t current_file_size;         /* 最近发现文件的大小（字节） */
    uint64_t elapsed_ms;
    uint64_t reserved[2];
} FS_ProgressInfo;

typedef struct FS_ProgressEvent {
    FS_ProgressInfo info;
    const wchar_t* current_file;        /* borrowed；可能为空字符串 */
} FS_ProgressEvent;

typedef struct FS_Summary {
    FS_Status status;
    uint32_t error_count;
    uint64_t files_scanned;
    uint64_t directories_scanned;
    uint64_t total_bytes;
    uint64_t skipped_reparse_points;
    uint64_t elapsed_ms;
    uint64_t reserved[2];
} FS_Summary;

typedef struct FS_FileInfo {
    const wchar_t* path;                /* borrowed；完整展示路径，不带 \\?\ 前缀 */
    uint64_t size;                      /* 字节 */
    uint64_t last_write_time;           /* Win32 FILETIME，100ns 自 1601-01-01 UTC */
    uint32_t attributes;                /* Win32 文件属性 */
    uint32_t reserved;
} FS_FileInfo;

/*
 * 回调约定：
 *  - 进度回调由 DLL 内部上报线程触发，完成回调由协调线程触发；
 *  - 同一任务的进度回调与完成回调串行执行，完成回调是最后一次回调；
 *  - on_file 可选的逐文件回调，由工作线程直接触发，可能并发、乱序，用于日志/审计；
 *    实现必须线程安全且快速返回，不需要时留空以避免逐文件开销；
 *  - 回调内可调用 fs_task_cancel / 查询函数，不得调用 fs_task_wait / fs_task_destroy；
 *  - 回调抛出的异常会被截获，不影响扫描任务。
 */
typedef void (FS_CALL *FS_ProgressCallback)(const FS_ProgressEvent* event, void* user_data);
typedef void (FS_CALL *FS_FinishedCallback)(const FS_Summary* summary, void* user_data);
typedef void (FS_CALL *FS_FileCallback)(const wchar_t* path, uint64_t size, void* user_data);

typedef struct FS_Callbacks {
    uint32_t struct_size;
    uint32_t reserved;
    void* user_data;
    FS_ProgressCallback on_progress;
    FS_FinishedCallback on_finished;
    FS_FileCallback on_file;            /* 可选；旧调用方不传此字段时按 NULL 处理 */
} FS_Callbacks;

#define FS_CALLBACKS_INIT { (uint32_t)sizeof(FS_Callbacks), 0u, 0, 0, 0, 0 }

// 返回 API 版本，编码为 0xMMmmpp。
FS_API uint32_t FS_CALL fs_api_version(void);

/*
 * 创建扫描任务。root_path 为空、选项非法或资源不足时返回 NULL。
 * options 可为 NULL，此时使用默认配置。
 */
FS_API FS_Task* FS_CALL fs_task_create(const wchar_t* root_path, const FS_Options* options);

// 设置回调，仅在 IDLE 状态可调用；callbacks 为 NULL 表示清空。
FS_API int FS_CALL fs_task_set_callbacks(FS_Task* task, const FS_Callbacks* callbacks);

// 校验根目录并启动扫描；每个任务只允许启动一次。
FS_API int FS_CALL fs_task_start(FS_Task* task);

// 请求取消，可从任意线程或回调内调用；任务未在扫描时无副作用。
FS_API void FS_CALL fs_task_cancel(FS_Task* task);

/*
 * 等待任务进入终态。timeout_ms 为 FS_WAIT_INFINITE 时无限等待。
 * 返回 FS_OK 表示已结束，FS_WAIT_TIMEOUT 表示超时。
 */
FS_API int FS_CALL fs_task_wait(FS_Task* task, uint32_t timeout_ms);

// 获取状态与汇总快照；扫描中调用可实时监控。
FS_API FS_Status FS_CALL fs_task_status(const FS_Task* task);
FS_API int FS_CALL fs_task_get_summary(const FS_Task* task, FS_Summary* summary);

/*
 * 轮询进度。path_buffer 可为 NULL 或容量为 0；始终截断并补 '\0'，
 * path_length 返回路径的真实长度（不含 '\0'）。
 */
FS_API int FS_CALL fs_task_get_progress(const FS_Task* task,
                                        FS_ProgressInfo* info,
                                        wchar_t* path_buffer,
                                        uint32_t path_capacity,
                                        uint32_t* path_length);

/*
 * 结果访问：仅在 COMPLETED 或 CANCELLED 后可用，CANCELLED 返回部分结果。
 * 顺序：默认按工作线程完成顺序；设置 FS_FLAG_SORT_RESULTS 后按路径不区分大小写排序。
 */
FS_API uint64_t FS_CALL fs_task_file_count(const FS_Task* task);
FS_API int FS_CALL fs_task_get_file(const FS_Task* task,
                                    uint64_t index,
                                    FS_FileInfo* file_info);

// 非致命错误明细：最多保留 200 条，error_count 统计总数。
FS_API uint32_t FS_CALL fs_task_warning_count(const FS_Task* task);
FS_API int FS_CALL fs_task_get_warning(const FS_Task* task,
                                       uint32_t index,
                                       wchar_t* buffer,
                                       uint32_t buffer_capacity,
                                       uint32_t* length);

/*
 * 因 ERROR_ACCESS_DENIED 跳过的目录/枚举次数（不受告警明细 200 条上限影响）。
 * 调用方可用它判断是否需要提权后重试。失败或空闲状态返回 0。
 */
FS_API uint32_t FS_CALL fs_task_access_denied_count(const FS_Task* task);

// 返回致命错误文本（borrowed）；无错误时返回空字符串。
FS_API const wchar_t* FS_CALL fs_task_fatal_error(const FS_Task* task);

// 销毁任务。任务运行中调用会先取消并等待，NULL 安全。
FS_API void FS_CALL fs_task_destroy(FS_Task* task);

#ifdef __cplusplus
}  /* extern "C" */
#endif

#endif /* FOLDER_SCANNER_SCANNER_API_H */
