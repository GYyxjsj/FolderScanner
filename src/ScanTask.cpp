#include "ScanTask.h"

#include "PathUtils.h"

#include <algorithm>
#include <exception>
#include <new>
#include <utility>

namespace {

constexpr uint32_t kMinThreads = 1;
constexpr uint32_t kMaxThreads = 64;
constexpr uint32_t kAutoThreadFloor = 2;
constexpr uint32_t kAutoThreadCap = 4;
constexpr uint32_t kMinProgressIntervalMs = 1;
constexpr uint32_t kMaxProgressIntervalMs = 1000;
constexpr uint64_t kProgressFlushFiles = 32;

/*
 * 优先使用大块预读与基本信息模式，减少内核往返；
 * 旧重定向器不支持时回退到普通 FindFirstFileExW。
 */
HANDLE openFindHandle(const std::wstring& pattern, WIN32_FIND_DATAW& data, DWORD& error) noexcept {
    HANDLE handle = FindFirstFileExW(pattern.c_str(),
                                     FindExInfoBasic,
                                     &data,
                                     FindExSearchNameMatch,
                                     nullptr,
                                     FIND_FIRST_EX_LARGE_FETCH);
    if (handle != INVALID_HANDLE_VALUE) {
        error = ERROR_SUCCESS;
        return handle;
    }

    const DWORD first_error = GetLastError();
    if (first_error == ERROR_INVALID_PARAMETER ||
        first_error == ERROR_NOT_SUPPORTED ||
        first_error == ERROR_INVALID_FUNCTION) {
        handle = FindFirstFileExW(pattern.c_str(),
                                  FindExInfoStandard,
                                  &data,
                                  FindExSearchNameMatch,
                                  nullptr,
                                  0);
        if (handle != INVALID_HANDLE_VALUE) {
            error = ERROR_SUCCESS;
            return handle;
        }
        error = GetLastError();
        return INVALID_HANDLE_VALUE;
    }

    error = first_error;
    return INVALID_HANDLE_VALUE;
}

std::wstring isDirectoryMessage(const std::wstring& path, DWORD error) {
    return L"无法访问根目录：" + path + L"（" + PathUtils::formatWin32Error(error) + L"）";
}

uint32_t appendDisplayPath(std::vector<wchar_t>& arena,
                           const std::wstring& directory,
                           const wchar_t* name) {
    const size_t name_length = wcslen(name);
    const bool need_separator = !directory.empty() && directory.back() != L'\\';
    const size_t start = arena.size();
    const size_t required = start + directory.size() + (need_separator ? 1 : 0) + name_length + 1;
    if (arena.capacity() < required) {
        const size_t half = arena.capacity() / 2;
        const size_t grown = arena.capacity() + (half > 1024 ? half : 1024);
        arena.reserve(required > grown ? required : grown);
    }
    arena.insert(arena.end(), directory.begin(), directory.end());
    if (need_separator) {
        arena.push_back(L'\\');
    }
    arena.insert(arena.end(), name, name + name_length);
    arena.push_back(L'\0');
    return static_cast<uint32_t>(arena.size() - start - 1);
}

}  // namespace

uint32_t ScanTask::resolveThreadCount(uint32_t requested) noexcept {
    if (requested != 0) {
        return std::clamp(requested, kMinThreads, kMaxThreads);
    }
    const unsigned int hardware = std::thread::hardware_concurrency();
    const uint32_t suggested = hardware == 0 ? kAutoThreadFloor : static_cast<uint32_t>(hardware);
    return std::clamp(suggested, kAutoThreadFloor, kAutoThreadCap);
}

uint32_t ScanTask::resolveInterval(uint32_t requested) noexcept {
    if (requested == 0) {
        return kDefaultProgressIntervalMs;
    }
    return std::clamp(requested, kMinProgressIntervalMs, kMaxProgressIntervalMs);
}

ScanTask::ScanTask(std::wstring root_path,
                   uint32_t thread_count,
                   uint32_t progress_interval_ms,
                   bool sort_results)
    : input_path_(std::move(root_path)),
      thread_count_(resolveThreadCount(thread_count)),
      progress_interval_ms_(resolveInterval(progress_interval_ms)),
      sort_results_(sort_results) {}

ScanTask::~ScanTask() {
    cancel();
    wait(FS_WAIT_INFINITE);
}

int ScanTask::setCallbacks(const ScanCallbacks& callbacks) {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (status_.load(std::memory_order_acquire) != FS_STATUS_IDLE) {
        return FS_ERR_INVALID_STATE;
    }
    callbacks_ = callbacks;
    return FS_OK;
}

void ScanTask::setSyncFailure(std::wstring message) noexcept {
    try {
        std::lock_guard<std::mutex> lock(fatal_mutex_);
        fatal_error_ = std::move(message);
    } catch (...) {
        // 内存不足时仍要进入失败状态并唤醒等待者。
    }
    status_.store(FS_STATUS_FAILED, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(wait_mutex_);
        finished_ = true;
    }
    wait_cv_.notify_all();
}

int ScanTask::start() {
    std::lock_guard<std::mutex> lock(lifecycle_mutex_);
    if (status_.load(std::memory_order_acquire) != FS_STATUS_IDLE) {
        return FS_ERR_INVALID_STATE;
    }

    try {
        DWORD win_error = ERROR_SUCCESS;
        int result = PathUtils::normalizeRootPath(input_path_, root_display_, root_extended_, win_error);
        if (result != FS_OK) {
            std::wstring message;
            if (result == FS_ERR_PATH_TOO_LONG) {
                message = L"根目录路径过长，超过 Win32 扩展路径上限";
            } else {
                message = L"根目录路径无效：" + input_path_ + L"（" +
                          PathUtils::formatWin32Error(win_error) + L"）";
            }
            setSyncFailure(std::move(message));
            return result;
        }

        const DWORD attributes = GetFileAttributesW(root_extended_.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            result = PathUtils::mapWin32Error(error);
            setSyncFailure(isDirectoryMessage(root_display_, error));
            return result;
        }
        if ((attributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            setSyncFailure(L"根路径不是文件夹：" + root_display_ + L"（" +
                           PathUtils::formatWin32Error(ERROR_DIRECTORY) + L"）");
            return FS_ERR_NOT_DIRECTORY;
        }

        worker_results_.clear();
        worker_results_.resize(thread_count_);
        for (WorkerResults& bucket : worker_results_) {
            bucket.records.reserve(1024);
            bucket.arena.reserve(64 * 1024);
        }
        worker_progress_.clear();
        worker_progress_.reserve(thread_count_);
        for (uint32_t i = 0; i < thread_count_; ++i) {
            worker_progress_.push_back(std::make_unique<WorkerProgress>());
        }
        error_count_.store(0, std::memory_order_relaxed);
        access_denied_count_.store(0, std::memory_order_relaxed);
        {
            std::lock_guard<std::mutex> lock(warnings_mutex_);
            warnings_.clear();
        }
        total_file_count_ = 0;
        sorted_refs_.clear();

        start_time_ = std::chrono::steady_clock::now();
        cancel_requested_.store(false, std::memory_order_relaxed);
        status_.store(FS_STATUS_SCANNING, std::memory_order_release);

        try {
            coordinator_ = std::thread(&ScanTask::coordinatorMain, this);
        } catch (...) {
            setSyncFailure(L"无法创建扫描协调线程");
            return FS_ERR_OUT_OF_MEMORY;
        }
        return FS_OK;
    } catch (const std::bad_alloc&) {
        setSyncFailure(L"启动扫描时内存不足");
        return FS_ERR_OUT_OF_MEMORY;
    } catch (...) {
        setSyncFailure(L"启动扫描失败");
        return FS_ERR_UNKNOWN;
    }
}

void ScanTask::cancel() noexcept {
    if (status_.load(std::memory_order_acquire) != FS_STATUS_SCANNING) {
        return;
    }
    cancel_requested_.store(true, std::memory_order_release);
    {
        // 持锁后再唤醒，避免通知落在“检查完谓词、尚未等待”之间。
        std::lock_guard<std::mutex> lock(queue_mutex_);
    }
    work_cv_.notify_all();
}

int ScanTask::wait(uint32_t timeout_ms) noexcept {
    if (status_.load(std::memory_order_acquire) == FS_STATUS_IDLE) {
        return FS_ERR_INVALID_STATE;
    }

    std::unique_lock<std::mutex> lock(wait_mutex_);
    if (!finished_) {
        if (timeout_ms == FS_WAIT_INFINITE) {
            wait_cv_.wait(lock, [this] { return finished_; });
        } else if (!wait_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                                      [this] { return finished_; })) {
            return FS_WAIT_TIMEOUT;
        }
    }
    // 持锁 join，防止多个等待者重复回收同一线程。
    if (coordinator_.joinable()) {
        coordinator_.join();
    }
    return FS_OK;
}

FS_Status ScanTask::status() const noexcept {
    return status_.load(std::memory_order_acquire);
}

uint64_t ScanTask::elapsedMs() const noexcept {
    if (status_.load(std::memory_order_acquire) == FS_STATUS_IDLE) {
        return 0;
    }
    const uint64_t fixed = final_elapsed_ms_.load(std::memory_order_acquire);
    if (fixed != kElapsedUnset) {
        return fixed;
    }
    const auto now = std::chrono::steady_clock::now();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now - start_time_).count());
}

FS_Summary ScanTask::summary() const {
    const ProgressTotals totals = collectProgress();
    FS_Summary out{};
    out.status = status_.load(std::memory_order_acquire);
    out.error_count = error_count_.load(std::memory_order_relaxed);
    out.files_scanned = totals.files;
    out.directories_scanned = totals.directories;
    out.total_bytes = totals.bytes;
    out.skipped_reparse_points = totals.skipped_reparse;
    out.elapsed_ms = elapsedMs();
    return out;
}

ScanTask::ProgressTotals ScanTask::collectProgress() const {
    // 一次遍历完成计数汇总，并顺便取最新的当前文件，避免二次加锁。
    ProgressTotals totals;
    uint64_t latest_tick = 0;

    for (const auto& slot_ptr : worker_progress_) {
        WorkerProgress& slot = *slot_ptr;
        std::lock_guard<std::mutex> lock(slot.mutex);
        totals.files += slot.files;
        totals.bytes += slot.bytes;
        totals.directories += slot.directories;
        totals.skipped_reparse += slot.skipped_reparse;
        if (slot.last_file_tick > latest_tick) {
            latest_tick = slot.last_file_tick;
            totals.current_file = slot.current_file;
            totals.current_file_size = slot.current_file_size;
        }
    }
    return totals;
}

void ScanTask::fillProgress(FS_ProgressInfo& info, std::wstring& current_file) const {
    const ProgressTotals totals = collectProgress();
    info = FS_ProgressInfo{};
    info.status = status_.load(std::memory_order_acquire);
    info.error_count = error_count_.load(std::memory_order_relaxed);
    info.files_scanned = totals.files;
    info.directories_scanned = totals.directories;
    info.total_bytes = totals.bytes;
    info.skipped_reparse_points = totals.skipped_reparse;
    info.current_file_size = totals.current_file_size;
    info.elapsed_ms = elapsedMs();
    current_file = totals.current_file;
}

void ScanTask::progress(FS_ProgressInfo& info, std::wstring& current_file) const {
    fillProgress(info, current_file);
}

uint64_t ScanTask::fileCount() const noexcept {
    const FS_Status current = status_.load(std::memory_order_acquire);
    if (current != FS_STATUS_COMPLETED && current != FS_STATUS_CANCELLED) {
        return 0;
    }
    return total_file_count_;
}

int ScanTask::fileAt(uint64_t index, FS_FileInfo& info) const noexcept {
    const FS_Status current = status_.load(std::memory_order_acquire);
    if (current != FS_STATUS_COMPLETED && current != FS_STATUS_CANCELLED) {
        return FS_ERR_NOT_READY;
    }
    if (index >= total_file_count_) {
        return FS_ERR_INDEX_OUT_OF_RANGE;
    }

    uint32_t bucket_index = 0;
    uint32_t record_index = 0;
    if (sort_results_) {
        if (index >= sorted_refs_.size()) {
            return FS_ERR_INDEX_OUT_OF_RANGE;
        }
        bucket_index = sorted_refs_[static_cast<size_t>(index)].bucket;
        record_index = sorted_refs_[static_cast<size_t>(index)].index;
    } else {
        uint64_t remaining = index;
        bool found = false;
        for (uint32_t i = 0; i < worker_results_.size(); ++i) {
            const uint64_t bucket_size = worker_results_[i].records.size();
            if (remaining < bucket_size) {
                bucket_index = i;
                record_index = static_cast<uint32_t>(remaining);
                found = true;
                break;
            }
            remaining -= bucket_size;
        }
        if (!found) {
            return FS_ERR_INDEX_OUT_OF_RANGE;
        }
    }

    const WorkerResults& bucket = worker_results_[bucket_index];
    const FileRecord& record = bucket.records[record_index];
    info = FS_FileInfo{};
    info.path = bucket.arena.data() + static_cast<size_t>(record.path_offset);
    info.size = record.size;
    info.last_write_time = record.last_write_time;
    info.attributes = record.attributes;
    return FS_OK;
}

uint32_t ScanTask::warningCount() const noexcept {
    std::lock_guard<std::mutex> lock(warnings_mutex_);
    return static_cast<uint32_t>(warnings_.size());
}

uint32_t ScanTask::accessDeniedCount() const noexcept {
    return access_denied_count_.load(std::memory_order_relaxed);
}

int ScanTask::warningAt(uint32_t index, std::wstring& text) const {
    std::lock_guard<std::mutex> lock(warnings_mutex_);
    if (index >= warnings_.size()) {
        return FS_ERR_INDEX_OUT_OF_RANGE;
    }
    text = warnings_[index];
    return FS_OK;
}

const wchar_t* ScanTask::fatalError() const noexcept {
    // 只在首次失败时写入，终态后指针保持稳定。
    return fatal_error_.empty() ? L"" : fatal_error_.c_str();
}

bool ScanTask::hasFatalError() const noexcept {
    std::lock_guard<std::mutex> lock(fatal_mutex_);
    return !fatal_error_.empty();
}

void ScanTask::failFatal(std::wstring message) noexcept {
    try {
        std::lock_guard<std::mutex> lock(fatal_mutex_);
        if (fatal_error_.empty()) {
            fatal_error_ = std::move(message);
        }
    } catch (...) {
        // 极端内存不足时仍需置为失败并唤醒等待者。
    }
    cancel_requested_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
    }
    work_cv_.notify_all();
}

void ScanTask::enqueueDirectories(std::vector<DirectoryJob>& batch) {
    if (batch.empty()) {
        return;
    }
    size_t added = 0;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        if (cancel_requested_.load(std::memory_order_relaxed)) {
            batch.clear();
            return;
        }
        added = batch.size();
        for (DirectoryJob& job : batch) {
            pending_dirs_.push_back(std::move(job));
        }
        batch.clear();
    }
    // 一次入队一批目录时唤醒所有工作线程，单目录仍只唤醒一个。
    if (added == 1) {
        work_cv_.notify_one();
    } else {
        work_cv_.notify_all();
    }
}

void ScanTask::flushWorkerProgress(size_t worker_index, WorkerResults& results) {
    if (results.pending_files == 0 && results.pending_directories == 0 &&
        results.pending_skipped == 0 && !results.has_current) {
        return;
    }
    /*
     * 工作线程先本地累计，每 32 个文件或扫完一个目录才加锁汇总；
     * 逐文件加锁、复制路径和取时钟的固定开销太高。
     */
    WorkerProgress& slot = *worker_progress_[worker_index];
    std::lock_guard<std::mutex> lock(slot.mutex);
    slot.files += results.pending_files;
    slot.bytes += results.pending_bytes;
    slot.directories += results.pending_directories;
    slot.skipped_reparse += results.pending_skipped;
    if (results.has_current) {
        slot.current_file.assign(results.arena.data() + results.current_path_offset,
                                 results.current_path_length);
        slot.current_file_size = results.current_file_size;
        slot.last_file_tick = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        results.has_current = false;
    }
    results.pending_files = 0;
    results.pending_bytes = 0;
    results.pending_directories = 0;
    results.pending_skipped = 0;
}

void ScanTask::recordWarning(const std::wstring& display_directory, DWORD error) noexcept {
    error_count_.fetch_add(1, std::memory_order_relaxed);
    if (error == ERROR_ACCESS_DENIED) {
        access_denied_count_.fetch_add(1, std::memory_order_relaxed);
    }
    try {
        std::wstring message = display_directory + L"（" +
                               PathUtils::formatWin32Error(error) + L"）";
        std::lock_guard<std::mutex> lock(warnings_mutex_);
        if (warnings_.size() < kMaxWarningDetails) {
            warnings_.push_back(std::move(message));
        }
    } catch (...) {
        // 告警文本记录失败不影响扫描主流程与计数。
    }
}

void ScanTask::scanDirectory(const DirectoryJob& directory,
                             size_t worker_index,
                             WorkerResults& results,
                             std::vector<DirectoryJob>& child_batch) {
    const std::wstring display_directory = PathUtils::toDisplayPath(directory.extended);
    std::wstring& pattern = results.find_pattern;
    pattern.assign(directory.extended);
    if (pattern.empty() || pattern.back() != L'\\') {
        pattern.push_back(L'\\');
    }
    pattern.push_back(L'*');

    WIN32_FIND_DATAW data{};
    DWORD error = ERROR_SUCCESS;
    HANDLE handle = openFindHandle(pattern, data, error);
    if (handle == INVALID_HANDLE_VALUE) {
        if (directory.extended == root_extended_) {
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_NO_MORE_FILES) {
                ++results.pending_directories;  // 空根目录
                return;
            }
            if (error == ERROR_ACCESS_DENIED) {
                access_denied_count_.fetch_add(1, std::memory_order_relaxed);
            }
            failFatal(L"无法枚举根目录：" + root_display_ + L"（" +
                      PathUtils::formatWin32Error(error) + L"）");
            return;
        }
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_NO_MORE_FILES) {
            ++results.pending_directories;  // 空子目录
        } else {
            recordWarning(display_directory, error);
        }
        return;
    }

    struct FindCloser {
        HANDLE handle;
        ~FindCloser() {
            if (handle != INVALID_HANDLE_VALUE) {
                FindClose(handle);
            }
        }
    } closer{handle};

    const FS_FileCallback on_file = callbacks_.on_file;
    void* const callback_user_data = callbacks_.user_data;
    bool cancelled = false;
    for (;;) {
        if (cancel_requested_.load(std::memory_order_relaxed)) {
            cancelled = true;
            break;
        }

        const wchar_t* name = data.cFileName;
        if (wcscmp(name, L".") != 0 && wcscmp(name, L"..") != 0) {
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    ++results.pending_skipped;
                } else {
                    child_batch.push_back(DirectoryJob{PathUtils::joinExtended(directory.extended, name)});
                    if (child_batch.size() >= kChildBatchSize) {
                        enqueueDirectories(child_batch);
                    }
                }
            } else {
                const uint64_t size =
                    (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                FileRecord record;
                record.path_offset = results.arena.size();
                // 每条路径只写入线程私有 arena 一次，避免逐文件分配内存。
                record.path_length = appendDisplayPath(results.arena, display_directory, name);
                record.size = size;
                record.last_write_time =
                    (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) |
                    data.ftLastWriteTime.dwLowDateTime;
                record.attributes = data.dwFileAttributes;
                results.records.push_back(record);
                results.current_path_offset = record.path_offset;
                results.current_path_length = record.path_length;
                results.current_file_size = size;
                results.has_current = true;
                ++results.pending_files;
                results.pending_bytes += size;
                if (on_file != nullptr) {
                    try {
                        on_file(results.arena.data() + record.path_offset,
                                size,
                                callback_user_data);
                    } catch (...) {
                        // 回调异常不外传，避免影响扫描线程。
                    }
                }
                if (results.pending_files >= kProgressFlushFiles) {
                    flushWorkerProgress(worker_index, results);
                }
            }
        }

        if (FindNextFileW(handle, &data) == 0) {
            const DWORD next_error = GetLastError();
            if (next_error != ERROR_NO_MORE_FILES &&
                !cancel_requested_.load(std::memory_order_relaxed)) {
                recordWarning(display_directory, next_error);
            }
            break;
        }
    }

    if (cancelled) {
        child_batch.clear();
    } else {
        if (!child_batch.empty()) {
            enqueueDirectories(child_batch);
        }
        ++results.pending_directories;
    }
}

void ScanTask::workerMain(size_t worker_index) noexcept {
    try {
        WorkerResults& local_results = worker_results_[worker_index];
        std::vector<DirectoryJob> child_batch;
        child_batch.reserve(kChildBatchSize);
        for (;;) {
            DirectoryJob directory;
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                work_cv_.wait(lock, [this] {
                    return cancel_requested_.load(std::memory_order_acquire) ||
                           work_drained_ || !pending_dirs_.empty();
                });
                if (cancel_requested_.load(std::memory_order_acquire) || work_drained_) {
                    break;
                }
                directory = std::move(pending_dirs_.front());
                pending_dirs_.pop_front();
                ++active_dirs_;
            }

            scanDirectory(directory, worker_index, local_results, child_batch);
            // 扫完目录即提交剩余进度，取消时也能保留已统计数量。
            flushWorkerProgress(worker_index, local_results);

            {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                --active_dirs_;
                /* 队列为空且没有活跃目录才算完成，
                 * 否则会在刚弹出目录、子目录尚未入队时误判结束。 */
                if (pending_dirs_.empty() && active_dirs_ == 0) {
                    work_drained_ = true;
                    work_cv_.notify_all();
                }
            }
        }
    } catch (const std::bad_alloc&) {
        failFatal(L"扫描线程内存分配失败");
    } catch (...) {
        failFatal(L"扫描线程发生未预期异常");
    }
}

void ScanTask::progressLoop() noexcept {
    for (;;) {
        emitProgress();
        std::unique_lock<std::mutex> lock(progress_wait_mutex_);
        if (progress_cv_.wait_for(lock, std::chrono::milliseconds(progress_interval_ms_),
                                  [this] { return progress_stop_; })) {
            break;
        }
    }
}

void ScanTask::cleanupWorkers() noexcept {
    bool any_joinable = false;
    for (const auto& worker : workers_) {
        if (worker.joinable()) {
            any_joinable = true;
            break;
        }
    }
    if (!any_joinable) {
        return;
    }

    // 仅异常路径会走到这里：唤醒并回收已创建的工作线程。
    cancel_requested_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
    }
    work_cv_.notify_all();
    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
}

void ScanTask::stopProgressThread() noexcept {
    if (!progress_thread_.joinable()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(progress_wait_mutex_);
        progress_stop_ = true;
    }
    progress_cv_.notify_all();
    progress_thread_.join();
}

void ScanTask::finalizeResults() {
    /*
     * 结果直接保留在各线程桶中，不做复制；
     * 需要排序时只生成 (桶号, 记录号) 引用索引。
     */
    total_file_count_ = 0;
    sorted_refs_.clear();
    for (const WorkerResults& bucket : worker_results_) {
        total_file_count_ += static_cast<uint64_t>(bucket.records.size());
    }
    if (!sort_results_ || total_file_count_ == 0) {
        return;
    }

    sorted_refs_.reserve(static_cast<size_t>(total_file_count_));
    for (uint32_t bucket_index = 0; bucket_index < worker_results_.size(); ++bucket_index) {
        const size_t bucket_size = worker_results_[bucket_index].records.size();
        for (size_t record_index = 0; record_index < bucket_size; ++record_index) {
            sorted_refs_.push_back(SortedRef{bucket_index, static_cast<uint32_t>(record_index)});
        }
    }

    std::sort(sorted_refs_.begin(), sorted_refs_.end(),
              [this](const SortedRef& left_ref, const SortedRef& right_ref) {
                  const WorkerResults& left_bucket = worker_results_[left_ref.bucket];
                  const WorkerResults& right_bucket = worker_results_[right_ref.bucket];
                  const FileRecord& left = left_bucket.records[left_ref.index];
                  const FileRecord& right = right_bucket.records[right_ref.index];
                  const wchar_t* left_path = left_bucket.arena.data() + left.path_offset;
                  const wchar_t* right_path = right_bucket.arena.data() + right.path_offset;
                  const int primary = CompareStringOrdinal(
                      left_path, static_cast<int>(left.path_length),
                      right_path, static_cast<int>(right.path_length),
                      TRUE);
                  if (primary == CSTR_LESS_THAN) {
                      return true;
                  }
                  if (primary == CSTR_GREATER_THAN) {
                      return false;
                  }
                  return std::lexicographical_compare(
                      left_path, left_path + left.path_length,
                      right_path, right_path + right.path_length);
              });
}

void ScanTask::clearResults() noexcept {
    total_file_count_ = 0;
    sorted_refs_.clear();
    sorted_refs_.shrink_to_fit();
    for (WorkerResults& bucket : worker_results_) {
        std::vector<wchar_t>().swap(bucket.arena);
        std::vector<FileRecord>().swap(bucket.records);
        std::wstring().swap(bucket.find_pattern);
    }
    worker_results_.clear();
}

void ScanTask::emitProgress() noexcept {
    if (callbacks_.on_progress == nullptr) {
        return;
    }
    try {
        FS_ProgressInfo info{};
        std::wstring current_file;
        fillProgress(info, current_file);
        FS_ProgressEvent event{};
        event.info = info;
        event.current_file = current_file.c_str();
        callbacks_.on_progress(&event, callbacks_.user_data);
    } catch (...) {
        // 回调边界捕获异常，不传回扫描线程。
    }
}

void ScanTask::emitFinished() noexcept {
    if (callbacks_.on_finished == nullptr) {
        return;
    }
    try {
        const FS_Summary summary_snapshot = summary();
        callbacks_.on_finished(&summary_snapshot, callbacks_.user_data);
    } catch (...) {
        // 回调异常不外传。
    }
}

void ScanTask::coordinatorMain() noexcept {
    bool internal_failure = false;

    try {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            pending_dirs_.push_back(DirectoryJob{root_extended_});
        }
        if (callbacks_.on_progress != nullptr) {
            progress_thread_ = std::thread(&ScanTask::progressLoop, this);
        }

        workers_.reserve(thread_count_);
        for (uint32_t i = 0; i < thread_count_; ++i) {
            workers_.emplace_back(&ScanTask::workerMain, this, static_cast<size_t>(i));
        }
        for (auto& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    } catch (const std::bad_alloc&) {
        internal_failure = true;
        failFatal(L"启动扫描线程时内存不足");
    } catch (const std::exception&) {
        internal_failure = true;
        failFatal(L"创建扫描线程失败");
    } catch (...) {
        internal_failure = true;
        failFatal(L"扫描过程发生未预期异常");
    }

    cleanupWorkers();
    stopProgressThread();
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        pending_dirs_.clear();
    }

    const bool failed = internal_failure || hasFatalError();
    if (!failed) {
        try {
            finalizeResults();
        } catch (const std::bad_alloc&) {
            internal_failure = true;
            clearResults();
            failFatal(L"整理扫描结果时内存不足");
        } catch (...) {
            internal_failure = true;
            clearResults();
            failFatal(L"整理扫描结果失败");
        }
    } else {
        clearResults();
    }

    final_elapsed_ms_.store(elapsedMs(), std::memory_order_release);

    FS_Status final_status = FS_STATUS_COMPLETED;
    if (internal_failure || hasFatalError()) {
        final_status = FS_STATUS_FAILED;
    } else if (cancel_requested_.load(std::memory_order_acquire)) {
        final_status = FS_STATUS_CANCELLED;
    }
    status_.store(final_status, std::memory_order_release);

    // 完成前补发终态进度，随后触发完成回调。
    if (callbacks_.on_progress != nullptr) {
        emitProgress();
    }
    if (callbacks_.on_finished != nullptr) {
        emitFinished();
    }

    {
        std::lock_guard<std::mutex> lock(wait_mutex_);
        finished_ = true;
    }
    wait_cv_.notify_all();
}
