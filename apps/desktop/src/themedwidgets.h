// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QHeaderView>
#include <QLineEdit>
#include <QProxyStyle>
#include <QSplitter>
#include <QStatusBar>
#include <QStyledItemDelegate>

namespace dirhatch {

// Parts of the main window drawn in the theme's colors on every operating
// system. Native styles use their own colors for these (ADR-0021).

// Style sheet of the labels that warn about working as root.
QString rootBadgeStyle();

// The rows of a file panel.
class FileRowDelegate : public QStyledItemDelegate
{
    Q_OBJECT

public:
    // Space left and right of the text in a cell.
    static constexpr int Margin = 12;

    using QStyledItemDelegate::QStyledItemDelegate;

    // Whether the keyboard is in this panel: the cursor row stands out more.
    void setFocused(bool focused) { m_focused = focused; }
    bool isFocused() const { return m_focused; }

    void paint(QPainter *painter, const QStyleOptionViewItem &option,
               const QModelIndex &index) const override;

private:
    bool m_focused = false;
};

// The column titles of a file panel.
class FileTableHeader : public QHeaderView
{
    Q_OBJECT

public:
    explicit FileTableHeader(QWidget *parent = nullptr);

    QSize sizeHint() const override;

protected:
    void paintSection(QPainter *painter, const QRect &rect, int section) const override;
    // The space right of the last column.
    void paintEvent(QPaintEvent *event) override;
};

// A path bar that shows the server's name in its own color while the user
// does not edit it.
class PathEdit : public QLineEdit
{
    Q_OBJECT

public:
    using QLineEdit::QLineEdit;

    // The first length characters are the server's name.
    void setHostLength(qsizetype length);
    void setHostColor(const QColor &color);
    QColor hostColor() const { return m_hostColor; }

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    qsizetype m_hostLength = 0;
    QColor m_hostColor;
};

// A splitter with a one pixel line between its parts.
class ThemedSplitter : public QSplitter
{
    Q_OBJECT

public:
    explicit ThemedSplitter(Qt::Orientation orientation, QWidget *parent = nullptr);

protected:
    QSplitterHandle *createHandle() override;
};

// A status bar with a line above it.
class ThemedStatusBar : public QStatusBar
{
    Q_OBJECT

public:
    explicit ThemedStatusBar(QWidget *parent = nullptr);

protected:
    void paintEvent(QPaintEvent *event) override;
};

// The tab bar of the main window, for tabs on top. Qt styles put both scroll
// buttons of a tab bar at its right end. This style puts the left one at the
// left end, with the "torn tab" indicator right of it, and QTabBar shows the
// tabs between the two buttons. Both get the width QTabBar gives the buttons,
// so no tab goes under them.
class TabBarStyle : public QProxyStyle
{
    Q_OBJECT

public:
    using QProxyStyle::QProxyStyle;

    QRect subElementRect(SubElement element, const QStyleOption *option,
                         const QWidget *widget) const override;
    int pixelMetric(PixelMetric metric, const QStyleOption *option,
                    const QWidget *widget) const override;
    int styleHint(StyleHint hint, const QStyleOption *option, const QWidget *widget,
                  QStyleHintReturn *data) const override;
    QSize sizeFromContents(ContentsType type, const QStyleOption *option, const QSize &size,
                           const QWidget *widget) const override;
    void drawPrimitive(PrimitiveElement element, const QStyleOption *option, QPainter *painter,
                       const QWidget *widget) const override;
    void drawControl(ControlElement element, const QStyleOption *option, QPainter *painter,
                     const QWidget *widget) const override;
};

} // namespace dirhatch
