#ifndef FOLDER_SCANNER_MAINWINDOW_H
#define FOLDER_SCANNER_MAINWINDOW_H

#include "folder_scanner/Scanner.hpp"

#include <QMainWindow>
#include <QString>

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

class QCloseEvent;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QResizeEvent;
class QShowEvent;
class QStackedWidget;
class QTableView;
class QTimer;
class QWidget;

class FileFilterProxyModel;
class FileTableModel;

class MainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    void setInitialPath(const QString& path);

public slots:
    void startScan();
    void stopScan();

signals:
    void progressReceived(quint64 generation,
                          quint64 files,
                          quint64 directories,
                          quint64 bytes,
                          quint64 skipped,
                          quint64 currentSize,
                          quint64 elapsedMs,
                          quint32 errors,
                          const QString& currentFile);
    void finishedReceived(quint64 generation,
                          int status,
                          quint64 files,
                          quint64 directories,
                          quint64 bytes,
                          quint64 skipped,
                          quint64 elapsedMs,
                          quint32 errors,
                          const QString& fatalError);

protected:
    void closeEvent(QCloseEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

private slots:
    void handleActionButton();
    void browseDirectory();
    void exportCsv();
    void openSelectedLocation();
    void toggleProcessLog();
    void flushProcessLog();
    void handleProgress(quint64 generation,
                        quint64 files,
                        quint64 directories,
                        quint64 bytes,
                        quint64 skipped,
                        quint64 currentSize,
                        quint64 elapsedMs,
                        quint32 errors,
                        const QString& currentFile);
    void handleFinished(quint64 generation,
                        int status,
                        quint64 files,
                        quint64 directories,
                        quint64 bytes,
                        quint64 skipped,
                        quint64 elapsedMs,
                        quint32 errors,
                        const QString& fatalError);
    void updateResultCount();
    void updateCurrentPathLabel();

private:
    struct PendingLogEntry {
        std::wstring path;
        uint64_t size = 0;
    };

    enum class ConsoleMode {
        None,
        Live,
        Final
    };

    struct LiveConsoleRecord {
        bool is_file = true;
        quint64 line_number = 0;
        quint64 size = 0;
        QString text;
    };

    void buildUi();
    void applyTheme();
    void applyNativeWindowStyle();
    void ensureForegroundActivated();
    QWidget* buildHeader();
    QWidget* buildPathCard();
    QWidget* buildStatsRow();
    QWidget* buildCurrentFileCard();
    QWidget* buildResultsCard();
    QWidget* buildFooter();
    QWidget* createStatCard(const QString& title,
                            const QString& initialValue,
                            QLabel** valueLabel);

    void prepareScanUi();
    void setScanningUi(bool scanning);
    void updateActionButton();
    void handleStartupFailure(const QString& message);
    void setStatusPill(const QString& state, const QString& text);
    void setProgressStyle(const QString& state);
    void setEmptyState(const QString& title, const QString& hint);
    void setFooterDetail(const QString& text);
    void setCurrentFile(const QString& path, quint64 size);
    void setPathInvalid(bool invalid);
    void repolish(QWidget* widget);
    QString defaultFooterDetail() const;
    void drainProcessLog(int maxLines);
    void rebuildConsoleFromResults();
    int consoleTotalLines() const;
    int consolePageCount() const;
    void renderConsolePage(bool scrollToBottom);
    void updateConsolePager(int pageCount, int totalLines);
    void clearConsoleState();

    std::unique_ptr<folder_scanner::Scanner> scanner_;
    bool scan_active_ = false;
    bool cancel_requested_ = false;
    bool console_expanded_ = false;
    bool has_final_results_ = false;
    bool native_style_applied_ = false;
    quint64 scan_generation_ = 0;
    QString current_file_path_;

    std::mutex log_mutex_;
    std::deque<PendingLogEntry> pending_log_;
    size_t dropped_log_count_ = 0;
    std::atomic<bool> capture_log_{false};
    quint64 console_line_number_ = 0;
    std::deque<QString> pending_notice_lines_;
    ConsoleMode console_mode_ = ConsoleMode::None;
    std::deque<LiveConsoleRecord> live_console_records_;
    size_t live_dropped_prefix_ = 0;
    int console_page_ = 0;

    QLineEdit* path_edit_ = nullptr;
    QPushButton* browse_button_ = nullptr;
    QPushButton* action_button_ = nullptr;

    QLabel* files_value_ = nullptr;
    QLabel* size_value_ = nullptr;
    QLabel* dirs_value_ = nullptr;
    QLabel* time_value_ = nullptr;

    QLabel* current_caption_ = nullptr;
    QLabel* current_path_label_ = nullptr;
    QLabel* current_size_badge_ = nullptr;
    QPushButton* toggle_log_button_ = nullptr;
    QPlainTextEdit* process_console_ = nullptr;
    QWidget* console_pager_ = nullptr;
    QPushButton* prev_page_button_ = nullptr;
    QPushButton* next_page_button_ = nullptr;
    QLabel* console_page_label_ = nullptr;
    QTimer* log_flush_timer_ = nullptr;
    QTimer* filter_timer_ = nullptr;
    QProgressBar* scan_bar_ = nullptr;

    QLabel* result_count_label_ = nullptr;
    QLineEdit* filter_edit_ = nullptr;
    QPushButton* export_button_ = nullptr;
    QStackedWidget* result_stack_ = nullptr;
    QTableView* table_ = nullptr;
    QWidget* empty_page_ = nullptr;
    QLabel* empty_title_ = nullptr;
    QLabel* empty_hint_ = nullptr;

    QLabel* status_pill_ = nullptr;
    QLabel* footer_detail_ = nullptr;

    FileTableModel* file_model_ = nullptr;
    FileFilterProxyModel* filter_proxy_ = nullptr;
};

#endif  // FOLDER_SCANNER_MAINWINDOW_H