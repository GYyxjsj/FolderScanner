#include "Elevation.h"

#include <QDir>

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

namespace elevation {

bool isProcessElevated() {
#ifdef Q_OS_WIN
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        return false;
    }
    TOKEN_ELEVATION info{};
    DWORD returned = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &info,
                                        sizeof(info), &returned);
    CloseHandle(token);
    return ok != FALSE && info.TokenIsElevated != 0;
#else
    return false;
#endif
}

QString quoteArgument(const QString& path) {
    QString escaped = QDir::toNativeSeparators(path);
    if (escaped.endsWith(QLatin1Char('\\'))) {
        escaped += QLatin1Char('\\');
    }
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

bool relaunchElevated(const QString& executablePath, const QStringList& arguments) {
#ifdef Q_OS_WIN
    QStringList quoted;
    quoted.reserve(arguments.size());
    for (const QString& argument : arguments) {
        quoted.push_back(quoteArgument(argument));
    }
    const QString command_line = quoted.join(QLatin1Char(' '));
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask = SEE_MASK_NOCLOSEPROCESS;
    info.lpVerb = L"runas";
    info.lpFile = reinterpret_cast<LPCWSTR>(executablePath.utf16());
    info.lpParameters = command_line.isEmpty()
                            ? nullptr
                            : reinterpret_cast<LPCWSTR>(command_line.utf16());
    info.nShow = SW_SHOWNORMAL;
    /* 原进程即将退出，允许新提权进程切到前台，
     * 避免出现窗口可见但未激活、键盘无响应。 */
    AllowSetForegroundWindow(ASFW_ANY);
    if (!ShellExecuteExW(&info)) {
        return false;
    }
    if (info.hProcess != nullptr) {
        CloseHandle(info.hProcess);
    }
    return true;
#else
    Q_UNUSED(executablePath);
    Q_UNUSED(arguments);
    return false;
#endif
}

}  // namespace elevation
