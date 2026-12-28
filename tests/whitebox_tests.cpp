#include "TestHarness.h"
#include "FsTestUtils.h"

#include "PathUtils.h"
#include "ScanTask.h"

#include <windows.h>

#include <string>

namespace {

std::wstring join(const std::wstring& root, const std::wstring& name) {
    return root + L"\\" + name;
}

}  // namespace

TEST_CASE(path_prefix_round_trip) {
    const std::wstring drive = L"C:\\work\\FolderScanner";
    const std::wstring unc = L"\\\\server\\share\\team\\project";

    CHECK(PathUtils::toExtendedPath(drive) == L"\\\\?\\C:\\work\\FolderScanner");
    CHECK(PathUtils::toDisplayPath(L"\\\\?\\C:\\work\\FolderScanner") == drive);
    CHECK(PathUtils::toExtendedPath(L"\\\\?\\C:\\work") == L"\\\\?\\C:\\work");

    CHECK(PathUtils::toExtendedPath(unc) == L"\\\\?\\UNC\\server\\share\\team\\project");
    CHECK(PathUtils::toDisplayPath(L"\\\\?\\UNC\\server\\share\\team\\project") == unc);
    CHECK(PathUtils::toDisplayPath(drive) == drive);
}

TEST_CASE(join_extended_handles_roots) {
    CHECK(PathUtils::joinExtended(L"\\\\?\\C:\\", L"Windows") == L"\\\\?\\C:\\Windows");
    CHECK(PathUtils::joinExtended(L"\\\\?\\C:\\work", L"file.txt") == L"\\\\?\\C:\\work\\file.txt");
    CHECK(PathUtils::joinExtended(L"\\\\?\\UNC\\server\\share", L"dir") == L"\\\\?\\UNC\\server\\share\\dir");
    CHECK(PathUtils::joinExtended(L"", L"item") == L"\\item");
}

TEST_CASE(normalize_root_path_variants) {
    testfs::TempDirectory directory(L"normalize");
    const std::wstring& root = directory.path();

    std::wstring display;
    std::wstring extended;
    DWORD error = 0;

    std::wstring with_slashes = root;
    for (wchar_t& ch : with_slashes) {
        if (ch == L'\\') {
            ch = L'/';
        }
    }
    with_slashes += L"/";
    CHECK_EQ(PathUtils::normalizeRootPath(with_slashes, display, extended, error), FS_OK);
    CHECK(display == root);
    CHECK(extended == L"\\\\?\\" + root);

    CHECK_EQ(PathUtils::normalizeRootPath(root + L"\\child\\..", display, extended, error), FS_OK);
    CHECK(display == root);
    CHECK(extended == L"\\\\?\\" + root);

    CHECK_EQ(PathUtils::normalizeRootPath(testfs::toExtended(root), display, extended, error), FS_OK);
    CHECK(display == root);
    CHECK(extended == L"\\\\?\\" + root);

    CHECK_EQ(PathUtils::normalizeRootPath(L"", display, extended, error), FS_ERR_INVALID_ARGUMENT);
    CHECK(error != ERROR_SUCCESS);

    CHECK_EQ(PathUtils::normalizeRootPath(L"\\\\.\\C:\\", display, extended, error), FS_ERR_INVALID_ARGUMENT);
    CHECK(error == ERROR_INVALID_NAME);

    const std::wstring oversized(33000, L'x');
    CHECK_EQ(PathUtils::normalizeRootPath(oversized, display, extended, error) != FS_OK, true);
}

TEST_CASE(win32_error_mapping_and_formatting) {
    CHECK_EQ(PathUtils::mapWin32Error(ERROR_SUCCESS), FS_OK);
    CHECK_EQ(PathUtils::mapWin32Error(ERROR_FILE_NOT_FOUND), FS_ERR_NOT_FOUND);
    CHECK_EQ(PathUtils::mapWin32Error(ERROR_PATH_NOT_FOUND), FS_ERR_NOT_FOUND);
    CHECK_EQ(PathUtils::mapWin32Error(ERROR_ACCESS_DENIED), FS_ERR_ACCESS_DENIED);
    CHECK_EQ(PathUtils::mapWin32Error(ERROR_DIRECTORY), FS_ERR_NOT_DIRECTORY);
    CHECK_EQ(PathUtils::mapWin32Error(ERROR_FILENAME_EXCED_RANGE), FS_ERR_PATH_TOO_LONG);
    CHECK_EQ(PathUtils::mapWin32Error(ERROR_INVALID_NAME), FS_ERR_INVALID_ARGUMENT);
    CHECK_EQ(PathUtils::mapWin32Error(ERROR_OUTOFMEMORY), FS_ERR_OUT_OF_MEMORY);
    CHECK_EQ(PathUtils::mapWin32Error(0xDEADBEEFu), FS_ERR_UNKNOWN);

    const std::wstring message = PathUtils::formatWin32Error(ERROR_FILE_NOT_FOUND);
    CHECK(!message.empty());
    CHECK(message.find(L'\n') == std::wstring::npos);
    CHECK(message.find(L'\r') == std::wstring::npos);
}

TEST_CASE(task_configuration_clamps_values) {
    ScanTask automatic(L"unused", 0, 0);
    CHECK(automatic.threadCount() >= 2u);
    CHECK(automatic.threadCount() <= 4u);

    ScanTask maximum(L"unused", 999, 5000);
    CHECK_EQ(maximum.threadCount(), 64u);

    ScanTask minimum(L"unused", 1, 1);
    CHECK_EQ(minimum.threadCount(), 1u);
    CHECK_EQ(ScanTask::kDefaultProgressIntervalMs, 33u);
    CHECK_EQ(ScanTask::kMaxWarningDetails, static_cast<size_t>(200));
}

TEST_CASE(task_state_machine_direct) {
    ScanTask task(L"C:\\FolderScanner_Definitely_Missing_Path_42", 2, 5);
    CHECK_EQ(task.status(), FS_STATUS_IDLE);
    CHECK_EQ(task.wait(0), FS_ERR_INVALID_STATE);
    CHECK_EQ(task.fileCount(), 0ull);
    CHECK_EQ(task.warningCount(), 0u);

    ScanCallbacks callbacks{};
    CHECK_EQ(task.setCallbacks(callbacks), FS_OK);

    const int start_result = task.start();
    CHECK_EQ(start_result, FS_ERR_NOT_FOUND);
    CHECK_EQ(task.status(), FS_STATUS_FAILED);
    CHECK(task.fatalError() != nullptr && task.fatalError()[0] != L'\0');
    CHECK_EQ(task.wait(0), FS_OK);
    CHECK_EQ(task.start(), FS_ERR_INVALID_STATE);
    CHECK_EQ(task.setCallbacks(callbacks), FS_ERR_INVALID_STATE);

    const FS_Summary summary = task.summary();
    CHECK_EQ(summary.status, FS_STATUS_FAILED);
    CHECK_EQ(summary.files_scanned, 0ull);
    CHECK_EQ(summary.error_count, 0u);

    FS_FileInfo info{};
    CHECK_EQ(task.fileAt(0, info), FS_ERR_NOT_READY);
    std::wstring warning;
    CHECK_EQ(task.warningAt(0, warning), FS_ERR_INDEX_OUT_OF_RANGE);
}

TEST_CASE(task_direct_scan_and_accessors) {
    testfs::TempDirectory directory(L"direct");
    const std::wstring file_path = join(directory.path(), L"sample.dat");
    testfs::writeFile(file_path, 42);

    ScanTask task(directory.path(), 2, 1);
    CHECK_EQ(task.start(), FS_OK);
    CHECK_EQ(task.wait(5000), FS_OK);
    CHECK_EQ(task.status(), FS_STATUS_COMPLETED);

    FS_ProgressInfo progress{};
    std::wstring current_file;
    task.progress(progress, current_file);
    CHECK_EQ(progress.status, FS_STATUS_COMPLETED);
    CHECK_EQ(progress.files_scanned, 1ull);
    CHECK_EQ(progress.directories_scanned, 1ull);
    CHECK_EQ(progress.total_bytes, 42ull);
    CHECK_EQ(progress.current_file_size, 42ull);
    CHECK(current_file == file_path);

    CHECK_EQ(task.fileCount(), 1ull);
    FS_FileInfo info{};
    CHECK_EQ(task.fileAt(0, info), FS_OK);
    CHECK(info.path != nullptr && std::wstring(info.path) == file_path);
    CHECK_EQ(info.size, 42ull);
    CHECK_EQ(task.fileAt(1, info), FS_ERR_INDEX_OUT_OF_RANGE);
    CHECK_EQ(task.warningCount(), 0u);
    std::wstring warning;
    CHECK_EQ(task.warningAt(0, warning), FS_ERR_INDEX_OUT_OF_RANGE);
}

TEST_CASE(task_batches_wide_directory_queue) {
    testfs::TempDirectory directory(L"wide_batch");
    constexpr int kChildCount = ScanTask::kChildBatchSize + 17;
    for (int i = 0; i < kChildCount; ++i) {
        wchar_t name[32] = {};
        swprintf_s(name, L"dir_%03d", i);
        const std::wstring child = join(directory.path(), name);
        testfs::writeFile(join(child, L"item.dat"), 8);
    }

    ScanTask task(directory.path(), 4, 1);
    CHECK_EQ(task.start(), FS_OK);
    CHECK_EQ(task.wait(10000), FS_OK);
    CHECK_EQ(task.status(), FS_STATUS_COMPLETED);
    const FS_Summary summary = task.summary();
    CHECK_EQ(summary.files_scanned, static_cast<uint64_t>(kChildCount));
    CHECK_EQ(summary.directories_scanned, static_cast<uint64_t>(kChildCount + 1));
    CHECK_EQ(task.fileCount(), static_cast<uint64_t>(kChildCount));
    CHECK_EQ(task.warningCount(), 0u);
}

int main() {
    return test::runAll("FolderScanner white-box tests");
}