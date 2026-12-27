#ifndef FOLDER_SCANNER_UIFORMAT_H
#define FOLDER_SCANNER_UIFORMAT_H

#include <QDateTime>
#include <QLatin1Char>
#include <QLocale>
#include <QString>
#include <QtGlobal>

namespace UiFormat {

inline QString count(quint64 value) {
    const QLocale locale(QLocale::Chinese, QLocale::China);
    return locale.toString(static_cast<qulonglong>(value));
}

inline QString bytes(quint64 value) {
    static const char* const units[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    if (value < 1024) {
        return QStringLiteral("%1 B").arg(value);
    }
    double number = static_cast<double>(value);
    int unit = 0;
    while (number >= 1024.0 && unit < 5) {
        number /= 1024.0;
        ++unit;
    }
    const int decimals = number < 10.0 ? 2 : (number < 100.0 ? 1 : 0);
    return QStringLiteral("%1 %2").arg(QString::number(number, 'f', decimals),
                                        QString::fromLatin1(units[unit]));
}

inline qint64 fileTimeToUnixMs(quint64 file_time) {
    if (file_time == 0) {
        return 0;
    }
    return static_cast<qint64>(file_time / 10000ULL) - 11644473600000LL;
}

inline QString dateTime(quint64 file_time) {
    const qint64 msecs = fileTimeToUnixMs(file_time);
    if (msecs == 0) {
        return QStringLiteral("—");
    }
    return QDateTime::fromMSecsSinceEpoch(msecs).toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

inline QString duration(quint64 elapsed_ms) {
    if (elapsed_ms < 60000) {
        return QStringLiteral("%1 s").arg(QString::number(static_cast<double>(elapsed_ms) / 1000.0, 'f', 2));
    }
    const quint64 total_seconds = elapsed_ms / 1000;
    const quint64 hours = total_seconds / 3600;
    const quint64 minutes = (total_seconds % 3600) / 60;
    const quint64 seconds = total_seconds % 60;
    if (hours > 0) {
        return QStringLiteral("%1 小时 %2 分").arg(hours).arg(minutes);
    }
    return QStringLiteral("%1 分 %2 秒").arg(minutes).arg(seconds, 2, 10, QLatin1Char('0'));
}

inline QString csvField(const QString& value) {
    if (value.isEmpty()) {
        return value;
    }
    /*
     * 防 CSV 公式注入：以 = + - @ 或控制字符开头的文本前加单引号，
     * 再按 CSV 规则转义逗号、引号与换行。
     */
    const QChar first = value.at(0);
    QString safe = value;
    if (first == QLatin1Char('=') || first == QLatin1Char('+') ||
        first == QLatin1Char('-') || first == QLatin1Char('@') ||
        first == QLatin1Char('\t') || first == QLatin1Char('\r')) {
        safe.prepend(QLatin1Char('\''));
    }
    if (!safe.contains(QLatin1Char(',')) &&
        !safe.contains(QLatin1Char('"')) &&
        !safe.contains(QLatin1Char('\n')) &&
        !safe.contains(QLatin1Char('\r'))) {
        return safe;
    }
    safe.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + safe + QLatin1Char('"');
}

}  // namespace UiFormat

#endif  // FOLDER_SCANNER_UIFORMAT_H
