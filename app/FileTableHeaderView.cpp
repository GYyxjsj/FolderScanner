#include "FileTableHeaderView.h"

#include <QAbstractItemModel>
#include <QColor>
#include <QFontMetrics>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPolygonF>

#include <algorithm>

FileTableHeaderView::FileTableHeaderView(QWidget* parent)
    : QHeaderView(Qt::Horizontal, parent) {
    /* 点击排序与拖拽列宽交给 QHeaderView 处理，
     * 这里只负责绘制，不拦截 press/release。 */
    setSectionsClickable(true);
    setHighlightSections(false);
    setSortIndicatorShown(false);
    setMouseTracking(true);
    setFixedHeight(40);
    setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
}

void FileTableHeaderView::paintSection(QPainter* painter,
                                       const QRect& rect,
                                       int logical_index) const {
    if (painter == nullptr || !rect.isValid()) {
        return;
    }

    /* 每列都画上下双箭头，当前方向高亮；
     * 同时绘制底边线和列间细竖线。 */
    const bool hovered = hovered_section_ == logical_index;
    const bool active = sortIndicatorSection() == logical_index;
    const bool ascending = sortIndicatorOrder() == Qt::AscendingOrder;

    painter->save();
    painter->fillRect(rect, hovered ? QColor("#F1F5F9") : QColor("#F8FAFC"));

    // 底部细线与列间细竖线。
    painter->fillRect(QRect(rect.left(), rect.bottom(), rect.width(), 1), QColor("#E5EAF2"));
    if (logical_index < count() - 1) {
        painter->setPen(QPen(QColor("#E4E9F2"), 1));
        painter->drawLine(rect.right(), rect.top() + 10, rect.right(), rect.bottom() - 10);
    }

    QFont text_font = font();
    text_font.setPixelSize(12);
    text_font.setWeight(QFont::DemiBold);
    painter->setFont(text_font);
    const QFontMetrics metrics(text_font);

    const QString text = model() != nullptr
                             ? model()->headerData(logical_index, Qt::Horizontal, Qt::DisplayRole).toString()
                             : QString();
    constexpr int kLeftPadding = 12;
    constexpr int kRightPadding = 10;
    constexpr int kArrowBlockWidth = 14;
    const int available_text_width =
        std::max(0, rect.width() - kLeftPadding - kRightPadding - kArrowBlockWidth);
    const QString shown_text = metrics.elidedText(text, Qt::ElideRight, available_text_width);

    painter->setPen(active ? QColor("#1E293B") : QColor("#64748B"));
    const QRect text_rect(rect.left() + kLeftPadding,
                          rect.top(),
                          available_text_width,
                          rect.height());
    painter->drawText(text_rect, Qt::AlignLeft | Qt::AlignVCenter, shown_text);

    // 每个可排序列表头都绘制上下双箭头：当前排序列高亮对应方向，其余列显示淡色提示。
    const int text_right = rect.left() + kLeftPadding + metrics.horizontalAdvance(shown_text);
    const qreal arrow_center_x = std::min<qreal>(
        rect.right() - kRightPadding - 5.0, text_right + 8.0);
    const qreal center_y = rect.center().y() + 0.5;

    const QColor muted("#C7D2E2");
    const QColor accent("#2563EB");
    const QColor up_color = active && ascending ? accent : muted;
    const QColor down_color = active && !ascending ? accent : muted;

    painter->setRenderHint(QPainter::Antialiasing, true);
    painter->setPen(Qt::NoPen);

    QPolygonF up_arrow;
    up_arrow << QPointF(arrow_center_x, center_y - 6.5)
             << QPointF(arrow_center_x - 3.5, center_y - 1.5)
             << QPointF(arrow_center_x + 3.5, center_y - 1.5);
    painter->setBrush(up_color);
    painter->drawPolygon(up_arrow);

    QPolygonF down_arrow;
    down_arrow << QPointF(arrow_center_x - 3.5, center_y + 1.5)
               << QPointF(arrow_center_x + 3.5, center_y + 1.5)
               << QPointF(arrow_center_x, center_y + 6.5);
    painter->setBrush(down_color);
    painter->drawPolygon(down_arrow);

    painter->restore();
}

void FileTableHeaderView::mouseMoveEvent(QMouseEvent* event) {
    const int section = logicalIndexAt(event->position().toPoint());
    if (hovered_section_ != section) {
        hovered_section_ = section;
        viewport()->update();
    }
    QHeaderView::mouseMoveEvent(event);
}

void FileTableHeaderView::leaveEvent(QEvent* event) {
    if (hovered_section_ != -1) {
        hovered_section_ = -1;
        viewport()->update();
    }
    QHeaderView::leaveEvent(event);
}
