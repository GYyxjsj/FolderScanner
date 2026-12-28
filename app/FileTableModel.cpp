#include "FileTableModel.h"

#include "UiFormat.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QMetaObject>
#include <QPainter>
#include <QPen>
#include <QPointer>
#include <QRunnable>
#include <QThread>
#include <QThreadPool>

#include <functional>
#include <utility>

namespace {

int compareText(QStringView left, QStringView right) {
    const int insensitive = left.compare(right, Qt::CaseInsensitive);
    if (insensitive != 0) {
        return insensitive;
    }
    return left.compare(right, Qt::CaseSensitive);
}

QStringView fileNameView(const FileTableModel::QueryRow& row) {
    const QStringView path(row.fullPath);
    return row.separator >= 0 ? path.mid(row.separator + 1) : path;
}

QStringView directoryView(const FileTableModel::QueryRow& row) {
    if (row.separator < 0) {
        return {};
    }
    return QStringView(row.fullPath).left(row.separator);
}

class FunctionRunnable final : public QRunnable {
public:
    explicit FunctionRunnable(std::function<void()> function)
        : function_(std::move(function)) {}

    void run() override {
        function_();
    }

private:
    std::function<void()> function_;
};

}  // namespace

FileTableModel::FileTableModel(QObject* parent) : QAbstractTableModel(parent) {}

int FileTableModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

int FileTableModel::columnCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : ColumnCount;
}

QString FileTableModel::directoryText(const Row& row) const {
    if (row.separator < 0) {
        return QStringLiteral("—");
    }
    QString directory = directoryView(row).toString();
    if (directory.size() == 2 && directory.at(1) == QLatin1Char(':')) {
        directory += QLatin1Char('\\');
    }
    return directory;
}

QVariant FileTableModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() < 0 ||
        index.row() >= static_cast<int>(rows_.size())) {
        return {};
    }

    const Row& row = rows_[static_cast<size_t>(index.row())];
    switch (role) {
    case Qt::DisplayRole:
        switch (index.column()) {
        case NameColumn: return fileNameView(row).toString();
        case SizeColumn: return UiFormat::bytes(row.size);
        case ModifiedColumn: return UiFormat::dateTime(row.lastWriteTime);
        case DirectoryColumn: return directoryText(row);
        default: return {};
        }
    case SortRole:
        switch (index.column()) {
        case NameColumn: return fileNameView(row).toString();
        case SizeColumn: return QVariant::fromValue<qulonglong>(row.size);
        case ModifiedColumn: return QVariant::fromValue<qlonglong>(row.modifiedMs);
        case DirectoryColumn: return directoryText(row);
        default: return {};
        }
    case Qt::TextAlignmentRole:
        if (index.column() == SizeColumn) {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
    default:
        return {};
    }
}

QVariant FileTableModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation == Qt::Vertical) {
        if (role == Qt::DisplayRole) {
            return section + 1;
        }
        return {};
    }

    if (role == Qt::DisplayRole) {
        switch (section) {
        case NameColumn: return QStringLiteral("文件名");
        case SizeColumn: return QStringLiteral("大小");
        case ModifiedColumn: return QStringLiteral("修改时间");
        case DirectoryColumn: return QStringLiteral("所在目录");
        default: return {};
        }
    }
    if (role == Qt::TextAlignmentRole) {
        if (section == SizeColumn) {
            return static_cast<int>(Qt::AlignRight | Qt::AlignVCenter);
        }
        if (section == NameColumn || section == ModifiedColumn || section == DirectoryColumn) {
            return static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter);
        }
    }
    return {};
}

void FileTableModel::appendRow(const QString& full_path,
                               uint64_t size,
                               uint64_t last_write_time,
                               uint32_t attributes) {
    Row row;
    row.fullPath = full_path;
    row.separator = row.fullPath.lastIndexOf(QLatin1Char('\\'));
    if (row.separator < 0) {
        row.separator = row.fullPath.lastIndexOf(QLatin1Char('/'));
    }
    row.size = size;
    row.lastWriteTime = last_write_time;
    row.attributes = attributes;
    row.modifiedMs = UiFormat::fileTimeToUnixMs(last_write_time);
    rows_.push_back(std::move(row));
}

void FileTableModel::setEntries(std::vector<folder_scanner::FileEntry> entries) {
    beginResetModel();
    rows_.clear();
    rows_.reserve(entries.size());
    for (const folder_scanner::FileEntry& entry : entries) {
        appendRow(QString::fromStdWString(entry.path),
                  entry.size,
                  entry.lastWriteTime,
                  entry.attributes);
    }
    endResetModel();
}

void FileTableModel::setEntriesFromScanner(const folder_scanner::Scanner& scanner) {
    beginResetModel();
    rows_.clear();
    const uint64_t count = scanner.fileCount();
    if (count > 0) {
        rows_.reserve(static_cast<size_t>(count));
    }
    for (uint64_t i = 0; i < count; ++i) {
        FS_FileInfo info{};
        if (!scanner.fileInfoAt(i, info) || info.path == nullptr) {
            break;
        }
        appendRow(QString::fromWCharArray(info.path),
                  info.size,
                  info.last_write_time,
                  info.attributes);
    }
    endResetModel();
}

void FileTableModel::clear() {
    beginResetModel();
    rows_.clear();
    endResetModel();
}

int FileTableModel::totalCount() const noexcept {
    return static_cast<int>(rows_.size());
}

std::vector<FileTableModel::QueryRow> FileTableModel::snapshotQueryRows() const {
    std::vector<QueryRow> snapshot;
    snapshot.reserve(rows_.size());
    for (const Row& row : rows_) {
        snapshot.push_back(static_cast<const QueryRow&>(row));
    }
    return snapshot;
}

bool FileTableModel::queryRowMatches(const QueryRow& row, const QString& needle) {
    // 路径已包含文件名和目录，直接搜 fullPath。
    if (needle.isEmpty()) {
        return true;
    }
    if (row.fullPath.contains(needle, Qt::CaseInsensitive)) {
        return true;
    }
    return UiFormat::bytes(row.size).contains(needle, Qt::CaseInsensitive) ||
           UiFormat::dateTime(row.lastWriteTime).contains(needle, Qt::CaseInsensitive);
}

bool FileTableModel::queryRowLessThan(const QueryRow& a,
                                      int left_row,
                                      const QueryRow& b,
                                      int right_row,
                                      int column) {
    int compared = 0;
    switch (column) {
    case SizeColumn:
        if (a.size != b.size) {
            return a.size < b.size;
        }
        break;
    case ModifiedColumn:
        if (a.modifiedMs != b.modifiedMs) {
            return a.modifiedMs < b.modifiedMs;
        }
        break;
    case NameColumn:
        compared = compareText(fileNameView(a), fileNameView(b));
        if (compared != 0) {
            return compared < 0;
        }
        break;
    case DirectoryColumn:
        compared = compareText(directoryView(a), directoryView(b));
        if (compared != 0) {
            return compared < 0;
        }
        break;
    default:
        return left_row < right_row;
    }

    /* 所有键相等时按完整路径和行号兜底，
     * 保证同名同大小文件的排序位置稳定。 */
    compared = compareText(QStringView(a.fullPath), QStringView(b.fullPath));
    if (compared != 0) {
        return compared < 0;
    }
    return left_row < right_row;
}

bool FileTableModel::matches(int row, const QString& needle) const {
    if (row < 0 || row >= static_cast<int>(rows_.size()) || needle.isEmpty()) {
        return true;
    }
    return queryRowMatches(rows_[static_cast<size_t>(row)], needle);
}

bool FileTableModel::rowLessThan(int left, int right, int column) const {
    if (left < 0 || right < 0 || left >= static_cast<int>(rows_.size()) ||
        right >= static_cast<int>(rows_.size())) {
        return left < right;
    }
    return queryRowLessThan(rows_[static_cast<size_t>(left)], left,
                            rows_[static_cast<size_t>(right)], right, column);
}

QString FileTableModel::pathAt(int row) const {
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return {};
    }
    return rows_[static_cast<size_t>(row)].fullPath;
}

uint64_t FileTableModel::sizeAt(int row) const {
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return 0;
    }
    return rows_[static_cast<size_t>(row)].size;
}

uint64_t FileTableModel::lastWriteTimeAt(int row) const {
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return 0;
    }
    return rows_[static_cast<size_t>(row)].lastWriteTime;
}

uint32_t FileTableModel::attributesAt(int row) const {
    if (row < 0 || row >= static_cast<int>(rows_.size())) {
        return 0;
    }
    return rows_[static_cast<size_t>(row)].attributes;
}

FileItemDelegate::FileItemDelegate(QObject* parent) : QStyledItemDelegate(parent) {}

void FileItemDelegate::paint(QPainter* painter,
                             const QStyleOptionViewItem& option,
                             const QModelIndex& index) const {
    QStyledItemDelegate::paint(painter, option, index);
    if (painter == nullptr || index.column() >= FileTableModel::ColumnCount - 1) {
        return;
    }
    painter->save();
    painter->setPen(QPen(QColor("#EEF2F7"), 1));
    const int x = option.rect.right();
    painter->drawLine(x, option.rect.top(), x, option.rect.bottom());
    painter->restore();
}

FileFilterProxyModel::FileFilterProxyModel(QObject* parent) : QAbstractProxyModel(parent) {}

FileFilterProxyModel::~FileFilterProxyModel() {
    cancelPending();
}

void FileFilterProxyModel::cancelPending() {
    if (pending_state_) {
        pending_state_->cancelled.store(true, std::memory_order_release);
        pending_state_.reset();
    }
}

void FileFilterProxyModel::setSourceModel(QAbstractItemModel* source_model) {
    if (source_reset_connection_) {
        disconnect(source_reset_connection_);
        source_reset_connection_ = {};
    }
    cancelPending();
    QAbstractProxyModel::setSourceModel(source_model);
    if (source_model != nullptr) {
        source_reset_connection_ = connect(source_model, &QAbstractItemModel::modelReset,
                                           this, &FileFilterProxyModel::onSourceReset);
    }
    onSourceReset();
}

void FileFilterProxyModel::onSourceReset() {
    cancelPending();
    beginResetModel();
    visibleRows_.clear();
    sourceToProxy_.clear();
    endResetModel();
    scheduleRebuild();
}

void FileFilterProxyModel::setFilterText(const QString& text) {
    const QString trimmed = text.trimmed();
    if (trimmed == filterText_) {
        return;
    }
    filterText_ = trimmed;
    scheduleRebuild();
}

void FileFilterProxyModel::sort(int column, Qt::SortOrder order) {
    if (column < 0) {
        return;
    }
    if (sortColumn_ == column && sortOrder_ == order) {
        return;
    }
    sortColumn_ = column;
    sortOrder_ = order;
    scheduleRebuild();
}

std::shared_ptr<FileFilterProxyModel::RebuildResult> FileFilterProxyModel::computeRows(
    const std::shared_ptr<const std::vector<FileTableModel::QueryRow>>& rows,
    const QString& filter,
    int sort_column,
    Qt::SortOrder order,
    const std::shared_ptr<JobState>& state,
    quint64 generation) {
    auto result = std::make_shared<RebuildResult>();
    result->generation = generation;
    const int row_count = static_cast<int>(rows->size());
    result->sourceToProxy.assign(static_cast<size_t>(row_count), -1);
    if (!filter.isEmpty()) {
        result->visibleRows.reserve(static_cast<size_t>(row_count / 4));
    } else {
        result->visibleRows.reserve(static_cast<size_t>(row_count));
    }

    for (int row = 0; row < row_count; ++row) {
        if ((row & 1023) == 0 && state->cancelled.load(std::memory_order_relaxed)) {
            return {};
        }
        const FileTableModel::QueryRow& query_row = (*rows)[static_cast<size_t>(row)];
        if (filter.isEmpty() || FileTableModel::queryRowMatches(query_row, filter)) {
            result->visibleRows.push_back(row);
        }
    }
    if (state->cancelled.load(std::memory_order_relaxed)) {
        return {};
    }

    if (sort_column >= 0) {
        std::stable_sort(result->visibleRows.begin(), result->visibleRows.end(),
                         [rows, sort_column, order](int left, int right) {
                             if (order == Qt::AscendingOrder) {
                                 return FileTableModel::queryRowLessThan(
                                     (*rows)[static_cast<size_t>(left)], left,
                                     (*rows)[static_cast<size_t>(right)], right, sort_column);
                             }
                             return FileTableModel::queryRowLessThan(
                                 (*rows)[static_cast<size_t>(right)], right,
                                 (*rows)[static_cast<size_t>(left)], left, sort_column);
                         });
    }
    if (state->cancelled.load(std::memory_order_relaxed)) {
        return {};
    }

    for (size_t position = 0; position < result->visibleRows.size(); ++position) {
        result->sourceToProxy[static_cast<size_t>(result->visibleRows[position])] =
            static_cast<int>(position);
    }
    return result;
}

void FileFilterProxyModel::scheduleRebuild() {
    cancelPending();
    const quint64 generation = ++generation_;
    auto state = std::make_shared<JobState>();
    pending_state_ = state;

    const auto* model = qobject_cast<const FileTableModel*>(sourceModel());
    if (model == nullptr) {
        auto result = std::make_shared<RebuildResult>();
        result->generation = generation;
        applyResult(std::move(result));
        return;
    }

    auto rows = std::make_shared<const std::vector<FileTableModel::QueryRow>>(
        model->snapshotQueryRows());
    const QString filter = filterText_;
    const int sort_column = sortColumn_;
    const Qt::SortOrder order = sortOrder_;

    if (static_cast<int>(rows->size()) <= kAsyncThreshold) {
        auto result = computeRows(rows, filter, sort_column, order, state, generation);
        if (result) {
            applyResult(std::move(result));
        }
        return;
    }

    busy_ = true;
    emit rebuildStarted();
    QPointer<FileFilterProxyModel> self(this);
    auto task = [self, rows, filter, sort_column, order, state, generation]() {
        if (state->cancelled.load(std::memory_order_relaxed)) {
            return;
        }
        auto result = computeRows(rows, filter, sort_column, order, state, generation);
        if (!result || state->cancelled.load(std::memory_order_relaxed)) {
            return;
        }
        QObject* application = QCoreApplication::instance();
        if (application == nullptr) {
            return;
        }
        QMetaObject::invokeMethod(
            application,
            [self, result, state]() {
                if (self.isNull() || state->cancelled.load(std::memory_order_relaxed)) {
                    return;
                }
                self->applyResult(result);
            },
            Qt::QueuedConnection);
    };
    QThreadPool::globalInstance()->start(new FunctionRunnable(std::move(task)));
}

void FileFilterProxyModel::applyResult(std::shared_ptr<RebuildResult> result) {
    if (!result || result->generation != generation_) {
        return;
    }
    pending_state_.reset();
    busy_ = false;
    beginResetModel();
    visibleRows_ = std::move(result->visibleRows);
    sourceToProxy_ = std::move(result->sourceToProxy);
    endResetModel();
    emit rebuildFinished();
}

bool FileFilterProxyModel::isBusy() const noexcept {
    return busy_;
}

bool FileFilterProxyModel::waitForIdle(int timeout_ms) {
    QElapsedTimer timer;
    timer.start();
    while (busy_ && timer.elapsed() < timeout_ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(1);
    }
    QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    return !busy_;
}

QModelIndex FileFilterProxyModel::index(int row, int column, const QModelIndex& parent) const {
    if (parent.isValid() || row < 0 || column < 0 ||
        row >= static_cast<int>(visibleRows_.size()) || column >= columnCount()) {
        return {};
    }
    return createIndex(row, column);
}

QModelIndex FileFilterProxyModel::parent(const QModelIndex& child) const {
    Q_UNUSED(child);
    return {};
}

int FileFilterProxyModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(visibleRows_.size());
}

int FileFilterProxyModel::columnCount(const QModelIndex& parent) const {
    if (parent.isValid()) {
        return 0;
    }
    return sourceModel() != nullptr ? sourceModel()->columnCount() : 0;
}

QModelIndex FileFilterProxyModel::mapToSource(const QModelIndex& proxy_index) const {
    if (!proxy_index.isValid() || sourceModel() == nullptr) {
        return {};
    }
    const int row = proxy_index.row();
    const int column = proxy_index.column();
    if (row < 0 || row >= static_cast<int>(visibleRows_.size()) ||
        column < 0 || column >= columnCount()) {
        return {};
    }
    return sourceModel()->index(visibleRows_[static_cast<size_t>(row)], column);
}

QModelIndex FileFilterProxyModel::mapFromSource(const QModelIndex& source_index) const {
    if (!source_index.isValid() || sourceModel() == nullptr ||
        source_index.model() != sourceModel()) {
        return {};
    }
    const int source_row = source_index.row();
    if (source_row < 0 || source_row >= static_cast<int>(sourceToProxy_.size())) {
        return {};
    }
    const int proxy_row = sourceToProxy_[static_cast<size_t>(source_row)];
    if (proxy_row < 0) {
        return {};
    }
    return index(proxy_row, source_index.column());
}

QVariant FileFilterProxyModel::data(const QModelIndex& proxy_index, int role) const {
    const QModelIndex source_index = mapToSource(proxy_index);
    if (!source_index.isValid()) {
        return {};
    }
    return sourceModel()->data(source_index, role);
}

QVariant FileFilterProxyModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (sourceModel() == nullptr) {
        return {};
    }
    return sourceModel()->headerData(section, orientation, role);
}
