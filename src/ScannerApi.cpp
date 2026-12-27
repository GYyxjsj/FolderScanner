#include "folder_scanner/ScannerApi.h"

#include "ScanTask.h"

#include <cstddef>
#include <cstring>
#include <new>
#include <string>
#include <utility>

struct FS_Task {
    FS_Task(std::wstring root_path, uint32_t thread_count, uint32_t progress_interval_ms, bool sort_results)
        : task(std::move(root_path), thread_count, progress_interval_ms, sort_results) {}

    ScanTask task;
};

namespace {

constexpr uint32_t kDefaultThreadCount = 0;
constexpr uint32_t kDefaultProgressIntervalMs = 0;

template <typename T>
bool readVersionedField(const void* source, uint32_t declared_size, size_t offset, T& destination) {
    if (declared_size < offset + sizeof(T)) {
        return false;
    }
    const auto* bytes = static_cast<const unsigned char*>(source);
    std::memcpy(&destination, bytes + offset, sizeof(T));
    return true;
}

bool parseOptions(const FS_Options* input,
                  uint32_t& thread_count,
                  uint32_t& progress_interval_ms,
                  uint32_t& flags) {
    thread_count = kDefaultThreadCount;
    progress_interval_ms = kDefaultProgressIntervalMs;
    flags = 0;
    if (input == nullptr) {
        return true;
    }

    uint32_t struct_size = 0;
    std::memcpy(&struct_size, input, sizeof(struct_size));
    if (struct_size < sizeof(uint32_t)) {
        return false;
    }

    readVersionedField(input, struct_size, offsetof(FS_Options, thread_count), thread_count);
    readVersionedField(input, struct_size, offsetof(FS_Options, progress_interval_ms), progress_interval_ms);
    readVersionedField(input, struct_size, offsetof(FS_Options, flags), flags);
    return (flags & ~FS_FLAG_SORT_RESULTS) == 0;
}

bool parseCallbacks(const FS_Callbacks* input, ScanCallbacks& output) {
    output = ScanCallbacks{};
    if (input == nullptr) {
        return true;
    }

    uint32_t struct_size = 0;
    std::memcpy(&struct_size, input, sizeof(struct_size));
    if (struct_size < sizeof(uint32_t)) {
        return false;
    }

    readVersionedField(input, struct_size, offsetof(FS_Callbacks, user_data), output.user_data);
    readVersionedField(input, struct_size, offsetof(FS_Callbacks, on_progress), output.on_progress);
    readVersionedField(input, struct_size, offsetof(FS_Callbacks, on_finished), output.on_finished);
    readVersionedField(input, struct_size, offsetof(FS_Callbacks, on_file), output.on_file);
    return true;
}

void copyWideString(const std::wstring& source,
                    wchar_t* buffer,
                    uint32_t capacity,
                    uint32_t* length) noexcept {
    const size_t source_length = source.size();
    if (length != nullptr) {
        const size_t clamped = source_length > 0xFFFFFFFFu ? 0xFFFFFFFFu : source_length;
        *length = static_cast<uint32_t>(clamped);
    }
    if (buffer == nullptr || capacity == 0) {
        return;
    }
    const size_t copy_count = source_length < static_cast<size_t>(capacity - 1)
                                  ? source_length
                                  : static_cast<size_t>(capacity - 1);
    if (copy_count > 0) {
        std::memcpy(buffer, source.data(), copy_count * sizeof(wchar_t));
    }
    buffer[copy_count] = L'\0';
}

}  // namespace

uint32_t FS_CALL fs_api_version(void) {
    return FS_API_VERSION;
}

FS_Task* FS_CALL fs_task_create(const wchar_t* root_path, const FS_Options* options) {
    if (root_path == nullptr || root_path[0] == L'\0') {
        return nullptr;
    }
    try {
        uint32_t thread_count = 0;
        uint32_t interval_ms = 0;
        uint32_t flags = 0;
        if (!parseOptions(options, thread_count, interval_ms, flags)) {
            return nullptr;
        }
        return new FS_Task(std::wstring(root_path),
                           thread_count,
                           interval_ms,
                           (flags & FS_FLAG_SORT_RESULTS) != 0);
    } catch (...) {
        return nullptr;
    }
}

int FS_CALL fs_task_set_callbacks(FS_Task* task, const FS_Callbacks* callbacks) {
    if (task == nullptr) {
        return FS_ERR_INVALID_ARGUMENT;
    }
    try {
        ScanCallbacks parsed;
        if (!parseCallbacks(callbacks, parsed)) {
            return FS_ERR_INVALID_ARGUMENT;
        }
        return task->task.setCallbacks(parsed);
    } catch (...) {
        return FS_ERR_UNKNOWN;
    }
}

int FS_CALL fs_task_start(FS_Task* task) {
    if (task == nullptr) {
        return FS_ERR_INVALID_ARGUMENT;
    }
    try {
        return task->task.start();
    } catch (const std::bad_alloc&) {
        return FS_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return FS_ERR_UNKNOWN;
    }
}

void FS_CALL fs_task_cancel(FS_Task* task) {
    if (task != nullptr) {
        task->task.cancel();
    }
}

int FS_CALL fs_task_wait(FS_Task* task, uint32_t timeout_ms) {
    if (task == nullptr) {
        return FS_ERR_INVALID_ARGUMENT;
    }
    try {
        return task->task.wait(timeout_ms);
    } catch (...) {
        return FS_ERR_UNKNOWN;
    }
}

FS_Status FS_CALL fs_task_status(const FS_Task* task) {
    return task != nullptr ? task->task.status() : FS_STATUS_FAILED;
}

int FS_CALL fs_task_get_summary(const FS_Task* task, FS_Summary* summary) {
    if (task == nullptr || summary == nullptr) {
        return FS_ERR_INVALID_ARGUMENT;
    }
    try {
        *summary = task->task.summary();
        return FS_OK;
    } catch (...) {
        return FS_ERR_UNKNOWN;
    }
}

int FS_CALL fs_task_get_progress(const FS_Task* task,
                                 FS_ProgressInfo* info,
                                 wchar_t* path_buffer,
                                 uint32_t path_capacity,
                                 uint32_t* path_length) {
    if (task == nullptr || info == nullptr) {
        return FS_ERR_INVALID_ARGUMENT;
    }
    try {
        FS_ProgressInfo snapshot{};
        std::wstring current_file;
        task->task.progress(snapshot, current_file);
        *info = snapshot;
        copyWideString(current_file, path_buffer, path_capacity, path_length);
        return FS_OK;
    } catch (...) {
        return FS_ERR_UNKNOWN;
    }
}

uint64_t FS_CALL fs_task_file_count(const FS_Task* task) {
    return task != nullptr ? task->task.fileCount() : 0;
}

int FS_CALL fs_task_get_file(const FS_Task* task, uint64_t index, FS_FileInfo* file_info) {
    if (task == nullptr || file_info == nullptr) {
        return FS_ERR_INVALID_ARGUMENT;
    }
    return task->task.fileAt(index, *file_info);
}

uint32_t FS_CALL fs_task_warning_count(const FS_Task* task) {
    return task != nullptr ? task->task.warningCount() : 0;
}

uint32_t FS_CALL fs_task_access_denied_count(const FS_Task* task) {
    return task != nullptr ? task->task.accessDeniedCount() : 0;
}

int FS_CALL fs_task_get_warning(const FS_Task* task,
                                uint32_t index,
                                wchar_t* buffer,
                                uint32_t buffer_capacity,
                                uint32_t* length) {
    if (task == nullptr) {
        return FS_ERR_INVALID_ARGUMENT;
    }
    try {
        std::wstring text;
        const int result = task->task.warningAt(index, text);
        if (result != FS_OK) {
            return result;
        }
        copyWideString(text, buffer, buffer_capacity, length);
        return FS_OK;
    } catch (...) {
        return FS_ERR_UNKNOWN;
    }
}

const wchar_t* FS_CALL fs_task_fatal_error(const FS_Task* task) {
    return task != nullptr ? task->task.fatalError() : L"";
}

void FS_CALL fs_task_destroy(FS_Task* task) {
    delete task;
}