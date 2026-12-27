// SPDX-License-Identifier: MPL-2.0

#include "themedwidgets.h"

#include "directorymodel.h"
#include "thememanager.h"

#include <QPainter>
#include <QPainterPath>
#include <QStyleOptionTab>

namespace dirhatch {

namespace {

constexpr int IconSize = 16;
constexpr int IconGap = 8;

QColor themeColor(ThemeColor c)
{
    return ThemeManager::instance()->color(c);
}

// The icons are drawn on a 16 x 16 grid.
void drawFolderIcon(QPainter *painter, const QRect &rect, const QColor &color)
{
    static const QPainterPath path = [] {
        QPainterPath tab;
        tab.addRoundedRect(QRectF(1.5, 2.5, 6.5, 6), 1.5, 1.5);
        QPainterPath body;
        body.addRoundedRect(QRectF(1.5, 4.2, 13, 9.3), 1.5, 1.5);
        return tab.united(body);
    }();
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->translate(rect.topLeft());
    painter->fillPath(path, color);
    painter->restore();
}

void drawFileIcon(QPainter *painter, const QRect &rect, const QColor &color)
{
    static const QPainterPath path = [] {
        QPainterPath p(QPointF(4, 1.9));
        p.lineTo(9, 1.9);
        p.lineTo(12.5, 5.4);
        p.lineTo(12.5, 14.1);
        p.lineTo(4, 14.1);
        p.closeSubpath();
        p.moveTo(9, 1.9);
        p.lineTo(9, 5.4);
        p.lineTo(12.5, 5.4);
        return p;
    }();
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->translate(rect.topLeft());
    painter->setPen(QPen(color, 1.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(path);
    painter->restore();
}

QFont headerFont(QFont font)
{
    font.setPointSizeF(font.pointSizeF() * 11 / 13);
    return font;
}

// The current tab's title is bold.
QFont tabFont(QFont font, bool current)
{
    if (current)
        font.setWeight(QFont::DemiBold);
    return font;
}

class SplitterLine : public QSplitterHandle
{
public:
    using QSplitterHandle::QSplitterHandle;

protected:
    void paintEvent(QPaintEvent *) override
    {
        // Wider than the line, so the mouse can grab it.
        QPainter(this).fillRect(contentsRect(), themeColor(ThemeColor::WindowBorder));
    }
};

} // namespace

QString rootBadgeStyle()
{
    return QStringLiteral("QLabel { background: %1; color: %2; font-weight: 600; "
                          "padding: 1px 10px; }")
        .arg(themeColor(ThemeColor::RootBackground).name(),
             themeColor(ThemeColor::RootBadgeText).name());
}

void FileRowDelegate::paint(QPainter *painter, const QStyleOptionViewItem &option,
                            const QModelIndex &index) const
{
    const bool cursor = option.state & QStyle::State_Selected;
    const bool marked = index.data(DirectoryModel::MarkedRole).toBool();
    const bool isName = index.column() == DirectoryModel::NameColumn;
    const auto place = [&option](const QRect &rect) {
        return QStyle::visualRect(option.direction, option.rect, rect);
    };

    if (cursor)
        painter->fillRect(option.rect,
                          themeColor(m_focused ? ThemeColor::PanelCursorBackground
                                               : ThemeColor::PanelCursorInactiveBackground));
    QColor text = themeColor(isName || cursor ? ThemeColor::PanelText : ThemeColor::PanelMutedText);
    if (cursor && m_focused)
        text = themeColor(ThemeColor::PanelCursorText);
    else if (marked)
        text = themeColor(ThemeColor::PanelMarkedText);

    QRect rect = option.rect.adjusted(Margin, 0, -Margin, 0);
    if (isName) {
        if (marked) {
            painter->fillRect(
                place(QRect(option.rect.left(), option.rect.top(), 3, option.rect.height())),
                themeColor(cursor && m_focused ? ThemeColor::PanelMarkedCursorStripe
                                               : ThemeColor::PanelMarkedText));
        }
        const QRect icon = place(
            QRect(rect.left(), rect.top() + (rect.height() - IconSize) / 2, IconSize, IconSize));
        const bool folder = index.data(DirectoryModel::IsDirectoryRole).toBool();
        if (ThemeManager::instance()->theme().systemIcons) {
            index.data(Qt::DecorationRole).value<QIcon>().paint(painter, icon);
        } else {
            const QColor color =
                cursor && m_focused
                    ? text
                    : themeColor(folder ? ThemeColor::PanelFolderIcon : ThemeColor::PanelFileIcon);
            if (folder)
                drawFolderIcon(painter, icon, color);
            else
                drawFileIcon(painter, icon, color);
        }
        rect.setLeft(rect.left() + IconSize + IconGap);
    }

    // Bold for marked entries, italic for links.
    const QVariant modelFont = index.data(Qt::FontRole);
    const QFont font =
        modelFont.isValid() ? modelFont.value<QFont>().resolve(option.font) : option.font;
    const QFontMetrics metrics(font);
    painter->setFont(font);
    painter->setPen(text);
    const Qt::Alignment alignment = (isName ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter;
    painter->drawText(
        place(rect), int(QStyle::visualAlignment(option.direction, alignment)) | Qt::TextSingleLine,
        metrics.elidedText(index.data(Qt::DisplayRole).toString(), option.textElideMode,
                           rect.width()));
}

FileTableHeader::FileTableHeader(QWidget *parent)
    : QHeaderView(Qt::Horizontal, parent)
{}

QSize FileTableHeader::sizeHint() const
{
    return {QHeaderView::sizeHint().width(), QFontMetrics(headerFont(font())).height() + 12};
}

void FileTableHeader::paintEvent(QPaintEvent *event)
{
    QPainter painter(viewport());
    painter.fillRect(viewport()->rect(), themeColor(ThemeColor::PanelBackground));
    painter.fillRect(0, viewport()->height() - 1, viewport()->width(), 1,
                     themeColor(ThemeColor::WindowBorder));
    painter.end();
    QHeaderView::paintEvent(event);
}

void FileTableHeader::paintSection(QPainter *painter, const QRect &rect, int section) const
{
    const bool isName = section == DirectoryModel::NameColumn;
    painter->fillRect(rect, themeColor(ThemeColor::PanelBackground));
    painter->fillRect(rect.left(), rect.bottom(), rect.width(), 1,
                      themeColor(ThemeColor::WindowBorder));
    painter->setFont(headerFont(font()));
    painter->setPen(themeColor(ThemeColor::PanelMutedText));
    // Above their column's values.
    const Qt::Alignment alignment = (isName ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter;
    const QRect area = rect.adjusted(FileRowDelegate::Margin, 0, -FileRowDelegate::Margin, 0);
    const int flags =
        int(QStyle::visualAlignment(layoutDirection(), alignment)) | Qt::TextSingleLine;
    const QString title = model()->headerData(section, Qt::Horizontal).toString();
    painter->drawText(area, flags, title);
    if (!isSortIndicatorShown() || sortIndicatorSection() != section)
        return;

    // Beside the title, where the column has room: up for A to Z, down for
    // the largest or newest first.
    const QRect text = painter->fontMetrics().boundingRect(area, flags, title);
    const bool after = isName == (layoutDirection() == Qt::LeftToRight);
    const QPointF center(after ? text.right() + 10 : text.left() - 10, rect.center().y());
    const double tip = sortIndicatorOrder() == Qt::AscendingOrder ? -2 : 2;
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(QPen(themeColor(ThemeColor::PanelMutedText), 1.3, Qt::SolidLine, Qt::RoundCap,
                         Qt::RoundJoin));
    painter->drawPolyline(QPolygonF{center + QPointF(-3.5, -tip), center + QPointF(0, tip),
                                    center + QPointF(3.5, -tip)});
    painter->restore();
}

void PathEdit::setHostLength(qsizetype length)
{
    m_hostLength = length;
    update();
}

void PathEdit::setHostColor(const QColor &color)
{
    m_hostColor = color;
    update();
}

void PathEdit::paintEvent(QPaintEvent *event)
{
    if (hasFocus() || m_hostLength <= 0 || m_hostLength > text().size()) {
        QLineEdit::paintEvent(event);
        return;
    }
    QPainter painter(this);
    painter.fillRect(rect(), palette().color(QPalette::Base));
    const QRect area = rect().marginsRemoved(textMargins()).adjusted(2, 0, -2, 0);
    QFont bold = font();
    bold.setWeight(QFont::DemiBold);
    const QFontMetrics boldMetrics(bold);
    // Paths are written from left to right in every language.
    const QString host =
        boldMetrics.elidedText(text().first(m_hostLength), Qt::ElideRight, area.width());
    painter.setFont(bold);
    painter.setPen(m_hostColor);
    painter.drawText(area, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, host);
    const int used = boldMetrics.horizontalAdvance(host);
    if (used >= area.width())
        return;
    painter.setFont(font());
    painter.setPen(palette().color(QPalette::Text));
    painter.drawText(area.adjusted(used, 0, 0, 0),
                     Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine,
                     fontMetrics().elidedText(text().sliced(m_hostLength), Qt::ElideMiddle,
                                              area.width() - used));
}

ThemedSplitter::ThemedSplitter(Qt::Orientation orientation, QWidget *parent)
    : QSplitter(orientation, parent)
{
    setHandleWidth(1);
}

QSplitterHandle *ThemedSplitter::createHandle()
{
    return new SplitterLine(orientation(), this);
}

ThemedStatusBar::ThemedStatusBar(QWidget *parent)
    : QStatusBar(parent)
{
    setSizeGripEnabled(false);
    setContentsMargins(10, 1, 10, 0);
}

void ThemedStatusBar::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), themeColor(ThemeColor::WindowBackground));
    painter.fillRect(0, 0, width(), 1, themeColor(ThemeColor::WindowBorder));
    // QStatusBar hides its widgets on the left while it shows a message.
    if (!currentMessage().isEmpty()) {
        int right = width() - FileRowDelegate::Margin;
        for (const QObject *child : children()) {
            const auto *widget = qobject_cast<const QWidget *>(child);
            if (widget && widget->isVisible())
                right = std::min(right, widget->x() - FileRowDelegate::Margin);
        }
        const QRect area(FileRowDelegate::Margin, 1, right - FileRowDelegate::Margin, height() - 1);
        painter.setPen(themeColor(ThemeColor::WindowText));
        painter.drawText(area, Qt::AlignLeading | Qt::AlignVCenter | Qt::TextSingleLine,
                         currentMessage());
    }
}

QRect TabBarStyle::subElementRect(SubElement element, const QStyleOption *option,
                                  const QWidget *widget) const
{
    const QRect rect = QProxyStyle::subElementRect(element, option, widget);
    if (element != SE_TabBarScrollLeftButton && element != SE_TabBarScrollRightButton &&
        element != SE_TabBarTearIndicatorLeft)
        return rect;
    const int width = proxy()->pixelMetric(PM_TabBarScrollButtonWidth, option, widget);
    const QRect bar = option->rect;
    // In left-to-right terms; visualRect() mirrors right-to-left layouts.
    QRect logical = visualRect(option->direction, bar, rect);
    if (element == SE_TabBarScrollLeftButton)
        logical = QRect(bar.left(), bar.top(), width, bar.height());
    else if (element == SE_TabBarScrollRightButton)
        logical = QRect(bar.right() + 1 - width, bar.top(), width, bar.height());
    else if (!logical.isNull())
        logical.moveLeft(bar.left() + width);
    return visualRect(option->direction, bar, logical);
}

int TabBarStyle::pixelMetric(PixelMetric metric, const QStyleOption *option,
                             const QWidget *widget) const
{
    switch (metric) {
    case PM_TabBarTabHSpace:
        return 2 * FileRowDelegate::Margin;
    case PM_TabBarTabVSpace:
        return 16;
    case PM_TabBarTabOverlap:
    case PM_TabBarBaseOverlap:
    case PM_TabBarTabShiftHorizontal:
    case PM_TabBarTabShiftVertical:
        return 0;
    case PM_TabCloseIndicatorWidth:
    case PM_TabCloseIndicatorHeight:
        return 18;
    default:
        return QProxyStyle::pixelMetric(metric, option, widget);
    }
}

int TabBarStyle::styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                           QStyleHintReturn *data) const
{
    if (hint == SH_TabBar_Alignment)
        return Qt::AlignLeft;
    if (hint == SH_TabBar_CloseButtonPosition)
        return QTabBar::RightSide;
    return QProxyStyle::styleHint(hint, option, widget, data);
}

QSize TabBarStyle::sizeFromContents(ContentsType type, const QStyleOption *option,
                                    const QSize &size, const QWidget *widget) const
{
    const auto *tab = qstyleoption_cast<const QStyleOptionTab *>(option);
    if (type != CT_TabBarTab || !tab)
        return QProxyStyle::sizeFromContents(type, option, size, widget);
    // Room for the bold title, so tabs keep their width when they change.
    const QFont font = widget ? widget->font() : QFont();
    const auto width = [&](bool bold) {
        return QFontMetrics(tabFont(font, bold)).size(Qt::TextShowMnemonic, tab->text).width();
    };
    return size + QSize(std::max(0, width(true) - width(false)) + 2, 0);
}

void TabBarStyle::drawPrimitive(PrimitiveElement element, const QStyleOption *option,
                                QPainter *painter, const QWidget *widget) const
{
    if (element == PE_FrameTabBarBase) {
        painter->fillRect(option->rect, themeColor(ThemeColor::WindowBackground));
        painter->fillRect(option->rect.left(), option->rect.bottom(), option->rect.width(), 1,
                          themeColor(ThemeColor::WindowBorder));
        return;
    }
    if (element == PE_IndicatorTabClose) {
        const bool hover = (option->state & State_Enabled) && (option->state & State_MouseOver);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const QRectF box = QRectF(option->rect).adjusted(1, 1, -1, -1);
        if (hover) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(themeColor(ThemeColor::WindowBorder));
            painter->drawRoundedRect(box, 4, 4);
        }
        painter->setPen(
            QPen(themeColor(hover ? ThemeColor::WindowText : ThemeColor::WindowMutedText), 1.3,
                 Qt::SolidLine, Qt::RoundCap));
        const QPointF c = box.center();
        painter->drawLine(c + QPointF(-3, -3), c + QPointF(3, 3));
        painter->drawLine(c + QPointF(3, -3), c + QPointF(-3, 3));
        painter->restore();
        return;
    }
    QProxyStyle::drawPrimitive(element, option, painter, widget);
}

void TabBarStyle::drawControl(ControlElement element, const QStyleOption *option, QPainter *painter,
                              const QWidget *widget) const
{
    const auto *tab = qstyleoption_cast<const QStyleOptionTab *>(option);
    if (tab && element == CE_TabBarTabShape) {
        const bool current = tab->state & State_Selected;
        // Over the line under the tab bar: the tab and its panels are one.
        if (current) {
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setClipRect(tab->rect);
            painter->setPen(Qt::NoPen);
            painter->setBrush(themeColor(ThemeColor::PanelBackground));
            painter->drawRoundedRect(tab->rect.adjusted(0, 0, 0, 10), 6, 6);
            painter->restore();
        }
        return;
    }
    if (tab && element == CE_TabBarTabLabel) {
        const bool current = tab->state & State_Selected;
        QRect rect = tab->rect.adjusted(FileRowDelegate::Margin, 0, -FileRowDelegate::Margin, 0);
        if (!tab->rightButtonSize.isEmpty())
            rect.setRight(rect.right() - tab->rightButtonSize.width());
        painter->save();
        painter->setFont(tabFont(painter->font(), current));
        // QTabBar::setTabTextColor() (root tabs) arrives in the palette.
        const auto *bar = qobject_cast<const QTabBar *>(widget);
        const QColor own = bar ? bar->tabTextColor(tab->tabIndex) : QColor();
        painter->setPen(own.isValid() ? own
                                      : themeColor(current ? ThemeColor::WindowText
                                                           : ThemeColor::WindowMutedText));
        painter->drawText(visualRect(tab->direction, tab->rect, rect),
                          Qt::AlignLeading | Qt::AlignVCenter | Qt::TextShowMnemonic, tab->text);
        painter->restore();
        return;
    }
    QProxyStyle::drawControl(element, option, painter, widget);
}

} // namespace dirhatch
