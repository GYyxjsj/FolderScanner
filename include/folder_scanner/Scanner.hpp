#ifndef FOLDER_SCANNER_SCANNER_HPP
#define FOLDER_SCANNER_SCANNER_HPP

#include "folder_scanner/ScannerApi.h"

#include <cstdint>
#include <cwchar>
#include <functional>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace folder_scanner {

enum class Status : int {
    Idle = FS_STATUS_IDLE,
    Scanning = FS_STATUS_SCANNING,
    Completed = FS_STATUS_COMPLETED,
    Cancelled = FS_STATUS_CANCELLED,
    Failed = FS_STATUS_FAILED
};

inline Status toStatus(FS_Status value) noexcept {
    switch (value) {
    case FS_STATUS_IDLE: return Status::Idle;
    case FS_STATUS_SCANNING: return Status::Scanning;
    case FS_STATUS_COMPLETED: return Status::Completed;
    case FS_STATUS_CANCELLED: return Status::Cancelled;
    default: return Status::Failed;
    }
}

struct Options {
    uint32_t threadCount = 0;          /* 0 = 自动 */
    uint32_t progressIntervalMs = 0;   /* 0 = DLL 默认 33 ms */
    bool sortResults = false;          /* true：结束后按路径排序；false：保持完成顺序 */
};

struct Summary {
    Status status = Status::Idle;
    uint32_t errorCount = 0;
    uint64_t filesScanned = 0;
    uint64_t directoriesScanned = 0;
    uint64_t totalBytes = 0;
    uint64_t skippedReparsePoints = 0;
    uint64_t elapsedMs = 0;
};

struct Progress {
    Status status = Status::Idle;
    uint32_t errorCount = 0;
    uint64_t filesScanned = 0;
    uint64_t directoriesScanned = 0;
    uint64_t totalBytes = 0;
    uint64_t skippedReparsePoints = 0;
    uint64_t currentFileSize = 0;
    uint64_t elapsedMs = 0;
    std::wstring currentFile;
};

struct FileEntry {
    std::wstring path;
    uint64_t size = 0;
    uint64_t lastWriteTime = 0;
    uint32_t attributes = 0;
};

// 逐文件事件，path 仅在回调执行期间有效。
struct FileEvent {
    std::wstring_view path;
    uint64_t size = 0;
};

/*
 * C ABI 的 RAII 包装。
 * 回调在 DLL 线程中执行，禁止在回调内析构或 wait()。
 */
class Scanner {
public:
    using ProgressHandler = std::function<void(const Progress&)>;
    using FinishedHandler = std::function<void(const Summary&)>;
    using FileHandler = std::function<void(const FileEvent&)>;

    explicit Scanner(std::wstring rootPath, Options options = {})
        : rootPath_(std::move(rootPath)) {
        FS_Options raw = FS_OPTIONS_INIT;
        raw.thread_count = options.threadCount;
        raw.progress_interval_ms = options.progressIntervalMs;
        raw.flags = options.sortResults ? FS_FLAG_SORT_RESULTS : 0u;
        task_ = fs_task_create(rootPath_.empty() ? nullptr : rootPath_.c_str(), &raw);
    }

    ~Scanner() {
        if (task_ != nullptr) {
            fs_task_cancel(task_);
            fs_task_wait(task_, FS_WAIT_INFINITE);
            fs_task_destroy(task_);
        }
    }

    Scanner(const Scanner&) = delete;
    Scanner& operator=(const Scanner&) = delete;
    Scanner(Scanner&&) = delete;
    Scanner& operator=(Scanner&&) = delete;

    void setProgressHandler(ProgressHandler handler) {
        progressHandler_ = std::move(handler);
    }

    void setFinishedHandler(FinishedHandler handler) {
        finishedHandler_ = std::move(handler);
    }

    // 工作线程回调，可能并发乱序；实现需线程安全并快速返回。
    void setFileHandler(FileHandler handler) {
        fileHandler_ = std::move(handler);
    }

    int start(std::wstring* errorMessage = nullptr) {
        if (task_ == nullptr) {
            if (errorMessage != nullptr) {
                *errorMessage = L"无法创建扫描任务：路径为空或内存不足";
            }
            return FS_ERR_INVALID_ARGUMENT;
        }

        FS_Callbacks callbacks = FS_CALLBACKS_INIT;
        callbacks.user_data = this;
        callbacks.on_progress = &Scanner::progressThunk;
        callbacks.on_finished = &Scanner::finishedThunk;
        callbacks.on_file = &Scanner::fileThunk;

        int result = fs_task_set_callbacks(task_, &callbacks);
        if (result == FS_OK) {
            result = fs_task_start(task_);
        }
        if (result != FS_OK && errorMessage != nullptr) {
            *errorMessage = fatalError();
        }
        return result;
    }

    void cancel() noexcept {
        if (task_ != nullptr) {
            fs_task_cancel(task_);
        }
    }

    int wait(uint32_t timeoutMs = FS_WAIT_INFINITE) noexcept {
        return task_ != nullptr ? fs_task_wait(task_, timeoutMs) : FS_ERR_INVALID_STATE;
    }

    Status status() const noexcept {
        if (task_ == nullptr) {
            return Status::Failed;
        }
        return toStatus(fs_task_status(task_));
    }

    Summary summary() const {
        Summary out;
        if (task_ == nullptr) {
            out.status = Status::Failed;
            return out;
        }
        FS_Summary raw{};
        if (fs_task_get_summary(task_, &raw) != FS_OK) {
            out.status = Status::Failed;
            return out;
        }
        out.status = toStatus(raw.status);
        out.errorCount = raw.error_count;
        out.filesScanned = raw.files_scanned;
        out.directoriesScanned = raw.directories_scanned;
        out.totalBytes = raw.total_bytes;
        out.skippedReparsePoints = raw.skipped_reparse_points;
        out.elapsedMs = raw.elapsed_ms;
        return out;
    }

    Progress progress() const {
        Progress out;
        if (task_ == nullptr) {
            out.status = Status::Failed;
            return out;
        }

        /*
         * 先用 512 字符栈缓冲；超长路径再分配堆内存，
         * 避免每次轮询都申请 64KB。
         */
        FS_ProgressInfo info{};
        wchar_t stack_buffer[512];
        uint32_t length = 0;
        int result = fs_task_get_progress(task_, &info, stack_buffer,
                                          static_cast<uint32_t>(std::size(stack_buffer)),
                                          &length);
        if (result != FS_OK) {
            out.status = Status::Failed;
            return out;
        }
        std::wstring current_file;
        if (length < std::size(stack_buffer)) {
            current_file.assign(stack_buffer, length);
        } else {
            std::vector<wchar_t> buffer(static_cast<size_t>(length) + 1, L'\0');
            uint32_t actual_length = 0;
            result = fs_task_get_progress(task_, &info, buffer.data(),
                                          static_cast<uint32_t>(buffer.size()),
                                          &actual_length);
            if (result != FS_OK) {
                out.status = Status::Failed;
                return out;
            }
            current_file.assign(buffer.data(), actual_length);
        }

        out.status = toStatus(info.status);
        out.errorCount = info.error_count;
        out.filesScanned = info.files_scanned;
        out.directoriesScanned = info.directories_scanned;
        out.totalBytes = info.total_bytes;
        out.skippedReparsePoints = info.skipped_reparse_points;
        out.currentFileSize = info.current_file_size;
        out.elapsedMs = info.elapsed_ms;
        out.currentFile = std::move(current_file);
        return out;
    }

    uint64_t fileCount() const noexcept {
        return task_ != nullptr ? fs_task_file_count(task_) : 0;
    }

    uint32_t accessDeniedCount() const noexcept {
        return task_ != nullptr ? fs_task_access_denied_count(task_) : 0;
    }

    /*
     * 借用第 index 条结果，任务销毁前有效；
     * 界面直接用于填表，省去中间 vector 拷贝。
     */
    bool fileInfoAt(uint64_t index, FS_FileInfo& info) const noexcept {
        if (task_ == nullptr) {
            return false;
        }
        info = FS_FileInfo{};
        return fs_task_get_file(task_, index, &info) == FS_OK;
    }

    std::vector<FileEntry> files() const {
        std::vector<FileEntry> out;
        if (task_ == nullptr) {
            return out;
        }
        const uint64_t count = fileCount();
        if (count == 0) {
            return out;
        }
        out.reserve(static_cast<size_t>(count));
        for (uint64_t i = 0; i < count; ++i) {
            FS_FileInfo raw{};
            if (!fileInfoAt(i, raw) || raw.path == nullptr) {
                break;
            }
            FileEntry entry;
            entry.path = raw.path;
            entry.size = raw.size;
            entry.lastWriteTime = raw.last_write_time;
            entry.attributes = raw.attributes;
            out.push_back(std::move(entry));
        }
        return out;
    }

    std::vector<std::wstring> warnings() const {
        std::vector<std::wstring> out;
        if (task_ == nullptr) {
            return out;
        }
        const uint32_t count = fs_task_warning_count(task_);
        if (count == 0) {
            return out;
        }
        out.reserve(count);
        std::vector<wchar_t> buffer(40960, L'\0');
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t length = 0;
            if (fs_task_get_warning(task_, i, buffer.data(),
                                    static_cast<uint32_t>(buffer.size()), &length) == FS_OK) {
                out.emplace_back(buffer.data());
            }
        }
        return out;
    }

    std::wstring fatalError() const {
        if (task_ == nullptr) {
            return L"扫描任务未创建";
        }
        const wchar_t* text = fs_task_fatal_error(task_);
        return text != nullptr ? std::wstring(text) : std::wstring();
    }

private:
    static void FS_CALL fileThunk(const wchar_t* path, uint64_t size, void* userData) noexcept {
        auto* self = static_cast<Scanner*>(userData);
        if (self == nullptr || path == nullptr || !self->fileHandler_) {
            return;
        }
        try {
            const FileEvent event{std::wstring_view(path, std::wcslen(path)), size};
            self->fileHandler_(event);
        } catch (...) {
            // 回调异常不外传。
        }
    }

    static void FS_CALL progressThunk(const FS_ProgressEvent* event, void* userData) noexcept {
        auto* self = static_cast<Scanner*>(userData);
        if (self == nullptr || event == nullptr || !self->progressHandler_) {
            return;
        }
        try {
            Progress progress;
            progress.status = toStatus(event->info.status);
            progress.errorCount = event->info.error_count;
            progress.filesScanned = event->info.files_scanned;
            progress.directoriesScanned = event->info.directories_scanned;
            progress.totalBytes = event->info.total_bytes;
            progress.skippedReparsePoints = event->info.skipped_reparse_points;
            progress.currentFileSize = event->info.current_file_size;
            progress.elapsedMs = event->info.elapsed_ms;
            if (event->current_file != nullptr) {
                progress.currentFile = event->current_file;
            }
            self->progressHandler_(progress);
        } catch (...) {
            // 回调异常不外传。
        }
    }

    static void FS_CALL finishedThunk(const FS_Summary* summary, void* userData) noexcept {
        auto* self = static_cast<Scanner*>(userData);
        if (self == nullptr || summary == nullptr || !self->finishedHandler_) {
            return;
        }
        try {
            Summary result;
            result.status = toStatus(summary->status);
            result.errorCount = summary->error_count;
            result.filesScanned = summary->files_scanned;
            result.directoriesScanned = summary->directories_scanned;
            result.totalBytes = summary->total_bytes;
            result.skippedReparsePoints = summary->skipped_reparse_points;
            result.elapsedMs = summary->elapsed_ms;
            self->finishedHandler_(result);
        } catch (...) {
            // 回调异常不外传。
        }
    }

    std::wstring rootPath_;
    FS_Task* task_ = nullptr;
    ProgressHandler progressHandler_;
    FinishedHandler finishedHandler_;
    FileHandler fileHandler_;
};

}  // namespace folder_scanner

#endif  // FOLDER_SCANNER_SCANNER_HPP
