#include "FileTableModel.h"

#include "UiFormat.h"

#include <QPainter>
#include <QPen>

#include <utility>

namespace {

int compareText(QStringView left, QStringView right) {
    const int insensitive = left.compare(right, Qt::CaseInsensitive);
    if (insensitive != 0) {
        return insensitive;
    }
    return left.compare(right, Qt::CaseSensitive);
}

}  // namespace

FileTableModel::FileTableModel(QObject* parent) : QAbstractTableModel(parent) {}

int FileTableModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : static_cast<int>(rows_.size());
}

int FileTableModel::columnCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : ColumnCount;
}

QStringView FileTableModel::fileNameView(const Row& row) const {
    const QStringView path(row.fullPath);
    return row.separator >= 0 ? path.mid(row.separator + 1) : path;
}

QStringView FileTableModel::directoryView(const Row& row) const {
    if (row.separator < 0) {
        return {};
    }
    return QStringView(row.fullPath).left(row.separator);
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

void FileTableModel::appendRow(const QString& fullPath,
                               uint64_t size,
                               uint64_t lastWriteTime,
                               uint32_t attributes) {
    Row row;
    row.fullPath = fullPath;
    row.separator = row.fullPath.lastIndexOf(QLatin1Char('\\'));
    if (row.separator < 0) {
        row.separator = row.fullPath.lastIndexOf(QLatin1Char('/'));
    }
    row.size = size;
    row.lastWriteTime = lastWriteTime;
    row.attributes = attributes;
    row.modifiedMs = UiFormat::fileTimeToUnixMs(lastWriteTime);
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

bool FileTableModel::matches(int row, const QString& needle) const {
    // 路径已包含文件名和目录，直接搜 fullPath。
    if (row < 0 || row >= static_cast<int>(rows_.size()) || needle.isEmpty()) {
        return true;
    }
    const Row& entry = rows_[static_cast<size_t>(row)];
    if (entry.fullPath.contains(needle, Qt::CaseInsensitive)) {
        return true;
    }
    return UiFormat::bytes(entry.size).contains(needle, Qt::CaseInsensitive) ||
           UiFormat::dateTime(entry.lastWriteTime).contains(needle, Qt::CaseInsensitive);
}

bool FileTableModel::rowLessThan(int left, int right, int column) const {
    if (left < 0 || right < 0 || left >= static_cast<int>(rows_.size()) ||
        right >= static_cast<int>(rows_.size())) {
        return left < right;
    }
    const Row& a = rows_[static_cast<size_t>(left)];
    const Row& b = rows_[static_cast<size_t>(right)];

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
        return left < right;
    }

    /* 所有键相等时按完整路径和行号兜底，
     * 保证同名同大小文件的排序位置稳定。 */
    compared = compareText(QStringView(a.fullPath), QStringView(b.fullPath));
    if (compared != 0) {
        return compared < 0;
    }
    return left < right;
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

FileFilterProxyModel::FileFilterProxyModel(QObject* parent) : QSortFilterProxyModel(parent) {
    setDynamicSortFilter(true);
    setSortRole(FileTableModel::SortRole);
    setSortCaseSensitivity(Qt::CaseInsensitive);
}

void FileFilterProxyModel::setFilterText(const QString& text) {
    const QString trimmed = text.trimmed();
    if (trimmed == filterText_) {
        return;
    }
    filterText_ = trimmed;
    invalidateFilter();
}

bool FileFilterProxyModel::filterAcceptsRow(int source_row, const QModelIndex& source_parent) const {
    if (filterText_.isEmpty()) {
        return true;
    }
    const QAbstractItemModel* model = sourceModel();
    if (model == nullptr) {
        return true;
    }
    if (const auto* table_model = qobject_cast<const FileTableModel*>(model)) {
        return table_model->matches(source_row, filterText_);
    }
    const QModelIndex parent = source_parent;
    for (int column = 0; column < FileTableModel::ColumnCount; ++column) {
        const QString text = model->index(source_row, column, parent).data(Qt::DisplayRole).toString();
        if (text.contains(filterText_, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

bool FileFilterProxyModel::lessThan(const QModelIndex& left, const QModelIndex& right) const {
    if (left.column() != right.column()) {
        return left.column() < right.column();
    }
    if (const auto* table_model = qobject_cast<const FileTableModel*>(sourceModel())) {
        return table_model->rowLessThan(left.row(), right.row(), left.column());
    }
    if (left.column() == FileTableModel::SizeColumn) {
        return left.data(FileTableModel::SortRole).toULongLong() <
               right.data(FileTableModel::SortRole).toULongLong();
    }
    if (left.column() == FileTableModel::ModifiedColumn) {
        return left.data(FileTableModel::SortRole).toLongLong() <
               right.data(FileTableModel::SortRole).toLongLong();
    }
    const QString left_text = left.data(FileTableModel::SortRole).toString();
    const QString right_text = right.data(FileTableModel::SortRole).toString();
    const int compared = QString::compare(left_text, right_text, Qt::CaseInsensitive);
    if (compared != 0) {
        return compared < 0;
    }
    return left_text < right_text;
}
