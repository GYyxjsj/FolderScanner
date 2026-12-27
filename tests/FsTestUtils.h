#ifndef FOLDER_SCANNER_FS_TEST_UTILS_H
#define FOLDER_SCANNER_FS_TEST_UTILS_H

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace testfs {

inline std::wstring toExtended(const std::wstring& path) {
    if (path.size() >= 4 && path.compare(0, 4, L"\\\\?\\") == 0) {
        return path;
    }
    if (path.size() >= 2 && path.compare(0, 2, L"\\\\") == 0) {
        return L"\\\\?\\UNC\\" + path.substr(2);
    }
    return L"\\\\?\\" + path;
}

inline std::string toUtf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.c_str(),
                                         static_cast<int>(value.size()),
                                         nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(size > 0 ? size : 0), '\0');
    if (size > 0) {
        WideCharToMultiByte(CP_UTF8, 0, value.c_str(),
                            static_cast<int>(value.size()),
                            out.data(), size, nullptr, nullptr);
    }
    return out;
}

inline std::string narrowPath(const std::wstring& path) {
    return toUtf8(path);
}

inline void throwWin32(const char* action, DWORD error) {
    throw std::runtime_error(std::string(action) + " failed, Win32 error=" + std::to_string(error));
}

inline bool directoryExists(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(toExtended(path).c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

inline void createDirectoryTree(const std::wstring& path) {
    if (directoryExists(path)) {
        return;
    }

    const size_t separator = path.find_last_of(L'\\');
    if (separator != std::wstring::npos && separator > 2) {
        createDirectoryTree(path.substr(0, separator));
    }

    const std::wstring extended = toExtended(path);
    if (!CreateDirectoryW(extended.c_str(), nullptr)) {
        const DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS) {
            throwWin32("CreateDirectoryW", error);
        }
    }
}

inline void writeFile(const std::wstring& path, uint64_t size, unsigned char fill = 0x5A) {
    const size_t separator = path.find_last_of(L'\\');
    if (separator != std::wstring::npos) {
        createDirectoryTree(path.substr(0, separator));
    }

    const std::wstring extended = toExtended(path);
    HANDLE handle = CreateFileW(extended.c_str(),
                                GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr,
                                CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL,
                                nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throwWin32("CreateFileW", GetLastError());
    }

    std::vector<unsigned char> buffer(4096, fill);
    uint64_t remaining = size;
    while (remaining > 0) {
        const DWORD chunk = static_cast<DWORD>(remaining > buffer.size() ? buffer.size() : remaining);
        DWORD written = 0;
        if (!WriteFile(handle, buffer.data(), chunk, &written, nullptr) || written != chunk) {
            const DWORD error = GetLastError();
            CloseHandle(handle);
            throwWin32("WriteFile", error);
        }
        remaining -= written;
    }
    CloseHandle(handle);
}

inline void removeTree(const std::wstring& path) {
    const std::wstring extended = toExtended(path);
    WIN32_FIND_DATAW data{};
    HANDLE handle = FindFirstFileExW((extended + L"\\*").c_str(),
                                     FindExInfoBasic,
                                     &data,
                                     FindExSearchNameMatch,
                                     nullptr,
                                     0);
    if (handle != INVALID_HANDLE_VALUE) {
        do {
            const wchar_t* name = data.cFileName;
            if (wcscmp(name, L".") == 0 || wcscmp(name, L"..") == 0) {
                continue;
            }
            const std::wstring child = extended + L"\\" + name;
            if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    RemoveDirectoryW(child.c_str());
                } else {
                    removeTree(child);
                }
            } else {
                if ((data.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0) {
                    SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                }
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(handle, &data));
        FindClose(handle);
    }
    RemoveDirectoryW(extended.c_str());
}

class TempDirectory {
public:
    explicit TempDirectory(const wchar_t* suffix) {
        wchar_t temp_path[MAX_PATH] = {};
        const DWORD length = GetTempPathW(MAX_PATH, temp_path);
        if (length == 0 || length >= MAX_PATH) {
            throw std::runtime_error("GetTempPathW failed");
        }
        const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
        path_ = std::wstring(temp_path) + L"FolderScannerTests_" +
                std::to_wstring(GetCurrentProcessId()) + L"_" +
                std::to_wstring(tick) + L"_" + suffix;
        createDirectoryTree(path_);
    }

    ~TempDirectory() {
        try {
            removeTree(path_);
        } catch (...) {
        }
    }

    TempDirectory(const TempDirectory&) = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;

    const std::wstring& path() const { return path_; }

private:
    std::wstring path_;
};

inline bool createJunction(const std::wstring& link, const std::wstring& target) {
    std::wstring command = L"cmd.exe /d /s /c \"mklink /J \"" + link + L"\" \"" + target + L"\"\"";
    std::vector<wchar_t> mutable_command(command.begin(), command.end());
    mutable_command.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr,
                        mutable_command.data(),
                        nullptr,
                        nullptr,
                        FALSE,
                        CREATE_NO_WINDOW,
                        nullptr,
                        nullptr,
                        &startup,
                        &process)) {
        return false;
    }
    WaitForSingleObject(process.hProcess, 15000);
    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return exit_code == 0 && directoryExists(link);
}

}  // namespace testfs

#endif  // FOLDER_SCANNER_FS_TEST_UTILS_H