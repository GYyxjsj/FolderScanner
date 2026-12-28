#ifndef FOLDER_SCANNER_FILETABLEMODEL_H
#define FOLDER_SCANNER_FILETABLEMODEL_H

#include "folder_scanner/Scanner.hpp"

#include <QAbstractProxyModel>
#include <QAbstractTableModel>
#include <QString>
#include <QStringView>
#include <QStyledItemDelegate>

#include <atomic>
#include <cstdint>
#include <memory>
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

    // 排序和筛选在后台只读这份轻量快照。
    struct QueryRow {
        QString fullPath;
        int separator = -1;
        uint64_t size = 0;
        uint64_t lastWriteTime = 0;
        qint64 modifiedMs = 0;
    };

    std::vector<QueryRow> snapshotQueryRows() const;
    static bool queryRowMatches(const QueryRow& row, const QString& needle);
    static bool queryRowLessThan(const QueryRow& left,
                                 int left_row,
                                 const QueryRow& right,
                                 int right_row,
                                 int column);

    bool matches(int row, const QString& needle) const;
    bool rowLessThan(int left, int right, int column) const;
    QString pathAt(int row) const;
    uint64_t sizeAt(int row) const;
    uint64_t lastWriteTimeAt(int row) const;
    uint32_t attributesAt(int row) const;

private:
    // 每行只存完整路径与数值字段，文件名和目录用 QStringView 按需截取。
    struct Row : QueryRow {
        uint32_t attributes = 0;
    };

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

class FileFilterProxyModel final : public QAbstractProxyModel {
    Q_OBJECT

public:
    static constexpr int kAsyncThreshold = 4096;

    explicit FileFilterProxyModel(QObject* parent = nullptr);
    ~FileFilterProxyModel() override;

    void setSourceModel(QAbstractItemModel* sourceModel) override;
    void setFilterText(const QString& text);
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    QModelIndex index(int row, int column,
                      const QModelIndex& parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex& child) const override;
    QModelIndex mapToSource(const QModelIndex& proxyIndex) const override;
    QModelIndex mapFromSource(const QModelIndex& sourceIndex) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

    bool isBusy() const noexcept;
    bool waitForIdle(int timeoutMs = 5000);

signals:
    void rebuildStarted();
    void rebuildFinished();

private:
    struct JobState {
        std::atomic<bool> cancelled{false};
    };

    struct RebuildResult {
        quint64 generation = 0;
        std::vector<int> visibleRows;
        std::vector<int> sourceToProxy;
    };

    void onSourceReset();
    void scheduleRebuild();
    void applyResult(std::shared_ptr<RebuildResult> result);
    void cancelPending();
    static std::shared_ptr<RebuildResult> computeRows(
        const std::shared_ptr<const std::vector<FileTableModel::QueryRow>>& rows,
        const QString& filter,
        int sort_column,
        Qt::SortOrder order,
        const std::shared_ptr<JobState>& state,
        quint64 generation);

    QMetaObject::Connection source_reset_connection_;
    QString filterText_;
    int sortColumn_ = -1;
    Qt::SortOrder sortOrder_ = Qt::AscendingOrder;
    std::vector<int> visibleRows_;
    std::vector<int> sourceToProxy_;
    quint64 generation_ = 0;
    std::shared_ptr<JobState> pending_state_;
    bool busy_ = false;
};

#endif  // FOLDER_SCANNER_FILETABLEMODEL_H
