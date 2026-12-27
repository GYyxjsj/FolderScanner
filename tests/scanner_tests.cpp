#include "TestHarness.h"
#include "FsTestUtils.h"

#include "folder_scanner/Scanner.hpp"
#include "folder_scanner/ScannerApi.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using folder_scanner::Options;
using folder_scanner::Progress;
using folder_scanner::Scanner;
using folder_scanner::Status;
using folder_scanner::Summary;

namespace {

std::wstring join(const std::wstring& root, const std::wstring& name) {
    return root + L"\\" + name;
}

void createFlatTree(const std::wstring& root, int directory_count, int files_per_directory, uint64_t file_size) {
    for (int d = 0; d < directory_count; ++d) {
        const std::wstring directory = join(root, L"batch_" + std::to_wstring(d));
        for (int f = 0; f < files_per_directory; ++f) {
            testfs::writeFile(join(directory, L"item_" + std::to_wstring(f) + L".bin"),
                              file_size, static_cast<unsigned char>(0x20 + (d % 40)));
        }
    }
}

std::wstring queryCurrentDirectory() {
    std::vector<wchar_t> buffer(32768, L'\0');
    const DWORD length = GetCurrentDirectoryW(static_cast<DWORD>(buffer.size()), buffer.data());
    CHECK(length > 0 && length < buffer.size());
    return std::wstring(buffer.data(), length);
}

}  // namespace

TEST_CASE(api_version_and_argument_validation) {
    CHECK_EQ(fs_api_version(), static_cast<uint32_t>(FS_API_VERSION));
    CHECK_EQ(fs_api_version() >> 16, 1u);

    CHECK(fs_task_create(nullptr, nullptr) == nullptr);
    CHECK(fs_task_create(L"", nullptr) == nullptr);

    FS_Options bad_options = FS_OPTIONS_INIT;
    bad_options.struct_size = 0;
    CHECK(fs_task_create(L"C:\\Windows", &bad_options) == nullptr);

    bad_options = FS_OPTIONS_INIT;
    bad_options.flags = 0x80000000u;
    CHECK(fs_task_create(L"C:\\Windows", &bad_options) == nullptr);

    bad_options = FS_OPTIONS_INIT;
    bad_options.flags = FS_FLAG_SORT_RESULTS;
    FS_Task* sorted_task = fs_task_create(L"C:\\Windows", &bad_options);
    CHECK(sorted_task != nullptr);
    fs_task_destroy(sorted_task);

    // 模拟只认识前两个字段的旧调用方：缺失字段应按默认值处理。
    struct PartialOptions {
        uint32_t struct_size;
        uint32_t thread_count;
    };
    PartialOptions partial{static_cast<uint32_t>(sizeof(PartialOptions)), 2};
    FS_Task* task = fs_task_create(L"C:\\Windows", reinterpret_cast<const FS_Options*>(&partial));
    CHECK(task != nullptr);
    CHECK_EQ(fs_task_status(task), FS_STATUS_IDLE);
    CHECK_EQ(fs_task_wait(task, 0), FS_ERR_INVALID_STATE);
    CHECK_EQ(fs_task_file_count(task), 0ull);
    FS_FileInfo file_info{};
    CHECK_EQ(fs_task_get_file(task, 0, &file_info), FS_ERR_NOT_READY);
    fs_task_destroy(task);

    // 旧版 FS_Callbacks 不含 on_file 字段，DLL 必须按 struct_size 兼容读取。
    struct LegacyCallbacks {
        uint32_t struct_size;
        uint32_t reserved;
        void* user_data;
        FS_ProgressCallback on_progress;
        FS_FinishedCallback on_finished;
    };
    LegacyCallbacks legacy{static_cast<uint32_t>(sizeof(LegacyCallbacks)), 0u, nullptr, nullptr, nullptr};
    FS_Task* legacy_task = fs_task_create(L"C:\\Windows", nullptr);
    CHECK(legacy_task != nullptr);
    CHECK_EQ(fs_task_set_callbacks(legacy_task, reinterpret_cast<const FS_Callbacks*>(&legacy)), FS_OK);
    fs_task_destroy(legacy_task);

    CHECK_EQ(fs_task_set_callbacks(nullptr, nullptr), FS_ERR_INVALID_ARGUMENT);
    CHECK_EQ(fs_task_start(nullptr), FS_ERR_INVALID_ARGUMENT);
    CHECK_EQ(fs_task_wait(nullptr, 0), FS_ERR_INVALID_ARGUMENT);
    CHECK_EQ(fs_task_status(nullptr), FS_STATUS_FAILED);
    CHECK_EQ(fs_task_file_count(nullptr), 0ull);
    CHECK_EQ(fs_task_warning_count(nullptr), 0u);
    CHECK_EQ(fs_task_access_denied_count(nullptr), 0u);
    CHECK(wcscmp(fs_task_fatal_error(nullptr), L"") == 0);
    FS_Summary summary{};
    CHECK_EQ(fs_task_get_summary(nullptr, &summary), FS_ERR_INVALID_ARGUMENT);
    fs_task_cancel(nullptr);
    fs_task_destroy(nullptr);
}

TEST_CASE(recursive_scan_with_cpp_wrapper) {
    testfs::TempDirectory directory(L"recursive");
    const std::wstring& root = directory.path();
    testfs::writeFile(join(root, L"alpha.txt"), 10);
    testfs::writeFile(join(root, L"sub\\beta.bin"), 2048);
    testfs::writeFile(join(root, L"sub\\deep\\gamma.log"), 0);
    testfs::writeFile(join(root, L"中文目录\\测试文件_你好.txt"), 123);

    const std::map<std::wstring, uint64_t> expected = {
        {join(root, L"alpha.txt"), 10},
        {join(root, L"sub\\beta.bin"), 2048},
        {join(root, L"sub\\deep\\gamma.log"), 0},
        {join(root, L"中文目录\\测试文件_你好.txt"), 123},
    };

    Scanner scanner(root, Options{4, 5, true});
    std::mutex mutex;
    std::vector<Progress> progress_events;
    std::vector<Summary> finish_events;
    std::map<std::wstring, uint64_t> file_events;
    std::atomic<bool> finished_flag{false};
    std::atomic<int> progress_after_finish{0};

    scanner.setFileHandler([&](const folder_scanner::FileEvent& event) {
        std::lock_guard<std::mutex> lock(mutex);
        file_events[std::wstring(event.path)] = event.size;
    });
    scanner.setProgressHandler([&](const Progress& progress) {
        if (finished_flag.load(std::memory_order_acquire)) {
            progress_after_finish.fetch_add(1);
        }
        std::lock_guard<std::mutex> lock(mutex);
        progress_events.push_back(progress);
    });
    scanner.setFinishedHandler([&](const Summary& finished) {
        finished_flag.store(true, std::memory_order_release);
        std::lock_guard<std::mutex> lock(mutex);
        finish_events.push_back(finished);
    });

    std::wstring error;
    CHECK_EQ(scanner.start(&error), FS_OK);
    CHECK(error.empty());
    CHECK_EQ(scanner.wait(5000), FS_OK);
    CHECK(scanner.status() == Status::Completed);
    CHECK_EQ(progress_after_finish.load(), 0);

    const Summary summary = scanner.summary();
    CHECK(summary.status == Status::Completed);
    CHECK_EQ(summary.filesScanned, 4ull);
    CHECK_EQ(summary.directoriesScanned, 4ull);
    CHECK_EQ(summary.totalBytes, 2181ull);
    CHECK_EQ(summary.errorCount, 0u);
    CHECK_EQ(summary.skippedReparsePoints, 0ull);

    {
        std::lock_guard<std::mutex> lock(mutex);
        CHECK_EQ(finish_events.size(), static_cast<size_t>(1));
        CHECK(finish_events[0].status == Status::Completed);
        CHECK_EQ(finish_events[0].filesScanned, 4ull);
        CHECK_EQ(finish_events[0].totalBytes, 2181ull);
        CHECK(!progress_events.empty());
    }

    std::map<std::wstring, uint64_t> actual;
    const auto files = scanner.files();
    CHECK_EQ(files.size(), static_cast<size_t>(4));
    for (const auto& file : files) {
        CHECK(file.path.find(L"\\\\?\\") == std::wstring::npos);
        CHECK(file.lastWriteTime > 0);
        CHECK_EQ(file.attributes & FILE_ATTRIBUTE_DIRECTORY, 0u);
        actual[file.path] = file.size;
    }
    CHECK(actual == expected);
    {
        std::lock_guard<std::mutex> lock(mutex);
        CHECK(file_events == expected);
    }
    for (size_t i = 1; i < files.size(); ++i) {
        const int order = CompareStringOrdinal(
            files[i - 1].path.c_str(), static_cast<int>(files[i - 1].path.size()),
            files[i].path.c_str(), static_cast<int>(files[i].path.size()),
            TRUE);
        CHECK(order == CSTR_LESS_THAN || order == CSTR_EQUAL);
    }

    {
        std::lock_guard<std::mutex> lock(mutex);
        uint64_t previous_files = 0;
        uint64_t previous_bytes = 0;
        for (const Progress& progress : progress_events) {
            CHECK(progress.filesScanned >= previous_files);
            CHECK(progress.totalBytes >= previous_bytes);
            previous_files = progress.filesScanned;
            previous_bytes = progress.totalBytes;
        }

        const Progress& last = progress_events.back();
        CHECK(last.status == Status::Completed);
        CHECK_EQ(last.filesScanned, 4ull);
        CHECK_EQ(last.directoriesScanned, 4ull);
        CHECK_EQ(last.totalBytes, 2181ull);
        CHECK_EQ(last.errorCount, 0u);
        CHECK(!last.currentFile.empty());
        const auto current = expected.find(last.currentFile);
        CHECK(current != expected.end());
        CHECK_EQ(last.currentFileSize, current->second);
    }

    const Progress polled = scanner.progress();
    CHECK(polled.status == Status::Completed);
    CHECK_EQ(polled.filesScanned, 4ull);
    CHECK_EQ(polled.totalBytes, 2181ull);
    CHECK(polled.currentFile == progress_events.back().currentFile);
    CHECK_EQ(polled.currentFileSize, progress_events.back().currentFileSize);

    CHECK(scanner.warnings().empty());
    CHECK(scanner.fatalError().empty());

    std::wstring second_error;
    CHECK_EQ(scanner.start(&second_error), FS_ERR_INVALID_STATE);
    scanner.cancel();
    CHECK(scanner.status() == Status::Completed);
    CHECK_EQ(scanner.wait(0), FS_OK);
}

TEST_CASE(empty_directory_completes) {
    testfs::TempDirectory directory(L"empty");
    Scanner scanner(directory.path(), Options{4, 1});

    std::atomic<int> finish_count{0};
    std::atomic<int> last_status{0};
    std::atomic<uint64_t> last_files{999};
    scanner.setProgressHandler([&](const Progress& progress) {
        last_status.store(static_cast<int>(progress.status));
        last_files.store(progress.filesScanned);
    });
    scanner.setFinishedHandler([&](const Summary&) {
        finish_count.fetch_add(1);
    });

    CHECK_EQ(scanner.start(), FS_OK);
    CHECK_EQ(scanner.wait(5000), FS_OK);
    CHECK(scanner.status() == Status::Completed);

    const Summary summary = scanner.summary();
    CHECK_EQ(summary.filesScanned, 0ull);
    CHECK_EQ(summary.directoriesScanned, 1ull);
    CHECK_EQ(summary.totalBytes, 0ull);
    CHECK_EQ(summary.errorCount, 0u);
    CHECK(scanner.files().empty());
    CHECK(scanner.warnings().empty());
    CHECK_EQ(finish_count.load(), 1);
    CHECK_EQ(last_status.load(), static_cast<int>(FS_STATUS_COMPLETED));
    CHECK_EQ(last_files.load(), 0ull);
}

TEST_CASE(relative_path_and_separator_normalization) {
    testfs::TempDirectory directory(L"paths");
    const std::wstring& root = directory.path();
    testfs::writeFile(join(root, L"alpha.txt"), 5);
    testfs::writeFile(join(root, L"sub\\beta.bin"), 100);

    const std::wstring old_cwd = queryCurrentDirectory();
    struct CwdGuard {
        std::wstring old_cwd;
        ~CwdGuard() {
            SetCurrentDirectoryW(testfs::toExtended(old_cwd).c_str());
        }
    } guard{old_cwd};
    CHECK(SetCurrentDirectoryW(testfs::toExtended(root).c_str()) != 0);

    {
        Scanner scanner(L".\\sub/", Options{2, 2});
        CHECK_EQ(scanner.start(), FS_OK);
        CHECK_EQ(scanner.wait(5000), FS_OK);
        CHECK(scanner.status() == Status::Completed);
        const auto files = scanner.files();
        CHECK_EQ(files.size(), static_cast<size_t>(1));
        CHECK(files[0].path == join(root, L"sub\\beta.bin"));
        CHECK_EQ(files[0].size, 100ull);
        CHECK_EQ(scanner.summary().directoriesScanned, 1ull);
    }

    {
        Scanner scanner(L".\\sub\\..\\", Options{2, 2});
        CHECK_EQ(scanner.start(), FS_OK);
        CHECK_EQ(scanner.wait(5000), FS_OK);
        CHECK(scanner.status() == Status::Completed);
        const auto files = scanner.files();
        CHECK_EQ(files.size(), static_cast<size_t>(2));
        CHECK_EQ(scanner.summary().totalBytes, 105ull);
        CHECK_EQ(scanner.summary().directoriesScanned, 2ull);
    }
}

TEST_CASE(long_path_beyond_max_path) {
    testfs::TempDirectory directory(L"longpath");
    std::wstring deep = directory.path();
    for (int i = 0; i < 5; ++i) {
        deep += L"\\" + std::wstring(52, static_cast<wchar_t>(L'a' + i));
    }
    const std::wstring file_path = deep + L"\\deep_file.txt";
    CHECK(file_path.size() > 260);
    testfs::writeFile(file_path, 777);

    Scanner scanner(directory.path(), Options{4, 2});
    CHECK_EQ(scanner.start(), FS_OK);
    CHECK_EQ(scanner.wait(5000), FS_OK);
    CHECK(scanner.status() == Status::Completed);

    const Summary summary = scanner.summary();
    CHECK_EQ(summary.filesScanned, 1ull);
    CHECK_EQ(summary.totalBytes, 777ull);
    CHECK_EQ(summary.directoriesScanned, 6ull);
    CHECK_EQ(summary.errorCount, 0u);

    const auto files = scanner.files();
    CHECK_EQ(files.size(), static_cast<size_t>(1));
    CHECK(files[0].path == file_path);
    CHECK_EQ(files[0].size, 777ull);
    CHECK(scanner.warnings().empty());
}

TEST_CASE(junction_is_not_followed) {
    testfs::TempDirectory directory(L"junction");
    const std::wstring& root = directory.path();
    const std::wstring target = join(root, L"target");
    testfs::writeFile(join(target, L"inside.dat"), 64);
    const std::wstring link = join(root, L"link");
    CHECK(testfs::createJunction(link, target));

    Scanner scanner(root, Options{4, 2});
    CHECK_EQ(scanner.start(), FS_OK);
    CHECK_EQ(scanner.wait(5000), FS_OK);
    CHECK(scanner.status() == Status::Completed);

    const Summary summary = scanner.summary();
    CHECK_EQ(summary.filesScanned, 1ull);
    CHECK_EQ(summary.totalBytes, 64ull);
    CHECK_EQ(summary.directoriesScanned, 2ull);
    CHECK_EQ(summary.skippedReparsePoints, 1ull);
    CHECK_EQ(summary.errorCount, 0u);
    const auto files = scanner.files();
    CHECK_EQ(files.size(), static_cast<size_t>(1));
    CHECK(files[0].path == join(target, L"inside.dat"));
}

namespace {

struct CancelContext {
    FS_Task* task = nullptr;
    std::atomic<int> progress_count{0};
    std::atomic<int> finished_count{0};
    std::atomic<int> finished_status{static_cast<int>(FS_STATUS_IDLE)};
    std::atomic<int> final_progress_status{static_cast<int>(FS_STATUS_IDLE)};
    std::atomic<uint64_t> finished_files{0};
    std::atomic<uint64_t> final_progress_files{0};
    std::atomic<bool> cancel_sent{false};
    std::chrono::steady_clock::time_point cancel_time{};
};

void FS_CALL cancel_progress_callback(const FS_ProgressEvent* event, void* user_data) {
    auto* context = static_cast<CancelContext*>(user_data);
    context->progress_count.fetch_add(1);
    context->final_progress_status.store(static_cast<int>(event->info.status));
    context->final_progress_files.store(event->info.files_scanned);

    if (event->info.status == FS_STATUS_SCANNING &&
        !context->cancel_sent.exchange(true)) {
        // 让工作线程在取消前先产出部分结果，验证“取消后保留部分结果”的语义。
        Sleep(8);
        context->cancel_time = std::chrono::steady_clock::now();
        fs_task_cancel(context->task);
    }
}

void FS_CALL cancel_finished_callback(const FS_Summary* summary, void* user_data) {
    auto* context = static_cast<CancelContext*>(user_data);
    context->finished_count.fetch_add(1);
    context->finished_status.store(static_cast<int>(summary->status));
    context->finished_files.store(summary->files_scanned);
}

}  // namespace

TEST_CASE(cancel_from_progress_callback) {
    testfs::TempDirectory directory(L"cancel_callback");
    createFlatTree(directory.path(), 40, 30, 16);
    constexpr uint64_t kTotalFiles = 40ull * 30ull;

    FS_Options options = FS_OPTIONS_INIT;
    options.thread_count = 4;
    options.progress_interval_ms = 5;

    FS_Task* task = fs_task_create(directory.path().c_str(), &options);
    CHECK(task != nullptr);

    CancelContext context;
    context.task = task;
    FS_Callbacks callbacks = FS_CALLBACKS_INIT;
    callbacks.user_data = &context;
    callbacks.on_progress = &cancel_progress_callback;
    callbacks.on_finished = &cancel_finished_callback;
    CHECK_EQ(fs_task_set_callbacks(task, &callbacks), FS_OK);
    CHECK_EQ(fs_task_start(task), FS_OK);
    CHECK_EQ(fs_task_wait(task, 5000), FS_OK);

    CHECK(context.cancel_sent.load());
    const auto cancel_to_done = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - context.cancel_time);
    CHECK_EQ(fs_task_status(task), FS_STATUS_CANCELLED);
    CHECK_EQ(context.finished_count.load(), 1);
    CHECK_EQ(context.finished_status.load(), static_cast<int>(FS_STATUS_CANCELLED));
    CHECK_EQ(context.final_progress_status.load(), static_cast<int>(FS_STATUS_CANCELLED));
    CHECK(context.progress_count.load() >= 2);
    CHECK(cancel_to_done.count() < 2000);

    FS_Summary summary{};
    CHECK_EQ(fs_task_get_summary(task, &summary), FS_OK);
    CHECK_EQ(summary.status, FS_STATUS_CANCELLED);
    CHECK(summary.files_scanned <= kTotalFiles);
    CHECK_EQ(summary.files_scanned, context.finished_files.load());
    CHECK_EQ(summary.files_scanned, context.final_progress_files.load());
    CHECK_EQ(summary.total_bytes, summary.files_scanned * 16ull);
    CHECK_EQ(fs_task_file_count(task), summary.files_scanned);

    for (uint64_t i = 0; i < summary.files_scanned; ++i) {
        FS_FileInfo info{};
        CHECK_EQ(fs_task_get_file(task, i, &info), FS_OK);
        CHECK(info.path != nullptr && info.path[0] != L'\0');
        CHECK_EQ(info.size, 16ull);
        CHECK(std::wstring(info.path).find(L"\\\\?\\") == std::wstring::npos);
    }

    CHECK_EQ(fs_task_start(task), FS_ERR_INVALID_STATE);
    fs_task_destroy(task);
}

TEST_CASE(cancel_immediately_from_caller) {
    testfs::TempDirectory directory(L"cancel_caller");
    createFlatTree(directory.path(), 40, 20, 24);

    Scanner scanner(directory.path(), Options{4, 5});
    std::atomic<int> finish_count{0};
    std::atomic<int> finish_status{static_cast<int>(Status::Idle)};
    scanner.setFinishedHandler([&](const Summary& summary) {
        finish_count.fetch_add(1);
        finish_status.store(static_cast<int>(summary.status));
    });

    CHECK_EQ(scanner.start(), FS_OK);
    scanner.cancel();
    CHECK_EQ(scanner.wait(3000), FS_OK);
    CHECK(scanner.status() == Status::Cancelled);
    CHECK_EQ(finish_count.load(), 1);
    CHECK_EQ(finish_status.load(), static_cast<int>(FS_STATUS_CANCELLED));

    const Summary summary = scanner.summary();
    CHECK(summary.status == Status::Cancelled);
    CHECK_EQ(summary.totalBytes, summary.filesScanned * 24ull);
    CHECK_EQ(scanner.fileCount(), summary.filesScanned);
    CHECK_EQ(scanner.files().size(), static_cast<size_t>(summary.filesScanned));
    CHECK_EQ(scanner.start(), FS_ERR_INVALID_STATE);
}

TEST_CASE(destructor_cancels_running_task) {
    testfs::TempDirectory directory(L"destructor");
    createFlatTree(directory.path(), 40, 20, 32);

    std::atomic<bool> destroyed{false};
    std::atomic<int> callbacks_after_destroy{0};
    auto scanner = std::make_unique<Scanner>(directory.path(), Options{4, 5});
    scanner->setProgressHandler([&](const Progress&) {
        if (destroyed.load(std::memory_order_acquire)) {
            callbacks_after_destroy.fetch_add(1);
        }
    });
    scanner->setFinishedHandler([&](const Summary&) {
        if (destroyed.load(std::memory_order_acquire)) {
            callbacks_after_destroy.fetch_add(1);
        }
    });
    CHECK_EQ(scanner->start(), FS_OK);

    const auto begin = std::chrono::steady_clock::now();
    scanner.reset();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - begin);
    destroyed.store(true, std::memory_order_release);
    CHECK(elapsed.count() < 3000);

    Sleep(30);
    CHECK_EQ(callbacks_after_destroy.load(), 0);
}

TEST_CASE(concurrent_tasks_are_independent) {
    testfs::TempDirectory directory_a(L"concurrent_a");
    testfs::TempDirectory directory_b(L"concurrent_b");
    testfs::writeFile(join(directory_a.path(), L"one.txt"), 10);
    testfs::writeFile(join(directory_a.path(), L"two.txt"), 20);
    testfs::writeFile(join(directory_b.path(), L"a.bin"), 5);
    testfs::writeFile(join(directory_b.path(), L"b.bin"), 7);
    testfs::writeFile(join(directory_b.path(), L"c.bin"), 9);

    Scanner scanner_a(directory_a.path(), Options{2, 2});
    Scanner scanner_b(directory_b.path(), Options{3, 2});
    CHECK_EQ(scanner_a.start(), FS_OK);
    CHECK_EQ(scanner_b.start(), FS_OK);
    CHECK_EQ(scanner_a.wait(5000), FS_OK);
    CHECK_EQ(scanner_b.wait(5000), FS_OK);
    CHECK(scanner_a.status() == Status::Completed);
    CHECK(scanner_b.status() == Status::Completed);

    const Summary summary_a = scanner_a.summary();
    const Summary summary_b = scanner_b.summary();
    CHECK_EQ(summary_a.filesScanned, 2ull);
    CHECK_EQ(summary_a.totalBytes, 30ull);
    CHECK_EQ(summary_b.filesScanned, 3ull);
    CHECK_EQ(summary_b.totalBytes, 21ull);

    const auto files_a = scanner_a.files();
    const auto files_b = scanner_b.files();
    CHECK_EQ(files_a.size(), static_cast<size_t>(2));
    CHECK_EQ(files_b.size(), static_cast<size_t>(3));
    for (const auto& file : files_a) {
        CHECK(file.path.compare(0, directory_a.path().size(), directory_a.path()) == 0);
    }
    for (const auto& file : files_b) {
        CHECK(file.path.compare(0, directory_b.path().size(), directory_b.path()) == 0);
    }
}

TEST_CASE(invalid_root_paths_fail_synchronously) {
    testfs::TempDirectory directory(L"invalid");
    const std::wstring missing = join(directory.path(), L"does_not_exist");

    {
        Scanner scanner(missing, Options{2, 2});
        std::atomic<int> finished_calls{0};
        scanner.setFinishedHandler([&](const Summary&) { finished_calls.fetch_add(1); });
        std::wstring error;
        CHECK_EQ(scanner.start(&error), FS_ERR_NOT_FOUND);
        CHECK(!error.empty());
        CHECK(scanner.status() == Status::Failed);
        CHECK(scanner.fatalError() == error);
        CHECK_EQ(scanner.wait(0), FS_OK);
        CHECK_EQ(finished_calls.load(), 0);
        CHECK_EQ(scanner.fileCount(), 0ull);
        CHECK(scanner.files().empty());
        CHECK(scanner.warnings().empty());
        CHECK_EQ(scanner.start(&error), FS_ERR_INVALID_STATE);
    }

    {
        const std::wstring file_path = join(directory.path(), L"plain_file.txt");
        testfs::writeFile(file_path, 12);
        Scanner scanner(file_path, Options{2, 2});
        std::wstring error;
        CHECK_EQ(scanner.start(&error), FS_ERR_NOT_DIRECTORY);
        CHECK(!error.empty());
        CHECK(scanner.status() == Status::Failed);
        CHECK_EQ(scanner.wait(0), FS_OK);
    }

    {
        Scanner scanner(L"\\\\.\\C:\\", Options{2, 2});
        std::wstring error;
        CHECK_EQ(scanner.start(&error), FS_ERR_INVALID_ARGUMENT);
        CHECK(!error.empty());
        CHECK(scanner.status() == Status::Failed);
        CHECK_EQ(scanner.wait(0), FS_OK);
    }

    {
        Scanner scanner(L"", Options{2, 2});
        std::wstring error;
        CHECK_EQ(scanner.start(&error), FS_ERR_INVALID_ARGUMENT);
        CHECK(!error.empty());
        CHECK(scanner.status() == Status::Failed);
        CHECK_EQ(scanner.wait(0), FS_ERR_INVALID_STATE);
    }
}

TEST_CASE(c_api_manual_scan_and_buffer_truncation) {
    testfs::TempDirectory directory(L"c_api");
    testfs::writeFile(join(directory.path(), L"first.dat"), 100);
    testfs::writeFile(join(directory.path(), L"sub\\second.dat"), 250);

    FS_Options options = FS_OPTIONS_INIT;
    options.thread_count = 2;
    options.progress_interval_ms = 2;

    FS_Task* task = fs_task_create(directory.path().c_str(), &options);
    CHECK(task != nullptr);
    CHECK_EQ(fs_task_start(task), FS_OK);
    CHECK_EQ(fs_task_wait(task, 5000), FS_OK);
    CHECK_EQ(fs_task_status(task), FS_STATUS_COMPLETED);

    FS_Summary summary{};
    CHECK_EQ(fs_task_get_summary(task, &summary), FS_OK);
    CHECK_EQ(summary.status, FS_STATUS_COMPLETED);
    CHECK_EQ(summary.files_scanned, 2ull);
    CHECK_EQ(summary.directories_scanned, 2ull);
    CHECK_EQ(summary.total_bytes, 350ull);
    CHECK_EQ(summary.error_count, 0u);
    CHECK_EQ(fs_task_file_count(task), 2ull);

    FS_ProgressInfo info{};
    wchar_t tiny[4] = {L'X', L'X', L'X', L'X'};
    uint32_t full_length = 0;
    CHECK_EQ(fs_task_get_progress(task, &info, tiny, 4, &full_length), FS_OK);
    CHECK(full_length > 3);
    CHECK_EQ(wcslen(tiny), 3u);
    CHECK(tiny[3] == L'\0');
    CHECK_EQ(info.status, FS_STATUS_COMPLETED);
    CHECK_EQ(info.files_scanned, 2ull);
    CHECK_EQ(info.total_bytes, 350ull);

    wchar_t full[32768] = {};
    uint32_t written_length = 0;
    CHECK_EQ(fs_task_get_progress(task, &info, full, 32768, &written_length), FS_OK);
    CHECK_EQ(written_length, full_length);
    CHECK_EQ(wcslen(full), full_length);
    CHECK(wcsncmp(tiny, full, 3) == 0);

    CHECK_EQ(fs_task_get_progress(task, nullptr, nullptr, 0, nullptr), FS_ERR_INVALID_ARGUMENT);
    CHECK_EQ(fs_task_get_summary(task, nullptr), FS_ERR_INVALID_ARGUMENT);

    FS_FileInfo file_info{};
    CHECK_EQ(fs_task_get_file(task, 0, &file_info), FS_OK);
    CHECK(file_info.path != nullptr && file_info.path[0] != L'\0');
    CHECK_EQ(fs_task_get_file(task, 2, &file_info), FS_ERR_INDEX_OUT_OF_RANGE);
    CHECK_EQ(fs_task_get_file(task, 0, nullptr), FS_ERR_INVALID_ARGUMENT);

    uint32_t warning_length = 0;
    CHECK_EQ(fs_task_warning_count(task), 0u);
    CHECK_EQ(fs_task_get_warning(task, 0, nullptr, 0, &warning_length), FS_ERR_INDEX_OUT_OF_RANGE);

    fs_task_destroy(task);
}

TEST_CASE(sorted_results_and_zero_copy_result_access) {
    testfs::TempDirectory sorted_directory(L"sorted_results");
    const std::wstring& sorted_root = sorted_directory.path();
    testfs::writeFile(join(sorted_root, L"b.txt"), 3);
    testfs::writeFile(join(sorted_root, L"A.txt"), 1);
    testfs::writeFile(join(sorted_root, L"c.txt"), 2);

    Scanner sorted_scanner(sorted_root, Options{2, 0, true});
    CHECK_EQ(sorted_scanner.accessDeniedCount(), 0u);
    CHECK_EQ(sorted_scanner.start(), FS_OK);
    CHECK_EQ(sorted_scanner.wait(5000), FS_OK);
    CHECK(sorted_scanner.summary().status == Status::Completed);
    CHECK_EQ(sorted_scanner.fileCount(), 3ull);
    const std::vector<folder_scanner::FileEntry> sorted_files = sorted_scanner.files();
    CHECK_EQ(sorted_files.size(), static_cast<size_t>(3));
    CHECK(sorted_files[0].path.size() >= 5 &&
          sorted_files[0].path.compare(sorted_files[0].path.size() - 5, 5, L"A.txt") == 0);
    CHECK(sorted_files[1].path.size() >= 5 &&
          sorted_files[1].path.compare(sorted_files[1].path.size() - 5, 5, L"b.txt") == 0);
    CHECK(sorted_files[2].path.size() >= 5 &&
          sorted_files[2].path.compare(sorted_files[2].path.size() - 5, 5, L"c.txt") == 0);
    CHECK_EQ(sorted_scanner.accessDeniedCount(), 0u);

    // 默认不排序时结果分散在各工作线程桶中，fileAt 必须完整覆盖且不重复。
    testfs::TempDirectory multi_directory(L"multi_buckets");
    const std::wstring& multi_root = multi_directory.path();
    createFlatTree(multi_root, 8, 20, 16);
    Scanner multi_scanner(multi_root, Options{4, 0, false});
    CHECK_EQ(multi_scanner.start(), FS_OK);
    CHECK_EQ(multi_scanner.wait(5000), FS_OK);
    CHECK(multi_scanner.summary().status == Status::Completed);
    const std::vector<folder_scanner::FileEntry> multi_files = multi_scanner.files();
    CHECK_EQ(multi_files.size(), static_cast<size_t>(160));
    std::vector<std::wstring> paths;
    paths.reserve(multi_files.size());
    for (const folder_scanner::FileEntry& entry : multi_files) {
        paths.push_back(entry.path);
    }
    std::sort(paths.begin(), paths.end());
    CHECK(std::adjacent_find(paths.begin(), paths.end()) == paths.end());
}

TEST_CASE(access_denied_count_query_on_idle_task) {
    testfs::TempDirectory directory(L"access_denied_probe");
    FS_Options options = FS_OPTIONS_INIT;
    FS_Task* task = fs_task_create(directory.path().c_str(), &options);
    CHECK(task != nullptr);
    CHECK_EQ(fs_task_access_denied_count(task), 0u);
    fs_task_destroy(task);
}

int main() {
    return test::runAll("FolderScanner black-box tests");
}