#ifndef FOLDER_SCANNER_PATH_UTILS_H
#define FOLDER_SCANNER_PATH_UTILS_H

#include <windows.h>

#include <string>

namespace PathUtils {

/*
 * 将调用方输入规范化为展示路径与 Win32 扩展路径。
 * 返回 FS_OK，或 FS_ERR_* 错误码；系统错误码写入 win_error。
 */
int normalizeRootPath(const std::wstring& input,
                      std::wstring& display_path,
                      std::wstring& extended_path,
                      DWORD& win_error);

// 展示路径 <-> 扩展路径。展示路径不带 \\?\，扩展路径可直接传给 Win32 W API。
std::wstring toExtendedPath(const std::wstring& display_path);
std::wstring toDisplayPath(const std::wstring& extended_path);

// 拼接扩展目录路径与单个文件名/子目录名。
std::wstring joinExtended(const std::wstring& directory, const wchar_t* name);

std::wstring formatWin32Error(DWORD error);
int mapWin32Error(DWORD error);

}  // namespace PathUtils

#endif  // FOLDER_SCANNER_PATH_UTILS_H
