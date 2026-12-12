// SPDX-License-Identifier: MPL-2.0

#include "filepanel.h"

#include "directorymodel.h"

#include <QDir>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QTableView>
#include <QVBoxLayout>

namespace dirhatch {

FilePanel::FilePanel(CoreClient *core, QWidget *parent)
    : QWidget(parent)
    , m_model(new DirectoryModel(core, this))
    , m_pathLabel(new QLabel(this))
    , m_view(new QTableView(this))
    , m_statusLabel(new QLabel(this))
{
    m_pathLabel->setAutoFillBackground(true);
    m_pathLabel->setContentsMargins(6, 3, 6, 3);
    m_pathLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_statusLabel->setContentsMargins(6, 2, 6, 2);

    m_view->setModel(m_model);
    m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_view->setSelectionMode(QAbstractItemView::SingleSelection);
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_view->setTabKeyNavigation(false);
    m_view->setShowGrid(false);
    m_view->setWordWrap(false);
    m_view->setCornerButtonEnabled(false);
    m_view->setTextElideMode(Qt::ElideMiddle);

    // Fixed row heights and column widths keep large folders fast: nothing
    // has to be measured row by row.
    const QFontMetrics metrics(m_view->font());
    QHeaderView *rows = m_view->verticalHeader();
    rows->hide();
    rows->setSectionResizeMode(QHeaderView::Fixed);
    rows->setDefaultSectionSize(metrics.height() + 6);
    QHeaderView *columns = m_view->horizontalHeader();
    columns->setHighlightSections(false);
    columns->setSectionResizeMode(DirectoryModel::NameColumn, QHeaderView::Stretch);
    columns->resizeSection(DirectoryModel::SizeColumn,
                           metrics.horizontalAdvance(QStringLiteral("0000.0 MiB")) + 16);
    columns->resizeSection(DirectoryModel::ModifiedColumn,
                           metrics.horizontalAdvance(QStringLiteral("00/00/0000 00:00 PM")) + 16);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_pathLabel);
    layout->addWidget(m_view, 1);
    layout->addWidget(m_statusLabel);

    m_view->installEventFilter(this);
    connect(m_view, &QTableView::doubleClicked, this, &FilePanel::activateCurrent);
    connect(m_model, &DirectoryModel::stateChanged, this, &FilePanel::updateStatus);
    connect(m_model, &DirectoryModel::rowsInserted, this, &FilePanel::updateStatus);
    connect(m_model, &DirectoryModel::rowsInserted, this, &FilePanel::ensureCurrentRow);
    connect(m_model, &DirectoryModel::folderOpened, this, [this] {
        updatePath();
        ensureCurrentRow();
        m_view->scrollToTop();
    });
    connect(m_model, &DirectoryModel::currentNameLoaded, this, [this](int row) {
        const QModelIndex index = m_model->index(row, DirectoryModel::NameColumn);
        m_view->setCurrentIndex(index);
        m_view->scrollTo(index, QAbstractItemView::PositionAtCenter);
    });

    setActive(false);
    updatePath();
    updateStatus();
}

bool FilePanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_view) {
        switch (event->type()) {
        case QEvent::FocusIn:
            setActive(true);
            break;
        case QEvent::FocusOut:
            setActive(false);
            break;
        case QEvent::KeyPress: {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
                activateCurrent();
                return true;
            }
            if (key->key() == Qt::Key_Backspace) {
                m_model->openParent();
                return true;
            }
            if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) {
                emit switchPanelRequested();
                return true;
            }
            if (key->matches(QKeySequence::Refresh) ||
                (key->key() == Qt::Key_R && key->modifiers() == Qt::ControlModifier)) {
                m_model->reload();
                return true;
            }
            break;
        }
        default:
            break;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void FilePanel::activateCurrent()
{
    const QModelIndex index = m_view->currentIndex();
    if (!index.isValid() || !index.data(DirectoryModel::IsDirectoryRole).toBool())
        return;
    if (index.data(DirectoryModel::IsParentRole).toBool())
        m_model->openParent();
    else
        m_model->openChild(index.data(DirectoryModel::NameRole).toString());
}

void FilePanel::setActive(bool active)
{
    QPalette palette = m_pathLabel->palette();
    const QPalette &app = this->palette();
    palette.setColor(QPalette::Window, active ? app.color(QPalette::Active, QPalette::Highlight)
                                              : app.color(QPalette::Window));
    palette.setColor(QPalette::WindowText,
                     active ? app.color(QPalette::Active, QPalette::HighlightedText)
                            : app.color(QPalette::WindowText));
    m_pathLabel->setPalette(palette);
}

void FilePanel::updatePath()
{
    const QString path = m_model->path();
    m_pathLabel->setText(path.isEmpty() ? tr("…") : QDir::toNativeSeparators(path));
    m_pathLabel->setToolTip(m_pathLabel->text());
}

void FilePanel::updateStatus()
{
    const int count = m_model->entryCount();
    switch (m_model->state()) {
    case DirectoryModel::State::Empty:
        m_statusLabel->clear();
        break;
    case DirectoryModel::State::Loading:
        m_statusLabel->setText(tr("Loading… %n item(s)", nullptr, count));
        break;
    case DirectoryModel::State::Loaded:
        m_statusLabel->setText(tr("%n item(s)", nullptr, count));
        break;
    case DirectoryModel::State::Failed:
        m_statusLabel->setText(m_model->errorString());
        break;
    }
}

void FilePanel::ensureCurrentRow()
{
    if (!m_view->currentIndex().isValid() && m_model->rowCount() > 0)
        m_view->setCurrentIndex(m_model->index(0, DirectoryModel::NameColumn));
}

} // namespace dirhatch
