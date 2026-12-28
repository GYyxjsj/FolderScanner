#ifndef FOLDER_SCANNER_SCAN_TASK_H
#define FOLDER_SCANNER_SCAN_TASK_H

#include "folder_scanner/ScannerApi.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct ScanCallbacks {
    void* user_data = nullptr;
    FS_ProgressCallback on_progress = nullptr;
    FS_FinishedCallback on_finished = nullptr;
    FS_FileCallback on_file = nullptr;
};

/*
 * 单次扫描任务。
 * 协调线程负责启动与收尾；工作线程从共享队列取目录，
 * 结果写入线程私有桶；上报线程定时汇总进度并串行回调。
 */
class ScanTask {
public:
    static constexpr uint32_t kDefaultProgressIntervalMs = 33;
    static constexpr size_t kMaxWarningDetails = 200;
    static constexpr uint64_t kElapsedUnset = UINT64_MAX;
    static constexpr size_t kChildBatchSize = 64;

    /*
     * 结果记录只保存路径在线程 arena 中的偏移与长度，
     * 避免逐文件分配 wstring。
     */
    struct FileRecord {
        uint64_t path_offset = 0;
        uint32_t path_length = 0;
        uint32_t attributes = 0;
        uint64_t size = 0;
        uint64_t last_write_time = 0;
    };

    ScanTask(std::wstring root_path,
             uint32_t thread_count,
             uint32_t progress_interval_ms,
             bool sort_results = false);
    ~ScanTask();

    ScanTask(const ScanTask&) = delete;
    ScanTask& operator=(const ScanTask&) = delete;
    ScanTask(ScanTask&&) = delete;
    ScanTask& operator=(ScanTask&&) = delete;

    int setCallbacks(const ScanCallbacks& callbacks);
    int start();
    void cancel() noexcept;
    int wait(uint32_t timeout_ms) noexcept;

    FS_Status status() const noexcept;
    FS_Summary summary() const;
    void progress(FS_ProgressInfo& info, std::wstring& current_file) const;
    uint64_t fileCount() const noexcept;
    int fileAt(uint64_t index, FS_FileInfo& info) const noexcept;
    uint32_t warningCount() const noexcept;
    int warningAt(uint32_t index, std::wstring& text) const;
    uint32_t accessDeniedCount() const noexcept;
    const wchar_t* fatalError() const noexcept;

    uint32_t threadCount() const noexcept { return thread_count_; }

private:
    /*
     * 每个工作线程独占的进度槽，按 cache line 对齐；
     * 仅在工作线程更新、上报或轮询时短暂加锁读取。
     */
    struct alignas(64) WorkerProgress {
        std::mutex mutex;
        std::wstring current_file;
        uint64_t current_file_size = 0;
        uint64_t last_file_tick = 0;
        uint64_t files = 0;
        uint64_t bytes = 0;
        uint64_t directories = 0;
        uint64_t skipped_reparse = 0;
    };

    struct WorkerResults {
        std::vector<wchar_t> arena;
        std::vector<FileRecord> records;
        std::wstring find_pattern;
        uint64_t current_path_offset = 0;
        uint32_t current_path_length = 0;
        uint64_t current_file_size = 0;
        uint64_t pending_files = 0;
        uint64_t pending_bytes = 0;
        uint64_t pending_directories = 0;
        uint64_t pending_skipped = 0;
        bool has_current = false;
    };

    struct SortedRef {
        uint32_t bucket = 0;
        uint32_t index = 0;
    };

    // 入队只保存扩展路径，展示路径在线程内按需还原，减少队列内存。
    struct DirectoryJob {
        std::wstring extended;
    };

    struct ProgressTotals {
        uint64_t files = 0;
        uint64_t directories = 0;
        uint64_t bytes = 0;
        uint64_t skipped_reparse = 0;
        uint64_t current_file_size = 0;
        std::wstring current_file;
    };

    void coordinatorMain() noexcept;
    void cleanupWorkers() noexcept;
    void stopProgressThread() noexcept;
    void workerMain(size_t worker_index) noexcept;
    void scanDirectory(const DirectoryJob& directory,
                       size_t worker_index,
                       WorkerResults& results,
                       std::vector<DirectoryJob>& child_batch);
    void progressLoop() noexcept;

    void enqueueDirectories(std::vector<DirectoryJob>& batch);
    void flushWorkerProgress(size_t worker_index, WorkerResults& results);
    void recordWarning(const std::wstring& directory, DWORD error) noexcept;
    void failFatal(std::wstring message) noexcept;
    void setSyncFailure(std::wstring message) noexcept;
    bool hasFatalError() const noexcept;

    void finalizeResults();
    void clearResults() noexcept;
    ProgressTotals collectProgress() const;
    void fillProgress(FS_ProgressInfo& info, std::wstring& current_file) const;
    void emitProgress() noexcept;
    void emitFinished() noexcept;
    uint64_t elapsedMs() const noexcept;

    static uint32_t resolveThreadCount(uint32_t requested) noexcept;
    static uint32_t resolveInterval(uint32_t requested) noexcept;

    const std::wstring input_path_;
    const uint32_t thread_count_;
    const uint32_t progress_interval_ms_;
    const bool sort_results_;

    std::mutex lifecycle_mutex_;
    ScanCallbacks callbacks_;
    std::atomic<FS_Status> status_{FS_STATUS_IDLE};

    std::wstring root_display_;
    std::wstring root_extended_;
    std::chrono::steady_clock::time_point start_time_{};
    std::atomic<uint64_t> final_elapsed_ms_{kElapsedUnset};

    std::atomic<bool> cancel_requested_{false};
    std::mutex queue_mutex_;
    std::condition_variable work_cv_;
    std::deque<DirectoryJob> pending_dirs_;
    size_t active_dirs_ = 0;
    bool work_drained_ = false;

    std::vector<std::thread> workers_;
    std::thread coordinator_;
    std::thread progress_thread_;
    std::vector<WorkerResults> worker_results_;

    std::mutex progress_wait_mutex_;
    std::condition_variable progress_cv_;
    bool progress_stop_ = false;

    std::atomic<uint32_t> error_count_{0};
    std::atomic<uint32_t> access_denied_count_{0};
    std::vector<std::unique_ptr<WorkerProgress>> worker_progress_;

    mutable std::mutex warnings_mutex_;
    std::vector<std::wstring> warnings_;

    mutable std::mutex fatal_mutex_;
    std::wstring fatal_error_;

    uint64_t total_file_count_ = 0;
    std::vector<SortedRef> sorted_refs_;

    std::mutex wait_mutex_;
    std::condition_variable wait_cv_;
    bool finished_ = false;
};

#endif  // FOLDER_SCANNER_SCAN_TASK_H