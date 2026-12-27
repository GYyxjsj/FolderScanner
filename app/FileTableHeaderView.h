#ifndef FOLDER_SCANNER_FILETABLEHEADERVIEW_H
#define FOLDER_SCANNER_FILETABLEHEADERVIEW_H

#include <QHeaderView>

class FileTableHeaderView final : public QHeaderView {
    Q_OBJECT

public:
    explicit FileTableHeaderView(QWidget* parent = nullptr);

protected:
    void paintSection(QPainter* painter, const QRect& rect, int logicalIndex) const override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;

private:
    int hovered_section_ = -1;
};

#endif  // FOLDER_SCANNER_FILETABLEHEADERVIEW_H