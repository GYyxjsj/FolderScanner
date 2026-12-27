#ifndef FOLDER_SCANNER_ELEVATION_H
#define FOLDER_SCANNER_ELEVATION_H

#include <QString>
#include <QStringList>

namespace elevation {

// 当前进程是否已通过 UAC 提权。
bool isProcessElevated();

/*
 * 将单个参数转成带双引号的命令行参数；路径以反斜杠结尾时按 Windows
 * 参数规则转义末尾反斜杠，避免根目录 "C:\" 吃掉结束引号。
 */
QString quoteArgument(const QString& path);

/*
 * 以 runas 动词重新打开程序并传入参数，发起 UAC 授权。
 * 用户取消授权或系统拒绝启动时返回 false。
 */
bool relaunchElevated(const QString& executablePath, const QStringList& arguments);

}  // namespace elevation

#endif  // FOLDER_SCANNER_ELEVATION_H
