#include "PathUtils.h"

#include "folder_scanner/ScannerApi.h"

#include <algorithm>
#include <cwctype>

namespace {

constexpr wchar_t kLongPathPrefix[] = L"\\\\?\\";
constexpr wchar_t kUncPrefix[] = L"\\\\";
constexpr wchar_t kUncExtendedPrefix[] = L"\\\\?\\UNC\\";
constexpr size_t kMaxExtendedPathChars = 32767;

bool startsWith(const std::wstring& value, const wchar_t* prefix) {
    const size_t length = wcslen(prefix);
    return value.size() >= length && value.compare(0, length, prefix) == 0;
}

}  // namespace

namespace PathUtils {

int mapWin32Error(DWORD error) {
    switch (error) {
    case ERROR_SUCCESS:
        return FS_OK;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
        return FS_ERR_NOT_FOUND;
    case ERROR_DIRECTORY:
        return FS_ERR_NOT_DIRECTORY;
    case ERROR_ACCESS_DENIED:
        return FS_ERR_ACCESS_DENIED;
    case ERROR_FILENAME_EXCED_RANGE:
        return FS_ERR_PATH_TOO_LONG;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return FS_ERR_OUT_OF_MEMORY;
    case ERROR_INVALID_NAME:
    case ERROR_INVALID_PARAMETER:
        return FS_ERR_INVALID_ARGUMENT;
    default:
        return FS_ERR_UNKNOWN;
    }
}

std::wstring toExtendedPath(const std::wstring& display_path) {
    if (startsWith(display_path, kLongPathPrefix)) {
        return display_path;
    }
    if (startsWith(display_path, kUncPrefix)) {
        return std::wstring(kUncExtendedPrefix) + display_path.substr(2);
    }
    return std::wstring(kLongPathPrefix) + display_path;
}

std::wstring toDisplayPath(const std::wstring& extended_path) {
    if (startsWith(extended_path, kUncExtendedPrefix)) {
        return std::wstring(kUncPrefix) + extended_path.substr(8);
    }
    if (startsWith(extended_path, kLongPathPrefix)) {
        return extended_path.substr(4);
    }
    return extended_path;
}

std::wstring joinExtended(const std::wstring& directory, const wchar_t* name) {
    std::wstring result;
    result.reserve(directory.size() + 1 + wcslen(name));
    result.append(directory);
    if (result.empty() || result.back() != L'\\') {
        result.push_back(L'\\');
    }
    result.append(name);
    return result;
}

std::wstring formatWin32Error(DWORD error) {
    wchar_t* message = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        error,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<wchar_t*>(&message),
        0,
        nullptr);

    std::wstring text;
    if (length != 0 && message != nullptr) {
        text.assign(message, length);
        while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' ||
                                 text.back() == L' ' || text.back() == L'\t')) {
            text.pop_back();
        }
    }
    if (message != nullptr) {
        LocalFree(message);
    }
    if (text.empty()) {
        text = L"Win32 错误 " + std::to_wstring(error);
    }
    return text;
}

int normalizeRootPath(const std::wstring& input,
                      std::wstring& display_path,
                      std::wstring& extended_path,
                      DWORD& win_error) {
    display_path.clear();
    extended_path.clear();
    win_error = ERROR_SUCCESS;

    if (input.empty()) {
        win_error = ERROR_INVALID_PARAMETER;
        return FS_ERR_INVALID_ARGUMENT;
    }

    std::wstring candidate = input;
    std::replace(candidate.begin(), candidate.end(), L'/', L'\\');

    // 拒绝设备命名空间（\\.\），避免生成非法扩展路径。
    if (startsWith(candidate, L"\\\\.\\")) {
        win_error = ERROR_INVALID_NAME;
        return FS_ERR_INVALID_ARGUMENT;
    }

    wchar_t* file_part = nullptr;
    DWORD required = GetFullPathNameW(candidate.c_str(), 0, nullptr, &file_part);
    if (required == 0) {
        win_error = GetLastError();
        return mapWin32Error(win_error);
    }

    std::wstring full_path;
    for (int attempt = 0; attempt < 2; ++attempt) {
        full_path.resize(required);
        const DWORD written = GetFullPathNameW(
            candidate.c_str(), required, full_path.data(), &file_part);
        if (written == 0) {
            win_error = GetLastError();
            return mapWin32Error(win_error);
        }
        if (written < required) {
            full_path.resize(written);
            break;
        }
        // 极少数情况下路径长度在两次调用间增长，按新长度重试一次。
        required = written;
        full_path.clear();
    }
    if (full_path.empty()) {
        win_error = ERROR_INVALID_NAME;
        return FS_ERR_INVALID_ARGUMENT;
    }

    std::wstring display;
    if (startsWith(full_path, kUncExtendedPrefix)) {
        display = std::wstring(kUncPrefix) + full_path.substr(8);
    } else if (startsWith(full_path, kLongPathPrefix)) {
        const bool drivePath = full_path.size() >= 6 &&
                               std::iswalpha(full_path[4]) != 0 &&
                               full_path[5] == L':';
        if (!drivePath) {
            win_error = ERROR_INVALID_NAME;
            return FS_ERR_INVALID_ARGUMENT;
        }
        display = full_path.substr(4);
    } else {
        display = full_path;
    }

    // 盘符根目录保留末尾 '\'，普通目录去掉尾部分隔符，统一拼接规则。
    while (display.size() > 1 && display.back() == L'\\') {
        if (display.size() == 3 && display[1] == L':' && display[2] == L'\\') {
            break;
        }
        display.pop_back();
    }
    if (display.size() == 2 && display[1] == L':') {
        display.push_back(L'\\');
    }

    if (display.empty() || display.size() + 8 > kMaxExtendedPathChars) {
        win_error = ERROR_FILENAME_EXCED_RANGE;
        return FS_ERR_PATH_TOO_LONG;
    }

    std::wstring extended = toExtendedPath(display);
    if (extended.size() >= kMaxExtendedPathChars) {
        win_error = ERROR_FILENAME_EXCED_RANGE;
        return FS_ERR_PATH_TOO_LONG;
    }

    display_path = std::move(display);
    extended_path = std::move(extended);
    return FS_OK;
}

}  // namespace PathUtils
