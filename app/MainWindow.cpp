#include "MainWindow.h"

#include "Elevation.h"
#include "FileTableHeaderView.h"
#include "FileTableModel.h"
#include "UiFormat.h"

#include <QAction>
#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QCloseEvent>
#include <QColor>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QFrame>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPixmap>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QSaveFile>
#include <QScrollBar>
#include <QShowEvent>
#include <QSizePolicy>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStringList>
#include <QStyle>
#include <QTableView>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

#ifdef Q_OS_WIN
#include <windows.h>
#include <dwmapi.h>
#endif

namespace {

constexpr int kFooterDetailWidth = 560;
constexpr int kConsoleMinHeight = 110;
constexpr int kConsoleHeight = 168;
constexpr int kLogFlushIntervalMs = 80;
constexpr int kLogFlushLines = 120;
constexpr size_t kMaxPendingLogEntries = 2048;
constexpr int kMaxConsoleFileLines = 30000;
constexpr int kConsolePageLines = 120;

void setTextIfChanged(QLabel* label, const QString& text) {
    if (label != nullptr && label->text() != text) {
        label->setText(text);
    }
}

QIcon makeAppIcon() {
    QPixmap pixmap(128, 128);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);

    QLinearGradient background(0, 0, 128, 128);
    background.setColorAt(0.0, QColor("#3B82F6"));
    background.setColorAt(1.0, QColor("#1D4ED8"));
    painter.setPen(Qt::NoPen);
    painter.setBrush(background);
    painter.drawRoundedRect(QRectF(6, 6, 116, 116), 28, 28);

    painter.setBrush(QColor(219, 234, 254));
    painter.drawRoundedRect(QRectF(27, 33, 34, 24), 8, 8);
    painter.setBrush(QColor("#FFFFFF"));
    painter.drawRoundedRect(QRectF(27, 43, 74, 50), 11, 11);

    QPen ring(QColor("#1D4ED8"), 8.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(ring);
    painter.setBrush(QColor(255, 255, 255, 235));
    painter.drawEllipse(QRectF(68, 55, 31, 31));
    painter.drawLine(QPointF(92, 80), QPointF(104, 93));
    return QIcon(pixmap);
}

QPixmap makeEmptyIllustration() {
    QPixmap pixmap(76, 76);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing, true);

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor("#EEF4FF"));
    painter.drawEllipse(QRectF(3, 3, 70, 70));

    painter.setBrush(QColor("#93C5FD"));
    painter.drawRoundedRect(QRectF(17, 25, 23, 16), 5, 5);
    painter.setBrush(QColor("#BFDBFE"));
    painter.drawRoundedRect(QRectF(17, 31, 42, 26), 6, 6);

    QPen ring(QColor("#2563EB"), 4.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter.setPen(ring);
    painter.setBrush(QColor("#FFFFFF"));
    painter.drawEllipse(QRectF(38, 32, 17, 17));
    painter.drawLine(QPointF(52, 46), QPointF(61, 55));
    return pixmap;
}

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    file_model_ = new FileTableModel(this);
    filter_proxy_ = new FileFilterProxyModel(this);
    filter_proxy_->setSourceModel(file_model_);

    buildUi();
    applyTheme();

    // 大数据量排序/筛选在后台完成，结束后再刷新计数与状态。
    connect(filter_proxy_, &FileFilterProxyModel::rebuildStarted,
            this, &MainWindow::updateResultCount);
    connect(filter_proxy_, &FileFilterProxyModel::rebuildFinished,
            this, &MainWindow::updateResultCount);

    connect(this, &MainWindow::progressReceived,
            this, &MainWindow::handleProgress, Qt::QueuedConnection);
    connect(this, &MainWindow::finishedReceived,
            this, &MainWindow::handleFinished, Qt::QueuedConnection);

    connect(browse_button_, &QPushButton::clicked, this, &MainWindow::browseDirectory);
    connect(action_button_, &QPushButton::clicked, this, &MainWindow::handleActionButton);
    connect(toggle_log_button_, &QPushButton::clicked, this, &MainWindow::toggleProcessLog);
    connect(export_button_, &QPushButton::clicked, this, &MainWindow::exportCsv);
    connect(path_edit_, &QLineEdit::returnPressed, this, &MainWindow::handleActionButton);
    connect(path_edit_, &QLineEdit::textEdited, this, [this]() { setPathInvalid(false); });
    connect(filter_edit_, &QLineEdit::textChanged, this, [this](const QString& text) {
        if (text.trimmed().isEmpty()) {
            filter_timer_->stop();
            filter_proxy_->setFilterText(QString());
            updateResultCount();
        } else {
            filter_timer_->start();
        }
    });
    connect(table_, &QTableView::doubleClicked, this, [this](const QModelIndex&) {
        openSelectedLocation();
    });
    connect(table_, &QTableView::customContextMenuRequested, this, [this](const QPoint& position) {
        const QModelIndex index = table_->indexAt(position);
        if (!index.isValid()) {
            return;
        }
        table_->setCurrentIndex(index);
        QMenu menu(this);
        QAction* reveal_action = menu.addAction(QStringLiteral("在资源管理器中显示"));
        QAction* copy_action = menu.addAction(QStringLiteral("复制完整路径"));
        QAction* chosen = menu.exec(table_->viewport()->mapToGlobal(position));
        if (chosen == reveal_action) {
            openSelectedLocation();
        } else if (chosen == copy_action) {
            const QModelIndex source = filter_proxy_->mapToSource(index);
            const QString path = file_model_->pathAt(source.row());
            if (!path.isEmpty()) {
                QGuiApplication::clipboard()->setText(path);
            }
        }
    });

    setStatusPill(QStringLiteral("idle"), QStringLiteral("就绪"));
    current_caption_->setText(QStringLiteral("当前文件"));
    current_path_label_->setText(QStringLiteral("尚未开始"));
    current_size_badge_->setText(QStringLiteral("—"));
    scan_bar_->setRange(0, 100);
    scan_bar_->setValue(0);
    setProgressStyle(QStringLiteral("idle"));
    setEmptyState(QStringLiteral("尚未扫描"), QStringLiteral("选择文件夹后开始扫描"));
    result_stack_->setCurrentWidget(empty_page_);
    filter_edit_->setEnabled(false);
    export_button_->setEnabled(false);
    setFooterDetail(defaultFooterDetail());
    console_expanded_ = false;
    process_console_->setVisible(false);
    toggle_log_button_->setText(QStringLiteral("展开过程 ▾"));
    log_flush_timer_->start();
}

MainWindow::~MainWindow() {
    capture_log_.store(false, std::memory_order_relaxed);
    if (scanner_) {
        scanner_->cancel();
        scanner_->wait(FS_WAIT_INFINITE);
        scanner_.reset();
    }
}

void MainWindow::setInitialPath(const QString& path) {
    if (path_edit_ == nullptr) {
        return;
    }
    path_edit_->setText(QDir::toNativeSeparators(path));
    path_edit_->setCursorPosition(0);
    setPathInvalid(false);
}

void MainWindow::resizeEvent(QResizeEvent* event) {
    QMainWindow::resizeEvent(event);
    updateCurrentPathLabel();
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    if (!native_style_applied_) {
        native_style_applied_ = true;
        applyNativeWindowStyle();
        QTimer::singleShot(0, this, &MainWindow::ensureForegroundActivated);
    }
}

/*
 * UAC 重启后新进程未必能取得前台焦点；
 * 先 Qt 激活，再用 Win32 检查和 150ms 重试兜底。
 */
void MainWindow::ensureForegroundActivated() {
    if (isMinimized()) {
        showNormal();
    }
    raise();
    activateWindow();
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(winId());
    if (hwnd != nullptr) {
        const HWND foreground = GetForegroundWindow();
        if (foreground != hwnd) {
            const DWORD foreground_thread = foreground != nullptr
                                                ? GetWindowThreadProcessId(foreground, nullptr)
                                                : 0;
            const DWORD current_thread = GetCurrentThreadId();
            const bool attached = foreground_thread != 0 && foreground_thread != current_thread &&
                                  AttachThreadInput(current_thread, foreground_thread, TRUE);
            SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            BringWindowToTop(hwnd);
            SetForegroundWindow(hwnd);
            SetActiveWindow(hwnd);
            if (attached) {
                AttachThreadInput(current_thread, foreground_thread, FALSE);
            }
        }
    }
#endif
    if (!isActiveWindow()) {
        QTimer::singleShot(150, this, [this]() {
            if (isActiveWindow()) {
                return;
            }
            raise();
            activateWindow();
#ifdef Q_OS_WIN
            const HWND hwnd = reinterpret_cast<HWND>(winId());
            if (hwnd != nullptr) {
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                SetForegroundWindow(hwnd);
                SetActiveWindow(hwnd);
            }
#endif
        });
    }
}

void MainWindow::applyNativeWindowStyle() {
#ifdef Q_OS_WIN
    // 用 DWM 属性把标题栏染成页面同色，避免自绘标题栏的兼容问题。
    const HWND hwnd = reinterpret_cast<HWND>(winId());
    if (hwnd == nullptr) {
        return;
    }
    const BOOL dark = FALSE;
    const DWORD corner = 2;  // DWMWCP_ROUND
    const COLORREF caption_color = RGB(243, 245, 249);
    const COLORREF text_color = RGB(15, 23, 42);
    const COLORREF border_color = RGB(226, 232, 240);
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));                 // DWMWA_USE_IMMERSIVE_DARK_MODE
    DwmSetWindowAttribute(hwnd, 33, &corner, sizeof(corner));             // DWMWA_WINDOW_CORNER_PREFERENCE
    DwmSetWindowAttribute(hwnd, 34, &border_color, sizeof(border_color));  // DWMWA_BORDER_COLOR
    DwmSetWindowAttribute(hwnd, 35, &caption_color, sizeof(caption_color));// DWMWA_CAPTION_COLOR
    DwmSetWindowAttribute(hwnd, 36, &text_color, sizeof(text_color));      // DWMWA_TEXT_COLOR
#endif
}

void MainWindow::closeEvent(QCloseEvent* event) {
    capture_log_.store(false, std::memory_order_relaxed);
    ++scan_generation_;
    if (scanner_) {
        scanner_->cancel();
        scanner_->wait(3000);
        scanner_.reset();
    }
    scan_active_ = false;
    event->accept();
}

void MainWindow::buildUi() {
    setWindowTitle(QStringLiteral("FolderScanner"));
    setWindowIcon(makeAppIcon());
    resize(1180, 800);
    setMinimumSize(1040, 720);

    auto* central = new QWidget(this);
    central->setObjectName(QStringLiteral("central"));
    setCentralWidget(central);

    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(26, 22, 26, 16);
    root->setSpacing(14);
    root->addWidget(buildHeader());
    root->addWidget(buildPathCard());
    root->addWidget(buildStatsRow());
    root->addWidget(buildCurrentFileCard());
    root->addWidget(buildResultsCard(), 1);
    root->addWidget(buildFooter());
}

QWidget* MainWindow::buildHeader() {
    auto* header = new QWidget(this);
    auto* layout = new QHBoxLayout(header);
    layout->setContentsMargins(4, 0, 4, 2);
    layout->setSpacing(12);

    auto* title = new QLabel(QStringLiteral("文件夹扫描"), header);
    title->setObjectName(QStringLiteral("title"));

    layout->addWidget(title);
    layout->addStretch(1);
    return header;
}

QWidget* MainWindow::buildPathCard() {
    auto* card = new QFrame(this);
    card->setObjectName(QStringLiteral("card"));
    auto* layout = new QHBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);

    auto* prefix = new QLabel(QStringLiteral("目录"), card);
    prefix->setObjectName(QStringLiteral("inputLabel"));

    path_edit_ = new QLineEdit(card);
    path_edit_->setObjectName(QStringLiteral("pathEdit"));
    path_edit_->setPlaceholderText(QStringLiteral("选择或输入文件夹路径"));
    path_edit_->setClearButtonEnabled(true);

    browse_button_ = new QPushButton(QStringLiteral("浏览"), card);
    browse_button_->setObjectName(QStringLiteral("secondaryButton"));
    browse_button_->setFixedWidth(76);
    browse_button_->setCursor(Qt::PointingHandCursor);

    action_button_ = new QPushButton(QStringLiteral("开始扫描"), card);
    action_button_->setObjectName(QStringLiteral("actionButton"));
    action_button_->setProperty("mode", QStringLiteral("start"));
    action_button_->setFixedWidth(112);
    action_button_->setCursor(Qt::PointingHandCursor);

    layout->addWidget(prefix);
    layout->addWidget(path_edit_, 1);
    layout->addWidget(browse_button_);
    layout->addWidget(action_button_);
    return card;
}

QWidget* MainWindow::createStatCard(const QString& title,
                                    const QString& initial_value,
                                    QLabel** value_label) {
    auto* card = new QFrame(this);
    card->setObjectName(QStringLiteral("statCard"));
    card->setMinimumHeight(86);

    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(18, 13, 18, 14);
    layout->setSpacing(2);

    auto* title_label = new QLabel(title, card);
    title_label->setObjectName(QStringLiteral("statTitle"));

    auto* value = new QLabel(initial_value, card);
    value->setObjectName(QStringLiteral("statValue"));

    layout->addWidget(title_label);
    layout->addWidget(value);

    *value_label = value;
    return card;
}

QWidget* MainWindow::buildStatsRow() {
    auto* row = new QWidget(this);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(14);

    layout->addWidget(createStatCard(QStringLiteral("文件"), QStringLiteral("0"), &files_value_), 1);
    layout->addWidget(createStatCard(QStringLiteral("大小"), QStringLiteral("0 B"), &size_value_), 1);
    layout->addWidget(createStatCard(QStringLiteral("目录"), QStringLiteral("0"), &dirs_value_), 1);
    layout->addWidget(createStatCard(QStringLiteral("用时"), QStringLiteral("0.00 s"), &time_value_), 1);
    return row;
}

QWidget* MainWindow::buildCurrentFileCard() {
    auto* card = new QFrame(this);
    card->setObjectName(QStringLiteral("card"));
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(18, 13, 18, 14);
    layout->setSpacing(8);

    auto* top_row = new QHBoxLayout();
    top_row->setSpacing(8);
    current_caption_ = new QLabel(QStringLiteral("当前文件"), card);
    current_caption_->setObjectName(QStringLiteral("currentCaption"));

    toggle_log_button_ = new QPushButton(QStringLiteral("展开过程 ▾"), card);
    toggle_log_button_->setObjectName(QStringLiteral("linkButton"));
    toggle_log_button_->setCursor(Qt::PointingHandCursor);
    toggle_log_button_->setFocusPolicy(Qt::NoFocus);
    // 固定宽度，避免大小文本变化时把按钮顶得左右移动。
    toggle_log_button_->setFixedWidth(96);

    current_size_badge_ = new QLabel(QStringLiteral("—"), card);
    current_size_badge_->setObjectName(QStringLiteral("sizeBadge"));
    current_size_badge_->setAlignment(Qt::AlignCenter);
    current_size_badge_->setFixedWidth(92);
    top_row->addWidget(current_caption_);
    top_row->addStretch(1);
    top_row->addWidget(toggle_log_button_);
    top_row->addWidget(current_size_badge_);

    current_path_label_ = new QLabel(card);
    current_path_label_->setObjectName(QStringLiteral("currentPath"));
    current_path_label_->setMinimumHeight(22);

    scan_bar_ = new QProgressBar(card);
    scan_bar_->setObjectName(QStringLiteral("scanBar"));
    scan_bar_->setTextVisible(false);
    scan_bar_->setFixedHeight(4);
    scan_bar_->setRange(0, 100);
    scan_bar_->setValue(0);

    process_console_ = new QPlainTextEdit(card);
    process_console_->setObjectName(QStringLiteral("processConsole"));
    process_console_->setReadOnly(true);
    process_console_->setUndoRedoEnabled(false);
    process_console_->setLineWrapMode(QPlainTextEdit::NoWrap);
    process_console_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    process_console_->setMinimumHeight(kConsoleMinHeight);
    process_console_->setMaximumHeight(kConsoleHeight);
    process_console_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);
    process_console_->setPlaceholderText(QStringLiteral("扫描文件记录"));
    process_console_->setFocusPolicy(Qt::ClickFocus);
    QFont mono_font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono_font.setPointSize(9);
    process_console_->setFont(mono_font);

    console_pager_ = new QWidget(card);
    console_pager_->setObjectName(QStringLiteral("consolePager"));
    auto* pager_layout = new QHBoxLayout(console_pager_);
    pager_layout->setContentsMargins(2, 0, 2, 0);
    pager_layout->setSpacing(8);
    prev_page_button_ = new QPushButton(QStringLiteral("上一页"), console_pager_);
    prev_page_button_->setObjectName(QStringLiteral("pagerButton"));
    prev_page_button_->setFocusPolicy(Qt::NoFocus);
    prev_page_button_->setCursor(Qt::PointingHandCursor);
    prev_page_button_->setFixedWidth(58);
    next_page_button_ = new QPushButton(QStringLiteral("下一页"), console_pager_);
    next_page_button_->setObjectName(QStringLiteral("pagerButton"));
    next_page_button_->setFocusPolicy(Qt::NoFocus);
    next_page_button_->setCursor(Qt::PointingHandCursor);
    next_page_button_->setFixedWidth(58);
    console_page_label_ = new QLabel(QStringLiteral("第 1 / 1 页"), console_pager_);
    console_page_label_->setObjectName(QStringLiteral("pagerLabel"));
    console_page_label_->setAlignment(Qt::AlignCenter);
    console_page_label_->setMinimumWidth(190);
    pager_layout->addStretch(1);
    pager_layout->addWidget(prev_page_button_);
    pager_layout->addWidget(console_page_label_);
    pager_layout->addWidget(next_page_button_);
    console_pager_->setVisible(false);
    connect(prev_page_button_, &QPushButton::clicked, this, [this]() {
        if (console_page_ > 0) {
            --console_page_;
            renderConsolePage(false);
        }
    });
    connect(next_page_button_, &QPushButton::clicked, this, [this]() {
        if (console_page_ + 1 < consolePageCount()) {
            ++console_page_;
            renderConsolePage(true);
        }
    });

    log_flush_timer_ = new QTimer(this);
    log_flush_timer_->setInterval(kLogFlushIntervalMs);
    connect(log_flush_timer_, &QTimer::timeout, this, &MainWindow::flushProcessLog);

    layout->addLayout(top_row);
    layout->addWidget(current_path_label_);
    layout->addWidget(scan_bar_);
    layout->addWidget(process_console_);
    layout->addWidget(console_pager_);
    // 高度随展开/收起变化，避免窗口固定大小时控制台与页码条重叠。
    card->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    return card;
}

QWidget* MainWindow::buildResultsCard() {
    auto* card = new QFrame(this);
    card->setObjectName(QStringLiteral("card"));
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(12);

    auto* header = new QHBoxLayout();
    header->setSpacing(10);
    auto* section_title = new QLabel(QStringLiteral("扫描结果"), card);
    section_title->setObjectName(QStringLiteral("sectionTitle"));
    result_count_label_ = new QLabel(QStringLiteral("共 0 个文件"), card);
    result_count_label_->setObjectName(QStringLiteral("resultCount"));

    filter_edit_ = new QLineEdit(card);
    filter_edit_->setObjectName(QStringLiteral("filterEdit"));
    filter_edit_->setPlaceholderText(QStringLiteral("筛选…"));
    filter_edit_->setClearButtonEnabled(true);
    filter_edit_->setFixedWidth(210);
    filter_edit_->setFixedHeight(34);

    // 输入停顿 120ms 再过滤，避免每次按键全量过滤几万行。
    filter_timer_ = new QTimer(this);
    filter_timer_->setSingleShot(true);
    filter_timer_->setInterval(120);
    connect(filter_timer_, &QTimer::timeout, this, [this]() {
        filter_proxy_->setFilterText(filter_edit_->text());
        updateResultCount();
    });

    export_button_ = new QPushButton(QStringLiteral("导出 CSV"), card);
    export_button_->setObjectName(QStringLiteral("smallButton"));
    export_button_->setFixedHeight(34);
    export_button_->setMinimumWidth(96);
    export_button_->setCursor(Qt::PointingHandCursor);
    export_button_->setEnabled(false);

    header->addWidget(section_title);
    header->addWidget(result_count_label_);
    header->addSpacing(2);
    header->addStretch(1);
    header->addWidget(filter_edit_);
    header->addWidget(export_button_);
    layout->addLayout(header);

    result_stack_ = new QStackedWidget(card);
    result_stack_->setObjectName(QStringLiteral("resultStack"));

    empty_page_ = new QWidget(result_stack_);
    empty_page_->setObjectName(QStringLiteral("emptyPage"));
    auto* empty_layout = new QVBoxLayout(empty_page_);
    empty_layout->setContentsMargins(24, 20, 24, 28);
    empty_layout->setSpacing(8);
    empty_layout->addStretch(1);

    auto* art = new QLabel(empty_page_);
    art->setAlignment(Qt::AlignCenter);
    art->setPixmap(makeEmptyIllustration());
    empty_title_ = new QLabel(QStringLiteral("尚未扫描"), empty_page_);
    empty_title_->setObjectName(QStringLiteral("emptyTitle"));
    empty_title_->setAlignment(Qt::AlignCenter);
    empty_hint_ = new QLabel(empty_page_);
    empty_hint_->setObjectName(QStringLiteral("emptyHint"));
    empty_hint_->setAlignment(Qt::AlignCenter);
    empty_hint_->setWordWrap(true);
    empty_hint_->setMaximumWidth(520);

    empty_layout->addWidget(art, 0, Qt::AlignHCenter);
    empty_layout->addWidget(empty_title_);
    empty_layout->addWidget(empty_hint_, 0, Qt::AlignHCenter);
    empty_layout->addStretch(1);

    table_ = new QTableView(result_stack_);
    table_->setObjectName(QStringLiteral("resultTable"));
    auto* table_header = new FileTableHeaderView(table_);
    table_->setHorizontalHeader(table_header);
    table_->setItemDelegate(new FileItemDelegate(table_));
    table_->setModel(filter_proxy_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::SingleSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->setShowGrid(false);
    table_->setSortingEnabled(true);
    table_->setWordWrap(false);
    table_->setMouseTracking(true);
    table_->setFrameShape(QFrame::NoFrame);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    table_->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    table_->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    table_->verticalHeader()->setVisible(false);
    table_->verticalHeader()->setDefaultSectionSize(36);
    table_header->setMinimumSectionSize(80);
    table_header->setStretchLastSection(false);
    // 四列都可拖拽调宽；默认宽度总和超出视口，横向滚动条直接可见。
    table_header->setSectionResizeMode(FileTableModel::NameColumn, QHeaderView::Interactive);
    table_header->setSectionResizeMode(FileTableModel::SizeColumn, QHeaderView::Interactive);
    table_header->setSectionResizeMode(FileTableModel::ModifiedColumn, QHeaderView::Interactive);
    table_header->setSectionResizeMode(FileTableModel::DirectoryColumn, QHeaderView::Interactive);
    table_->setColumnWidth(FileTableModel::NameColumn, 270);
    table_->setColumnWidth(FileTableModel::SizeColumn, 105);
    table_->setColumnWidth(FileTableModel::ModifiedColumn, 155);
    table_->setColumnWidth(FileTableModel::DirectoryColumn, 580);
    table_->sortByColumn(FileTableModel::NameColumn, Qt::AscendingOrder);
    table_header->setSortIndicatorShown(false);

    result_stack_->addWidget(empty_page_);
    result_stack_->addWidget(table_);
    result_stack_->setCurrentWidget(empty_page_);
    layout->addWidget(result_stack_, 1);
    return card;
}

QWidget* MainWindow::buildFooter() {
    auto* footer = new QWidget(this);
    auto* layout = new QHBoxLayout(footer);
    layout->setContentsMargins(4, 2, 4, 0);
    layout->setSpacing(10);

    status_pill_ = new QLabel(QStringLiteral("就绪"), footer);
    status_pill_->setObjectName(QStringLiteral("statusPill"));
    status_pill_->setProperty("state", QStringLiteral("idle"));
    status_pill_->setAlignment(Qt::AlignCenter);
    status_pill_->setMinimumWidth(76);

    footer_detail_ = new QLabel(footer);
    footer_detail_->setObjectName(QStringLiteral("footerDetail"));
    footer_detail_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    footer_detail_->setMaximumWidth(kFooterDetailWidth);

    layout->addWidget(status_pill_);
    layout->addStretch(1);
    layout->addWidget(footer_detail_);
    return footer;
}

void MainWindow::applyTheme() {
    setStyleSheet(R"QSS(
QMainWindow, QWidget#central {
    background: #F3F5F9;
}
QWidget {
    color: #1E293B;
    font-size: 13px;
}
QLabel#title {
    font-size: 25px;
    font-weight: 700;
    color: #0F172A;
}
QFrame#card, QFrame#statCard {
    background: #FFFFFF;
    border: 1px solid #E5EAF2;
    border-radius: 12px;
}
QLabel#inputLabel {
    color: #475569;
    font-weight: 600;
    padding-right: 2px;
}
QLineEdit {
    background: #F8FAFC;
    border: 1px solid #DCE3EE;
    border-radius: 8px;
    padding: 0 12px;
    min-height: 38px;
    selection-background-color: #BFD7FF;
    selection-color: #0F172A;
}
QLineEdit:focus {
    border: 1px solid #2563EB;
    background: #FFFFFF;
}
QLineEdit:disabled {
    color: #94A3B8;
    background: #F1F5F9;
    border-color: #E5EAF2;
}
QLineEdit[invalid="true"] {
    border: 1px solid #DC2626;
    background: #FFF7F7;
}
QLineEdit#filterEdit {
    min-height: 0px;
    padding: 0 10px;
    font-size: 12px;
}
QPushButton {
    min-height: 38px;
    padding: 0 16px;
    border-radius: 8px;
    font-weight: 600;
    font-size: 13px;
}
QPushButton#actionButton {
    background: #2563EB;
    color: #FFFFFF;
    border: none;
}
QPushButton#actionButton:hover {
    background: #1D4ED8;
}
QPushButton#actionButton:pressed {
    background: #1E40AF;
}
QPushButton#actionButton[mode="stop"] {
    background: #FFF5F5;
    border: 1px solid #F5C2C7;
    color: #DC2626;
}
QPushButton#actionButton[mode="stop"]:hover {
    background: #FEE2E2;
    border-color: #FCA5A5;
}
QPushButton#actionButton[mode="stop"]:pressed {
    background: #FECACA;
}
QPushButton#actionButton[mode="stopping"] {
    background: #FFF7E6;
    border: 1px solid #FDE3B0;
    color: #B45309;
}
QPushButton#secondaryButton {
    background: #FFFFFF;
    border: 1px solid #D7DFEA;
    color: #1E293B;
}
QPushButton#secondaryButton:hover {
    background: #F8FAFC;
    border-color: #B9C6D8;
}
QPushButton#secondaryButton:pressed {
    background: #F1F5F9;
}
QPushButton#secondaryButton:disabled {
    color: #94A3B8;
    background: #F8FAFC;
    border-color: #E5EAF2;
}
QPushButton#linkButton {
    min-height: 0px;
    padding: 0 4px;
    background: transparent;
    border: none;
    color: #2563EB;
    font-size: 12px;
    font-weight: 600;
}
QPushButton#linkButton:hover {
    color: #1D4ED8;
}
QPushButton#smallButton {
    min-height: 0px;
    padding: 0 14px;
    background: #FFFFFF;
    border: 1px solid #D7DFEA;
    color: #334155;
    font-size: 12px;
}
QPushButton#smallButton:hover {
    background: #F8FAFC;
    border-color: #B9C6D8;
}
QPushButton#smallButton:disabled {
    color: #94A3B8;
    background: #F8FAFC;
    border-color: #E5EAF2;
}
QLabel#statTitle {
    font-size: 12px;
    color: #64748B;
    font-weight: 600;
}
QLabel#statValue {
    font-size: 27px;
    font-weight: 700;
    color: #0F172A;
}
QLabel#currentCaption {
    font-size: 12px;
    color: #64748B;
    font-weight: 600;
}
QLabel#currentPath {
    font-size: 13px;
    color: #1E293B;
    font-weight: 500;
}
QLabel#sizeBadge {
    background: #EEF4FF;
    color: #1D4ED8;
    border-radius: 10px;
    padding: 3px 10px;
    font-size: 12px;
    font-weight: 600;
}
QProgressBar#scanBar {
    border: none;
    border-radius: 2px;
    background: #E8EDF5;
    max-height: 4px;
    min-height: 4px;
}
QProgressBar#scanBar::chunk {
    border-radius: 2px;
    background: #2563EB;
}
QProgressBar#scanBar[state="cancelled"]::chunk {
    background: #F59E0B;
}
QProgressBar#scanBar[state="failed"]::chunk {
    background: #EF4444;
}
QPlainTextEdit#processConsole {
    background: #0F172A;
    color: #DCE6F5;
    border: 1px solid #1E293B;
    border-radius: 8px;
    padding: 8px 10px;
    selection-background-color: #334155;
    selection-color: #F8FAFC;
}
QWidget#consolePager {
    background: transparent;
}
QPushButton#pagerButton {
    min-height: 24px;
    padding: 0 8px;
    background: #FFFFFF;
    border: 1px solid #D7DFEA;
    color: #334155;
    font-size: 12px;
    font-weight: 500;
}
QPushButton#pagerButton:hover {
    background: #F8FAFC;
    border-color: #B9C6D8;
}
QPushButton#pagerButton:disabled {
    color: #94A3B8;
    background: #F8FAFC;
    border-color: #E5EAF2;
}
QLabel#pagerLabel {
    font-size: 12px;
    color: #64748B;
}
QStackedWidget#resultStack, QWidget#emptyPage {
    background: transparent;
}
QLabel#sectionTitle {
    font-size: 15px;
    font-weight: 700;
    color: #0F172A;
}
QLabel#resultCount {
    font-size: 12px;
    color: #64748B;
    padding-top: 2px;
}
QLabel#emptyTitle {
    font-size: 15px;
    font-weight: 600;
    color: #334155;
    padding-top: 4px;
}
QLabel#emptyHint {
    font-size: 12px;
    color: #94A3B8;
    line-height: 1.5;
}
QTableView#resultTable {
    background: #FFFFFF;
    alternate-background-color: #F8FAFC;
    border: none;
    gridline-color: transparent;
    selection-background-color: #EAF2FF;
    selection-color: #0F172A;
    outline: 0;
    font-size: 12px;
}
QTableView#resultTable::item {
    padding: 0 10px;
    border-bottom: 1px solid #EEF2F7;
}
QTableView#resultTable::item:selected {
    background: #EAF2FF;
    color: #0F172A;
}
QHeaderView {
    background: #F8FAFC;
    border: none;
}
QTableCornerButton::section {
    background: #F8FAFC;
    border: none;
}
QScrollBar:vertical {
    background: transparent;
    width: 10px;
    margin: 2px;
}
QScrollBar::handle:vertical {
    background: #CBD5E1;
    border-radius: 5px;
    min-height: 28px;
}
QScrollBar::handle:vertical:hover {
    background: #94A3B8;
}
QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {
    height: 0px;
}
QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {
    background: transparent;
}
QScrollBar:horizontal {
    background: transparent;
    height: 10px;
    margin: 2px;
}
QScrollBar::handle:horizontal {
    background: #CBD5E1;
    border-radius: 5px;
    min-width: 28px;
}
QScrollBar::handle:horizontal:hover {
    background: #94A3B8;
}
QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal {
    width: 0px;
}
QScrollBar::add-page:horizontal, QScrollBar::sub-page:horizontal {
    background: transparent;
}
QLabel#statusPill {
    border-radius: 11px;
    padding: 4px 12px;
    font-size: 12px;
    font-weight: 600;
    background: #EEF2F7;
    color: #475569;
}
QLabel#statusPill[state="scanning"] {
    background: #EAF2FF;
    color: #1D4ED8;
}
QLabel#statusPill[state="stopping"] {
    background: #FFF7E6;
    color: #B45309;
}
QLabel#statusPill[state="completed"] {
    background: #ECFDF3;
    color: #15803D;
}
QLabel#statusPill[state="cancelled"] {
    background: #FFF7E6;
    color: #B45309;
}
QLabel#statusPill[state="failed"] {
    background: #FEF2F2;
    color: #B91C1C;
}
QLabel#footerDetail {
    font-size: 12px;
    color: #94A3B8;
}
)QSS");
}

void MainWindow::repolish(QWidget* widget) {
    if (widget == nullptr) {
        return;
    }
    widget->style()->unpolish(widget);
    widget->style()->polish(widget);
    widget->update();
}

void MainWindow::setStatusPill(const QString& state, const QString& text) {
    if (status_pill_->property("state").toString() == state && status_pill_->text() == text) {
        return;
    }
    if (status_pill_->text() != text) {
        status_pill_->setText(text);
    }
    if (status_pill_->property("state").toString() != state) {
        status_pill_->setProperty("state", state);
        repolish(status_pill_);
    }
}

void MainWindow::setProgressStyle(const QString& state) {
    if (scan_bar_->property("state").toString() == state) {
        return;
    }
    scan_bar_->setProperty("state", state);
    repolish(scan_bar_);
}

void MainWindow::setEmptyState(const QString& title, const QString& hint) {
    setTextIfChanged(empty_title_, title);
    setTextIfChanged(empty_hint_, hint);
}

void MainWindow::setFooterDetail(const QString& text) {
    const QFontMetrics metrics(footer_detail_->font());
    const QString elided = metrics.elidedText(text, Qt::ElideMiddle, kFooterDetailWidth);
    setTextIfChanged(footer_detail_, elided);
}

QString MainWindow::defaultFooterDetail() const {
    return QStringLiteral("FolderScanner v1.0");
}

void MainWindow::setPathInvalid(bool invalid) {
    if (path_edit_->property("invalid").toBool() == invalid) {
        return;
    }
    path_edit_->setProperty("invalid", invalid);
    repolish(path_edit_);
}

void MainWindow::setCurrentFile(const QString& path, quint64 size) {
    current_file_path_ = path;
    if (path.isEmpty()) {
        setTextIfChanged(current_path_label_, QStringLiteral("—"));
        setTextIfChanged(current_size_badge_, QStringLiteral("—"));
        return;
    }
    setTextIfChanged(current_size_badge_, UiFormat::bytes(size));
    updateCurrentPathLabel();
}

void MainWindow::updateCurrentPathLabel() {
    if (current_file_path_.isEmpty() || current_path_label_ == nullptr) {
        return;
    }
    const int width = current_path_label_->width() > 80 ? current_path_label_->width() - 4 : 640;
    const QFontMetrics metrics(current_path_label_->font());
    setTextIfChanged(current_path_label_,
                     metrics.elidedText(current_file_path_, Qt::ElideMiddle, width));
}

void MainWindow::prepareScanUi() {
    // 只更新状态控件，保留旧结果表，避免整窗重绘闪烁。
    current_file_path_.clear();

    setTextIfChanged(current_caption_, QStringLiteral("当前文件"));
    setTextIfChanged(current_path_label_, QStringLiteral("等待文件…"));
    setTextIfChanged(current_size_badge_, QStringLiteral("—"));

    scan_bar_->setRange(0, 0);
    setProgressStyle(QStringLiteral("scanning"));
    setStatusPill(QStringLiteral("scanning"), QStringLiteral("正在扫描"));
    setFooterDetail(defaultFooterDetail());

    if (file_model_->totalCount() == 0) {
        setTextIfChanged(result_count_label_, QStringLiteral("共 0 个文件"));
        setEmptyState(QStringLiteral("正在扫描"), QStringLiteral("扫描结束后显示结果"));
        if (result_stack_->currentWidget() != empty_page_) {
            result_stack_->setCurrentWidget(empty_page_);
        }
    }
    filter_edit_->setEnabled(false);
    export_button_->setEnabled(false);
}

void MainWindow::updateActionButton() {
    QString mode = QStringLiteral("start");
    QString text = QStringLiteral("开始扫描");
    bool enabled = true;
    if (scan_active_) {
        if (cancel_requested_) {
            mode = QStringLiteral("stopping");
            text = QStringLiteral("正在停止");
            enabled = false;
        } else {
            mode = QStringLiteral("stop");
            text = QStringLiteral("停止扫描");
        }
    }

    if (action_button_->text() != text) {
        action_button_->setText(text);
    }
    action_button_->setEnabled(enabled);
    if (action_button_->property("mode").toString() != mode) {
        action_button_->setProperty("mode", mode);
        repolish(action_button_);
    }
}

void MainWindow::handleActionButton() {
    if (scan_active_) {
        if (!cancel_requested_) {
            stopScan();
        }
    } else {
        startScan();
    }
}

void MainWindow::setScanningUi(bool scanning) {
    path_edit_->setEnabled(!scanning);
    browse_button_->setEnabled(!scanning);
    updateActionButton();

    const bool has_results = file_model_ != nullptr && file_model_->totalCount() > 0;
    filter_edit_->setEnabled(!scanning && has_results);
    export_button_->setEnabled(!scanning && has_results);
}

void MainWindow::handleStartupFailure(const QString& message) {
    capture_log_.store(false, std::memory_order_relaxed);
    scan_active_ = false;
    cancel_requested_ = false;
    scanner_.reset();
    setScanningUi(false);
    setPathInvalid(true);

    files_value_->setText(QStringLiteral("0"));
    size_value_->setText(QStringLiteral("0 B"));
    dirs_value_->setText(QStringLiteral("0"));
    time_value_->setText(QStringLiteral("0.00 s"));

    current_caption_->setText(QStringLiteral("当前文件"));
    current_file_path_.clear();
    current_path_label_->setText(QStringLiteral("—"));
    current_size_badge_->setText(QStringLiteral("—"));
    scan_bar_->setRange(0, 100);
    scan_bar_->setValue(0);
    setProgressStyle(QStringLiteral("failed"));

    setStatusPill(QStringLiteral("failed"), QStringLiteral("扫描失败"));
    const QString detail = message.isEmpty()
                               ? QStringLiteral("请检查路径和访问权限")
                               : message;
    setFooterDetail(detail);

    file_model_->clear();
        filter_timer_->stop();
        filter_edit_->blockSignals(true);
        filter_edit_->clear();
        filter_edit_->blockSignals(false);
        filter_proxy_->setFilterText(QString());
        filter_edit_->setEnabled(false);
        export_button_->setEnabled(false);
        result_count_label_->setText(QStringLiteral("共 0 个文件"));
        setEmptyState(QStringLiteral("扫描失败"), detail);
    result_stack_->setCurrentWidget(empty_page_);
}

void MainWindow::browseDirectory() {
    if (scan_active_) {
        return;
    }
    QString initial = path_edit_->text().trimmed();
    if (initial.isEmpty() || !QDir(initial).exists()) {
        initial = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        if (initial.isEmpty()) {
            initial = QDir::homePath();
        }
    }
    const QString selected = QFileDialog::getExistingDirectory(
        this, QStringLiteral("选择文件夹"), initial);
    if (selected.isEmpty()) {
        return;
    }
    path_edit_->setText(QDir::toNativeSeparators(selected));
    path_edit_->setCursorPosition(0);
    setPathInvalid(false);
    path_edit_->setFocus();
    setFooterDetail(defaultFooterDetail());
}

void MainWindow::startScan() {
    if (scan_active_) {
        return;
    }
    const QString path = path_edit_->text().trimmed();
    if (path.isEmpty()) {
        setPathInvalid(true);
        path_edit_->setFocus();
        setFooterDetail(QStringLiteral("请先选择文件夹"));
        return;
    }
    setPathInvalid(false);

    if (scanner_) {
        scanner_->cancel();
        scanner_->wait(FS_WAIT_INFINITE);
        scanner_.reset();
    }
    capture_log_.store(false, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        pending_log_.clear();
        dropped_log_count_ = 0;
    }
    pending_notice_lines_.clear();
    filter_timer_->stop();
    has_final_results_ = false;
    clearConsoleState();
    prepareScanUi();
    capture_log_.store(console_expanded_, std::memory_order_relaxed);
    console_mode_ = console_expanded_ ? ConsoleMode::Live : ConsoleMode::None;

    const quint64 generation = ++scan_generation_;

    scanner_ = std::make_unique<folder_scanner::Scanner>(
        path.toStdWString(), folder_scanner::Options{0, 33, false});
    folder_scanner::Scanner* raw_scanner = scanner_.get();
    raw_scanner->setFileHandler([this](const folder_scanner::FileEvent& event) {
        if (!capture_log_.load(std::memory_order_relaxed)) {
            return;
        }
        std::lock_guard<std::mutex> lock(log_mutex_);
        if (pending_log_.size() >= kMaxPendingLogEntries) {
            pending_log_.pop_front();
            ++dropped_log_count_;
        }
        pending_log_.push_back(PendingLogEntry{std::wstring(event.path), event.size});
    });
    raw_scanner->setProgressHandler([this, generation](const folder_scanner::Progress& progress) {
        emit progressReceived(generation,
                              progress.filesScanned,
                              progress.directoriesScanned,
                              progress.totalBytes,
                              progress.skippedReparsePoints,
                              progress.currentFileSize,
                              progress.elapsedMs,
                              progress.errorCount,
                              QString::fromStdWString(progress.currentFile));
    });
    raw_scanner->setFinishedHandler([this, generation, raw_scanner](const folder_scanner::Summary& summary) {
        const QString error = QString::fromStdWString(raw_scanner->fatalError());
        emit finishedReceived(generation,
                              static_cast<int>(summary.status),
                              summary.filesScanned,
                              summary.directoriesScanned,
                              summary.totalBytes,
                              summary.skippedReparsePoints,
                              summary.elapsedMs,
                              summary.errorCount,
                              error);
    });

    std::wstring error;
    const int result = raw_scanner->start(&error);
    if (result != FS_OK) {
        const QString message = QString::fromStdWString(
            !error.empty() ? error : raw_scanner->fatalError());
        handleStartupFailure(message);
        return;
    }

    scan_active_ = true;
    cancel_requested_ = false;
    setScanningUi(true);
}

void MainWindow::stopScan() {
    if (!scan_active_ || cancel_requested_ || !scanner_) {
        return;
    }
    cancel_requested_ = true;
    updateActionButton();
    setStatusPill(QStringLiteral("stopping"), QStringLiteral("正在停止"));
    scanner_->cancel();
}

void MainWindow::toggleProcessLog() {
    console_expanded_ = !console_expanded_;
    process_console_->setVisible(console_expanded_);
    toggle_log_button_->setText(console_expanded_ ? QStringLiteral("收起过程 ▴")
                                                 : QStringLiteral("展开过程 ▾"));
    if (console_expanded_) {
        if (has_final_results_) {
            // 已扫描结束：按结果表按需分页渲染。
            rebuildConsoleFromResults();
        } else {
            // 扫描中：开始采集实时文件记录。
            capture_log_.store(scan_active_ && !cancel_requested_, std::memory_order_relaxed);
            console_mode_ = ConsoleMode::Live;
            console_page_ = std::max(0, consolePageCount() - 1);
            renderConsolePage(true);
            drainProcessLog(kLogFlushLines);
        }
    } else {
        capture_log_.store(false, std::memory_order_relaxed);
        if (console_pager_ != nullptr) {
            console_pager_->setVisible(false);
        }
    }
}

void MainWindow::flushProcessLog() {
    if (has_final_results_ || !console_expanded_) {
        return;
    }
    drainProcessLog(kLogFlushLines);
}

void MainWindow::clearConsoleState() {
    console_mode_ = ConsoleMode::None;
    live_console_records_.clear();
    live_dropped_prefix_ = 0;
    console_page_ = 0;
    console_line_number_ = 0;
    if (process_console_ != nullptr) {
        process_console_->clear();
    }
    if (console_pager_ != nullptr) {
        console_pager_->setVisible(false);
    }
}

int MainWindow::consoleTotalLines() const {
    if (console_mode_ == ConsoleMode::Final) {
        if (file_model_ == nullptr) {
            return 0;
        }
        const int total = file_model_->totalCount();
        const int shown = std::min(total, kMaxConsoleFileLines);
        int lines = shown + (total > shown ? 1 : 0);
        if (!pending_notice_lines_.empty()) {
            lines += 1 + static_cast<int>(pending_notice_lines_.size());
        }
        return lines;
    }
    if (console_mode_ == ConsoleMode::Live) {
        return static_cast<int>(live_console_records_.size() +
                                (live_dropped_prefix_ > 0 ? 1 : 0));
    }
    return 0;
}

int MainWindow::consolePageCount() const {
    const int total = consoleTotalLines();
    return total <= 0 ? 1 : (total + kConsolePageLines - 1) / kConsolePageLines;
}

void MainWindow::updateConsolePager(int page_count, int total_lines) {
    if (console_page_label_ == nullptr || console_pager_ == nullptr) {
        return;
    }
    const int pages = std::max(1, page_count);
    console_page_label_->setText(QStringLiteral("第 %1 / %2 页 · 共 %3 条")
                                     .arg(console_page_ + 1)
                                     .arg(pages)
                                     .arg(UiFormat::count(static_cast<quint64>(total_lines))));
    if (prev_page_button_ != nullptr) {
        prev_page_button_->setEnabled(console_page_ > 0);
    }
    if (next_page_button_ != nullptr) {
        next_page_button_->setEnabled(console_page_ + 1 < pages);
    }
    console_pager_->setVisible(console_expanded_ && total_lines > 0);
}

void MainWindow::renderConsolePage(bool scroll_to_bottom) {
    if (process_console_ == nullptr) {
        return;
    }
    const int total = consoleTotalLines();
    const int pages = consolePageCount();
    console_page_ = std::clamp(console_page_, 0, pages - 1);
    const int start = console_page_ * kConsolePageLines;
    const int end = std::min(total, start + kConsolePageLines);
    QStringList lines;
    lines.reserve(kConsolePageLines);

    if (console_mode_ == ConsoleMode::Final && file_model_ != nullptr) {
        const int file_total = file_model_->totalCount();
        const int shown = std::min(file_total, kMaxConsoleFileLines);
        const int overflow_lines = file_total > shown ? 1 : 0;
        const int blank_lines = pending_notice_lines_.empty() ? 0 : 1;
        const int notice_start = shown + overflow_lines + blank_lines;
        for (int index = start; index < end; ++index) {
            if (index < shown) {
                lines << QStringLiteral("%1  %2  %3")
                             .arg(index + 1, 6)
                             .arg(UiFormat::bytes(file_model_->sizeAt(index)).rightJustified(10))
                             .arg(file_model_->pathAt(index));
            } else if (overflow_lines != 0 && index == shown) {
                lines << QStringLiteral("… 其余 %1 条见扫描结果表")
                             .arg(UiFormat::count(file_total - shown));
            } else if (blank_lines != 0 && index == shown + overflow_lines) {
                lines << QString();
            } else {
                const int notice_index = index - notice_start;
                if (notice_index >= 0 &&
                    notice_index < static_cast<int>(pending_notice_lines_.size())) {
                    lines << pending_notice_lines_[static_cast<size_t>(notice_index)];
                }
            }
        }
    } else if (console_mode_ == ConsoleMode::Live) {
        const bool has_prefix = live_dropped_prefix_ > 0;
        for (int index = start; index < end; ++index) {
            if (has_prefix && index == 0) {
                lines << QStringLiteral("… 已省略前 %1 条 …")
                             .arg(UiFormat::count(static_cast<quint64>(live_dropped_prefix_)));
                continue;
            }
            const size_t record_index = static_cast<size_t>(index - (has_prefix ? 1 : 0));
            if (record_index >= live_console_records_.size()) {
                break;
            }
            const LiveConsoleRecord& record = live_console_records_[record_index];
            if (record.is_file) {
                lines << QStringLiteral("%1  %2  %3")
                             .arg(record.line_number, 6)
                             .arg(UiFormat::bytes(record.size).rightJustified(10))
                             .arg(record.text);
            } else {
                lines << record.text;
            }
        }
    }

    process_console_->setPlainText(lines.join(QLatin1Char('\n')));
    QScrollBar* scroll_bar = process_console_->verticalScrollBar();
    if (scroll_bar != nullptr) {
        scroll_bar->setValue(scroll_to_bottom ? scroll_bar->maximum() : 0);
    }
    if (scroll_to_bottom) {
        // 首次展开时布局还没完成，等一帧后再把滚动条拉到底。
        QTimer::singleShot(0, process_console_, [this]() {
            if (process_console_ == nullptr) {
                return;
            }
            QScrollBar* bar = process_console_->verticalScrollBar();
            if (bar != nullptr) {
                bar->setValue(bar->maximum());
            }
        });
    }
    updateConsolePager(pages, total);
}

void MainWindow::rebuildConsoleFromResults() {
    // 末尾页包含跳过项与权限汇总；只在切换页码时格式化当前页。
    if (process_console_ == nullptr || file_model_ == nullptr) {
        return;
    }
    console_mode_ = ConsoleMode::Final;
    live_console_records_.clear();
    live_dropped_prefix_ = 0;
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        pending_log_.clear();
        dropped_log_count_ = 0;
    }
    console_page_ = std::max(0, consolePageCount() - 1);
    renderConsolePage(true);
}

void MainWindow::drainProcessLog(int max_lines) {
    if (process_console_ == nullptr || max_lines <= 0 ||
        console_mode_ != ConsoleMode::Live) {
        return;
    }

    std::deque<PendingLogEntry> batch;
    size_t omitted = 0;
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        omitted = dropped_log_count_;
        dropped_log_count_ = 0;
        const size_t take = std::min(static_cast<size_t>(max_lines), pending_log_.size());
        for (size_t i = 0; i < take; ++i) {
            batch.push_back(std::move(pending_log_.front()));
            pending_log_.pop_front();
        }
    }
    if (batch.empty() && omitted == 0) {
        return;
    }

    const int pages_before = consolePageCount();
    const bool follow_tail = console_page_ >= pages_before - 1;
    if (omitted > 0) {
        live_console_records_.push_back(LiveConsoleRecord{
            false, 0, 0, QStringLiteral("… 省略 %1 条 …").arg(UiFormat::count(omitted))});
    }
    for (const PendingLogEntry& entry : batch) {
        ++console_line_number_;
        live_console_records_.push_back(LiveConsoleRecord{
            true, console_line_number_, entry.size, QString::fromStdWString(entry.path)});
    }

    bool trimmed = false;
    while (live_console_records_.size() > static_cast<size_t>(kMaxConsoleFileLines)) {
        live_console_records_.pop_front();
        ++live_dropped_prefix_;
        trimmed = true;
    }

    const int pages_after = consolePageCount();
    if (follow_tail) {
        console_page_ = std::max(0, pages_after - 1);
        renderConsolePage(true);
    } else if (trimmed) {
        renderConsolePage(false);
    } else {
        updateConsolePager(pages_after, consoleTotalLines());
    }
}

void MainWindow::handleProgress(quint64 generation,
                                quint64 files,
                                quint64 directories,
                                quint64 bytes,
                                quint64 skipped,
                                quint64 current_size,
                                quint64 elapsed_ms,
                                quint32 errors,
                                const QString& current_file) {
    if (generation != scan_generation_ || !scan_active_) {
        return;
    }
    // 每次扫描使用新代次，丢弃旧任务晚到的进度信号。
    Q_UNUSED(skipped);
    Q_UNUSED(errors);

    setTextIfChanged(files_value_, UiFormat::count(files));
    setTextIfChanged(size_value_, UiFormat::bytes(bytes));
    setTextIfChanged(dirs_value_, UiFormat::count(directories));
    setTextIfChanged(time_value_, UiFormat::duration(elapsed_ms));

    if (!current_file.isEmpty() && current_file != current_file_path_) {
        setCurrentFile(current_file, current_size);
    } else if (!current_file.isEmpty() && current_size_badge_->text() != UiFormat::bytes(current_size)) {
        setTextIfChanged(current_size_badge_, UiFormat::bytes(current_size));
    }
}

void MainWindow::handleFinished(quint64 generation,
                                int status_value,
                                quint64 files,
                                quint64 directories,
                                quint64 bytes,
                                quint64 skipped,
                                quint64 elapsed_ms,
                                quint32 errors,
                                const QString& fatal_error) {
    if (generation != scan_generation_) {
        return;
    }
    // 结束后不再采集实时日志，控制台改为按结果重建。
    capture_log_.store(false, std::memory_order_relaxed);
    const folder_scanner::Status status = static_cast<folder_scanner::Status>(status_value);

    scan_active_ = false;
    cancel_requested_ = false;
    setScanningUi(false);

    files_value_->setText(UiFormat::count(files));
    size_value_->setText(UiFormat::bytes(bytes));
    dirs_value_->setText(UiFormat::count(directories));
    time_value_->setText(UiFormat::duration(elapsed_ms));

    if (status == folder_scanner::Status::Failed) {
        scan_bar_->setRange(0, 100);
        scan_bar_->setValue(0);
        setProgressStyle(QStringLiteral("failed"));
        setStatusPill(QStringLiteral("failed"), QStringLiteral("扫描失败"));
        const QString message = fatal_error.isEmpty()
                                    ? QStringLiteral("扫描失败，请重试")
                                    : fatal_error;
        setFooterDetail(message);

        current_caption_->setText(QStringLiteral("当前文件"));
        current_file_path_.clear();
        current_path_label_->setText(QStringLiteral("—"));
        current_size_badge_->setText(QStringLiteral("—"));

        file_model_->clear();
        filter_timer_->stop();
        filter_edit_->blockSignals(true);
        filter_edit_->clear();
        filter_edit_->blockSignals(false);
        filter_proxy_->setFilterText(QString());
        filter_edit_->setEnabled(false);
        export_button_->setEnabled(false);
        result_count_label_->setText(QStringLiteral("共 0 个文件"));
        setEmptyState(QStringLiteral("扫描失败"), message);
        result_stack_->setCurrentWidget(empty_page_);
        scanner_.reset();
        has_final_results_ = true;
        pending_notice_lines_.clear();
        if (console_expanded_) {
            rebuildConsoleFromResults();
        }
        return;
    }

    scan_bar_->setRange(0, 100);
    scan_bar_->setValue(100);
    const bool completed = status == folder_scanner::Status::Completed;
    setProgressStyle(completed ? QStringLiteral("completed") : QStringLiteral("cancelled"));
    setStatusPill(completed ? QStringLiteral("completed") : QStringLiteral("cancelled"),
                  completed ? QStringLiteral("扫描完成") : QStringLiteral("已取消"));

    setFooterDetail(defaultFooterDetail());

    // 跳过项只在展开过程显示：明细在前，最后汇总数量与权限原因。
    pending_notice_lines_.clear();
    if (scanner_) {
        if (errors > 0) {
            const std::vector<std::wstring> warnings = scanner_->warnings();
            for (const std::wstring& warning : warnings) {
                pending_notice_lines_.push_back(
                    QStringLiteral("跳过  %1").arg(QString::fromStdWString(warning)));
            }
            if (errors > warnings.size()) {
                pending_notice_lines_.push_back(
                    QStringLiteral("… 另有 %1 项未列出").arg(UiFormat::count(errors - warnings.size())));
            }
            const bool elevated = elevation::isProcessElevated();
            pending_notice_lines_.push_back(
                QStringLiteral("共跳过 %1 项（拒绝访问；%2）")
                    .arg(UiFormat::count(errors),
                         elevated ? QStringLiteral("部分目录受系统保护，仅 SYSTEM/TrustedInstaller 可读")
                                  : QStringLiteral("当前为普通权限，部分目录需管理员权限")));
        }
        if (skipped > 0) {
            pending_notice_lines_.push_back(
                QStringLiteral("忽略  %1 个目录联接/符号链接").arg(UiFormat::count(skipped)));
        }
    }

    current_caption_->setText(QStringLiteral("最后文件"));
    if (current_file_path_.isEmpty()) {
        current_path_label_->setText(QStringLiteral("—"));
        current_size_badge_->setText(QStringLiteral("—"));
    } else {
        updateCurrentPathLabel();
    }

    filter_timer_->stop();
    if (scanner_) {
        file_model_->setEntriesFromScanner(*scanner_);
        scanner_.reset();
    } else {
        file_model_->clear();
    }
    filter_proxy_->setFilterText(filter_edit_->text());
    const bool has_results = file_model_->totalCount() > 0;
    filter_edit_->setEnabled(has_results);
    export_button_->setEnabled(has_results);

    if (has_results) {
        result_stack_->setCurrentWidget(table_);
        table_->scrollToTop();
    } else {
        if (completed) {
            setEmptyState(QStringLiteral("没有找到文件"), QStringLiteral("文件夹为空或无法访问"));
        } else {
            setEmptyState(QStringLiteral("已取消"), QStringLiteral("未获取到文件"));
        }
        result_stack_->setCurrentWidget(empty_page_);
    }
    updateResultCount();

    has_final_results_ = true;
    {
        std::lock_guard<std::mutex> lock(log_mutex_);
        pending_log_.clear();
        dropped_log_count_ = 0;
    }
    if (console_expanded_) {
        rebuildConsoleFromResults();
    }
}

void MainWindow::updateResultCount() {
    if (file_model_ == nullptr || filter_proxy_ == nullptr ||
        result_count_label_ == nullptr) {
        return;
    }
    const int total = file_model_->totalCount();
    if (filter_proxy_->isBusy()) {
        result_count_label_->setText(total > 0
                                         ? QStringLiteral("正在整理 %1 个文件…").arg(UiFormat::count(total))
                                         : QStringLiteral("正在整理结果…"));
        return;
    }
    const int shown = filter_proxy_->rowCount();
    if (total == 0) {
        result_count_label_->setText(QStringLiteral("共 0 个文件"));
    } else if (shown == total) {
        result_count_label_->setText(QStringLiteral("共 %1 个文件").arg(UiFormat::count(total)));
    } else {
        result_count_label_->setText(QStringLiteral("显示 %1 / 共 %2 个文件")
                                         .arg(UiFormat::count(shown), UiFormat::count(total)));
    }
}

void MainWindow::openSelectedLocation() {
    if (table_ == nullptr) {
        return;
    }
    const QModelIndex index = table_->currentIndex();
    if (!index.isValid()) {
        return;
    }
    const QModelIndex source = filter_proxy_->mapToSource(index);
    const QString path = file_model_->pathAt(source.row());
    if (path.isEmpty()) {
        return;
    }
    const QString argument = QStringLiteral("/select,%1").arg(QDir::toNativeSeparators(path));
    if (!QProcess::startDetached(QStringLiteral("explorer.exe"), QStringList{argument})) {
        setFooterDetail(QStringLiteral("无法打开资源管理器"));
    }
}

void MainWindow::exportCsv() {
    if (file_model_ == nullptr || file_model_->totalCount() == 0) {
        return;
    }
    QString initial = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    if (initial.isEmpty()) {
        initial = QDir::homePath();
    }
    initial += QStringLiteral("/扫描结果_") +
               QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd_HHmmss")) +
               QStringLiteral(".csv");

    const QString file_path = QFileDialog::getSaveFileName(
        this, QStringLiteral("导出结果"), initial, QStringLiteral("CSV 文件 (*.csv)"));
    if (file_path.isEmpty()) {
        return;
    }

    QSaveFile file(file_path);
    if (!file.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, QStringLiteral("导出失败"),
                             QStringLiteral("无法写入：%1").arg(file.errorString()));
        return;
    }

    // 以 256KB 缓冲批量写入，减少逐行小写入。
    QByteArray chunk;
    chunk.reserve(256 * 1024);
    auto flush_chunk = [&file, &chunk]() -> bool {
        if (chunk.isEmpty()) {
            return true;
        }
        const bool ok = file.write(chunk) == chunk.size();
        if (ok) {
            chunk.clear();
        }
        return ok;
    };
    auto append_line = [&chunk, &flush_chunk](const QString& line) -> bool {
        chunk.append(line.toUtf8());
        chunk.append("\r\n", 2);
        return chunk.size() < 256 * 1024 || flush_chunk();
    };

    chunk.append("\xEF\xBB\xBF", 3);
    if (!append_line(QStringLiteral("文件名,完整路径,大小(字节),大小,修改时间,属性"))) {
        QMessageBox::warning(this, QStringLiteral("导出失败"),
                             QStringLiteral("写入失败：%1").arg(file.errorString()));
        return;
    }

    const int count = file_model_->totalCount();
    for (int row = 0; row < count; ++row) {
        const QString path = file_model_->pathAt(row);
        if (path.isEmpty()) {
            continue;
        }
        const uint64_t size = file_model_->sizeAt(row);
        const int separator = path.lastIndexOf(QLatin1Char('\\'));
        const QString name = separator >= 0 ? path.mid(separator + 1) : path;
        const QStringList fields = {
            UiFormat::csvField(name),
            UiFormat::csvField(path),
            QString::number(size),
            UiFormat::csvField(UiFormat::bytes(size)),
            UiFormat::csvField(UiFormat::dateTime(file_model_->lastWriteTimeAt(row))),
            QStringLiteral("0x%1").arg(file_model_->attributesAt(row), 0, 16),
        };
        if (!append_line(fields.join(QLatin1Char(',')))) {
            QMessageBox::warning(this, QStringLiteral("导出失败"),
                                 QStringLiteral("写入失败：%1").arg(file.errorString()));
            return;
        }
    }

    if (!flush_chunk() || !file.commit()) {
        QMessageBox::warning(this, QStringLiteral("导出失败"),
                             QStringLiteral("保存失败：%1").arg(file.errorString()));
        return;
    }
    setFooterDetail(QStringLiteral("已导出 %1 条 · %2")
                        .arg(UiFormat::count(count), QFileInfo(file_path).fileName()));
}
