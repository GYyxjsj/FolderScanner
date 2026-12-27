#ifndef FOLDER_SCANNER_FILETABLEMODEL_H
#define FOLDER_SCANNER_FILETABLEMODEL_H

#include "folder_scanner/Scanner.hpp"

#include <QAbstractTableModel>
#include <QSortFilterProxyModel>
#include <QString>
#include <QStringView>
#include <QStyledItemDelegate>

#include <vector>

class QPainter;
class QStyleOptionViewItem;

class FileTableModel final : public QAbstractTableModel {
    Q_OBJECT

public:
    enum Column {
        NameColumn = 0,
        SizeColumn = 1,
        ModifiedColumn = 2,
        DirectoryColumn = 3,
        ColumnCount = 4
    };

    enum Role {
        SortRole = Qt::UserRole + 1
    };

    explicit FileTableModel(QObject* parent = nullptr);

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

    void setEntries(std::vector<folder_scanner::FileEntry> entries);
    // 直接借用扫描结果指针填充行，避免复制 FileEntry 向量。
    void setEntriesFromScanner(const folder_scanner::Scanner& scanner);
    void clear();

    int totalCount() const noexcept;
    bool matches(int row, const QString& needle) const;
    bool rowLessThan(int left, int right, int column) const;
    QString pathAt(int row) const;
    uint64_t sizeAt(int row) const;
    uint64_t lastWriteTimeAt(int row) const;
    uint32_t attributesAt(int row) const;

private:
    // 每行只存完整路径与数值字段，文件名和目录用 QStringView 按需截取。
    struct Row {
        QString fullPath;
        int separator = -1;
        uint64_t size = 0;
        uint64_t lastWriteTime = 0;
        uint32_t attributes = 0;
        qint64 modifiedMs = 0;
    };

    QStringView fileNameView(const Row& row) const;
    QStringView directoryView(const Row& row) const;
    QString directoryText(const Row& row) const;
    void appendRow(const QString& fullPath,
                   uint64_t size,
                   uint64_t lastWriteTime,
                   uint32_t attributes);

    std::vector<Row> rows_;
};

class FileItemDelegate final : public QStyledItemDelegate {
    Q_OBJECT

public:
    explicit FileItemDelegate(QObject* parent = nullptr);
    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override;
};

class FileFilterProxyModel final : public QSortFilterProxyModel {
    Q_OBJECT

public:
    explicit FileFilterProxyModel(QObject* parent = nullptr);

    void setFilterText(const QString& text);
    bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override;
    bool lessThan(const QModelIndex& left, const QModelIndex& right) const override;

private:
    QString filterText_;
};

#endif  // FOLDER_SCANNER_FILETABLEMODEL_H
