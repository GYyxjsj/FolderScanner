#include "Elevation.h"
#include "MainWindow.h"

#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QTimer>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("FolderScanner"));
    QApplication::setOrganizationName(QStringLiteral("FolderScanner"));
    QApplication::setApplicationVersion(QStringLiteral("1.1.0"));

    bool no_elevate = false;
    QString initial_path;
    const QStringList arguments = app.arguments();
    for (int i = 1; i < arguments.size(); ++i) {
        const QString& argument = arguments.at(i);
        if (argument == QStringLiteral("--no-elevate")) {
            no_elevate = true;
        } else if (initial_path.isEmpty() && !argument.startsWith(QLatin1Char('-'))) {
            initial_path = argument;
        }
    }
    if (!initial_path.isEmpty()) {
        const QFileInfo info(initial_path);
        if (info.isRelative()) {
            initial_path = QDir::current().absoluteFilePath(initial_path);
        }
    }

    // 打开程序时申请管理员权限；用户取消 UAC 则继续以普通权限运行。
    if (!no_elevate && !elevation::isProcessElevated()) {
        QStringList forwarded_arguments;
        if (!initial_path.isEmpty()) {
            forwarded_arguments.push_back(QDir::toNativeSeparators(initial_path));
        }
        if (elevation::relaunchElevated(QCoreApplication::applicationFilePath(),
                                        forwarded_arguments)) {
            return 0;
        }
    }

    QApplication::setStyle(QStringLiteral("Fusion"));
    QFont font(QStringLiteral("Microsoft YaHei UI"));
    font.setPointSize(10);
    app.setFont(font);

    MainWindow window;
    if (!initial_path.isEmpty()) {
        window.setInitialPath(initial_path);
    }

    window.show();
    window.raise();
    window.activateWindow();
    if (!initial_path.isEmpty()) {
        QTimer::singleShot(180, &window, &MainWindow::startScan);
    }
    return app.exec();
}