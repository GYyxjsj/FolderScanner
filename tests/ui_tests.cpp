#include "TestHarness.h"
#include "FsTestUtils.h"

#include "Elevation.h"
#include "FileTableHeaderView.h"
#include "FileTableModel.h"
#include "UiFormat.h"

#include <QApplication>
#include <QHeaderView>
#include <QScrollBar>
#include <QTableView>
#include <QTest>

#include <windows.h>

#include <string>
#include <vector>

namespace {

folder_scanner::FileEntry makeEntry(const wchar_t* path, uint64_t size) {
    folder_scanner::FileEntry entry;
    entry.path = path;
    entry.size = size;
    entry.lastWriteTime = 133500000000000000ULL;
    entry.attributes = FILE_ATTRIBUTE_NORMAL;
    return entry;
}

QPoint header_section_center(const QHeaderView* header, int section) {
    const int x = header->sectionViewportPosition(section) + header->sectionSize(section) / 2;
    return QPoint(x, header->viewport()->height() / 2);
}

}  // namespace

TEST_CASE(header_click_sorts_and_updates_indicator) {
    FileTableModel model;
    model.setEntries({
        makeEntry(L"C:\\data\\b.txt", 200),
        makeEntry(L"C:\\data\\a.txt", 50),
        makeEntry(L"C:\\data\\c.txt", 100),
    });
    CHECK_EQ(model.rowCount(), 3);
    CHECK_EQ(model.columnCount(), 4);
    CHECK(!model.data(model.index(0, FileTableModel::NameColumn), Qt::ToolTipRole).isValid());

    FileFilterProxyModel proxy;
    proxy.setSourceModel(&model);

    QTableView view;
    auto* header = new FileTableHeaderView(&view);
    view.setHorizontalHeader(header);
    view.setItemDelegate(new FileItemDelegate(&view));
    view.setModel(&proxy);
    view.setSortingEnabled(true);
    view.sortByColumn(FileTableModel::NameColumn, Qt::AscendingOrder);
    header->setSortIndicatorShown(false);
    header->setSectionResizeMode(FileTableModel::NameColumn, QHeaderView::Interactive);
    header->setSectionResizeMode(FileTableModel::SizeColumn, QHeaderView::Interactive);
    header->setSectionResizeMode(FileTableModel::ModifiedColumn, QHeaderView::Interactive);
    header->setSectionResizeMode(FileTableModel::DirectoryColumn, QHeaderView::Interactive);
    header->setStretchLastSection(false);
    view.setColumnWidth(FileTableModel::NameColumn, 270);
    view.setColumnWidth(FileTableModel::SizeColumn, 105);
    view.setColumnWidth(FileTableModel::ModifiedColumn, 155);
    view.setColumnWidth(FileTableModel::DirectoryColumn, 580);
    view.resize(900, 300);
    view.setAttribute(Qt::WA_DontShowOnScreen, true);
    view.show();
    QTest::qWait(40);

    CHECK(view.horizontalScrollBar()->maximum() > 0);
    const int before_resize = header->sectionSize(FileTableModel::NameColumn);
    const QPoint grip(header->sectionViewportPosition(FileTableModel::NameColumn) +
                          before_resize - 1,
                      header->viewport()->height() / 2);
    QTest::mousePress(header->viewport(), Qt::LeftButton, Qt::NoModifier, grip);
    QTest::mouseMove(header->viewport(), grip + QPoint(30, 0), 20);
    QTest::mouseRelease(header->viewport(), Qt::LeftButton, Qt::NoModifier,
                        grip + QPoint(30, 0));
    QTest::qWait(30);
    CHECK(header->sectionSize(FileTableModel::NameColumn) > before_resize);

    CHECK_EQ(header->sortIndicatorSection(), static_cast<int>(FileTableModel::NameColumn));
    CHECK(header->sortIndicatorOrder() == Qt::AscendingOrder);
    CHECK(proxy.data(proxy.index(0, FileTableModel::NameColumn)).toString() == QStringLiteral("a.txt"));

    QTest::mouseClick(header->viewport(), Qt::LeftButton, Qt::NoModifier,
                      header_section_center(header, FileTableModel::SizeColumn));
    QTest::qWait(40);
    CHECK_EQ(header->sortIndicatorSection(), static_cast<int>(FileTableModel::SizeColumn));
    CHECK(header->sortIndicatorOrder() == Qt::AscendingOrder);
    CHECK(proxy.data(proxy.index(0, FileTableModel::SizeColumn)).toString() == QStringLiteral("50 B"));
    CHECK(proxy.data(proxy.index(2, FileTableModel::SizeColumn)).toString() == QStringLiteral("200 B"));

    QTest::mouseClick(header->viewport(), Qt::LeftButton, Qt::NoModifier,
                      header_section_center(header, FileTableModel::SizeColumn));
    QTest::qWait(40);
    CHECK_EQ(header->sortIndicatorSection(), static_cast<int>(FileTableModel::SizeColumn));
    CHECK(header->sortIndicatorOrder() == Qt::DescendingOrder);
    CHECK(proxy.data(proxy.index(0, FileTableModel::SizeColumn)).toString() == QStringLiteral("200 B"));
}

TEST_CASE(filter_and_sort_roles) {
    FileTableModel model;
    model.setEntries({
        makeEntry(L"C:\\data\\Alpha\\report.pdf", 1024),
        makeEntry(L"C:\\data\\Beta\\notes.txt", 20),
        makeEntry(L"C:\\data\\Beta\\Report_Final.PDF", 4096),
    });

    FileFilterProxyModel proxy;
    proxy.setSourceModel(&model);
    proxy.setFilterText(QStringLiteral("report"));
    CHECK_EQ(proxy.rowCount(), 2);

    proxy.setFilterText(QStringLiteral("beta"));
    CHECK_EQ(proxy.rowCount(), 2);

    proxy.setFilterText(QStringLiteral("不存在"));
    CHECK_EQ(proxy.rowCount(), 0);

    proxy.setFilterText(QString());
    CHECK_EQ(proxy.rowCount(), 3);
    proxy.sort(FileTableModel::SizeColumn, Qt::DescendingOrder);
    CHECK(proxy.data(proxy.index(0, FileTableModel::SizeColumn)).toString() == QStringLiteral("4.00 KB"));
    CHECK(proxy.data(proxy.index(2, FileTableModel::SizeColumn)).toString() == QStringLiteral("20 B"));

    // 同名同大小记录按完整路径稳定排序，排序后不会抖动。
    FileTableModel tie_model;
    tie_model.setEntries({
        makeEntry(L"C:\\z\\app.log", 10),
        makeEntry(L"C:\\a\\app.log", 10),
    });
    FileFilterProxyModel tie_proxy;
    tie_proxy.setSourceModel(&tie_model);
    tie_proxy.sort(FileTableModel::NameColumn, Qt::AscendingOrder);
    CHECK(tie_proxy.data(tie_proxy.index(0, FileTableModel::DirectoryColumn)).toString() ==
          QStringLiteral("C:\\a"));
}

TEST_CASE(elevation_helpers_are_safe) {
    CHECK(elevation::quoteArgument(QStringLiteral("C:\\")) == QStringLiteral("\"C:\\\\\""));
    CHECK(elevation::quoteArgument(QStringLiteral("C:\\data\\sample")) ==
          QStringLiteral("\"C:\\data\\sample\""));
    CHECK(elevation::quoteArgument(QStringLiteral("C:\\data with space")) ==
          QStringLiteral("\"C:\\data with space\""));
    CHECK(elevation::isProcessElevated() == elevation::isProcessElevated());
}

TEST_CASE(csv_fields_are_neutralized) {
    CHECK(UiFormat::csvField(QStringLiteral("=cmd|' /C calc'!A0")) ==
          QStringLiteral("'=cmd|' /C calc'!A0"));
    CHECK(UiFormat::csvField(QStringLiteral("=1,2")) == QStringLiteral("\"'=1,2\""));
    CHECK(UiFormat::csvField(QStringLiteral("+SUM(A1)")) == QStringLiteral("'+SUM(A1)"));
    CHECK(UiFormat::csvField(QStringLiteral("普通文件.txt")) == QStringLiteral("普通文件.txt"));
    CHECK(UiFormat::csvField(QStringLiteral("a,b\"c")) == QStringLiteral("\"a,b\"\"c\""));
}

TEST_CASE(model_loads_directly_from_scanner) {
    testfs::TempDirectory directory(L"model_direct");
    testfs::writeFile(directory.path() + L"\\one.bin", 17);
    testfs::writeFile(directory.path() + L"\\two.bin", 33);

    folder_scanner::Scanner scanner(directory.path(), folder_scanner::Options{2, 0, false});
    CHECK_EQ(scanner.start(), FS_OK);
    CHECK_EQ(scanner.wait(5000), FS_OK);

    FileTableModel model;
    model.setEntriesFromScanner(scanner);
    CHECK_EQ(model.rowCount(), 2);
    CHECK_EQ(model.totalCount(), 2);
    int total_size = 0;
    for (int row = 0; row < model.rowCount(); ++row) {
        total_size += static_cast<int>(model.sizeAt(row));
        CHECK(!model.pathAt(row).isEmpty());
    }
    CHECK_EQ(total_size, 50);
}

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    return test::runAll("FolderScanner UI model tests");
}