// SPDX-License-Identifier: MPL-2.0

#include "filepanel.h"

#include "themedwidgets.h"
#include "thememanager.h"

#include <QDir>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QMouseEvent>
#include <QRegularExpression>
#include <QTableView>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

namespace dirhatch {

FilePanel::FilePanel(CoreClient *core, ConnectionManager *connections, QWidget *parent)
    : QWidget(parent)
    , m_model(new DirectoryModel(core, connections, this))
    , m_pathEdit(new PathEdit(this))
    , m_userBadge(new QLabel(tr("root"), this))
    , m_view(new QTableView(this))
    , m_delegate(new FileRowDelegate(this))
    , m_searchEdit(new QLineEdit(this))
    , m_statusLabel(new QLabel(this))
{
    m_pathEdit->setFrame(false);
    m_pathEdit->setTextMargins(10, 0, 10, 0);
    m_pathEdit->setFixedHeight(m_pathEdit->fontMetrics().height() + 14);
    m_pathEdit->setPlaceholderText(tr("Folder, user@host:/path, or ssh://user@host:port/path"));
    m_pathEdit->installEventFilter(this);
    connect(m_pathEdit, &QLineEdit::returnPressed, this, [this] {
        if (openLocation(m_pathEdit->text()))
            m_view->setFocus();
    });
    m_statusLabel->setContentsMargins(12, 4, 12, 4);
    // It shows errors from servers.
    m_statusLabel->setTextFormat(Qt::PlainText);
    // Long text must not make the panel wider.
    m_statusLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    m_userBadge->setObjectName(QStringLiteral("userBadge"));
    m_userBadge->setToolTip(
        tr("This panel works as root: a root shell in the terminal lends its rights. "
           "It goes back to your user when that shell exits."));
    m_userBadge->hide();

    m_searchEdit->setPlaceholderText(tr("Search: type the start of a name; Down/Up for more"));
    m_searchEdit->setTextMargins(6, 2, 6, 2);
    m_searchEdit->hide();
    m_searchEdit->installEventFilter(this);
    connect(m_searchEdit, &QLineEdit::textEdited, this, [this](const QString &text) {
        m_searchFound = text.isEmpty() || findMatch(0, 1);
        updateSearchColors();
    });

    m_view->setModel(m_model);
    m_view->setItemDelegate(m_delegate);
    m_view->setHorizontalHeader(new FileTableHeader(m_view));
    m_view->setFrameShape(QFrame::NoFrame);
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
    // Marked entries are bold.
    QFont bold = m_view->font();
    bold.setBold(true);
    const QFontMetrics metrics(bold);
    constexpr int Margins = 2 * FileRowDelegate::Margin;
    QHeaderView *rows = m_view->verticalHeader();
    rows->hide();
    rows->setSectionResizeMode(QHeaderView::Fixed);
    rows->setDefaultSectionSize(metrics.height() + 6);
    QHeaderView *columns = m_view->horizontalHeader();
    columns->setHighlightSections(false);
    columns->setSectionResizeMode(DirectoryModel::NameColumn, QHeaderView::Stretch);
    columns->resizeSection(DirectoryModel::SizeColumn,
                           metrics.horizontalAdvance(QStringLiteral("≥ 000.00 MiB")) + Margins);
    columns->resizeSection(DirectoryModel::ModifiedColumn,
                           metrics.horizontalAdvance(QStringLiteral("00/00/0000 00:00 PM")) +
                               Margins);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *pathRow = new QHBoxLayout;
    pathRow->setContentsMargins(0, 0, 0, 0);
    pathRow->setSpacing(0);
    pathRow->addWidget(m_pathEdit, 1);
    pathRow->addWidget(m_userBadge);
    layout->addLayout(pathRow);
    layout->addWidget(m_view, 1);
    layout->addWidget(m_searchEdit);
    layout->addWidget(m_statusLabel);

    m_view->installEventFilter(this);
    m_view->viewport()->installEventFilter(this);
    connect(m_model, &DirectoryModel::marksChanged, this, &FilePanel::updateStatus);
    connect(m_model, &DirectoryModel::countingChanged, this, [this] {
        updateStatus();
        // The folders may have moved to their place by size.
        if (!m_model->isCounting() && m_model->sortKey() == DirectoryModel::SortKey::Size &&
            m_view->currentIndex().isValid())
            m_view->scrollTo(m_view->currentIndex());
    });
    connect(m_view, &QTableView::doubleClicked, this, &FilePanel::activateCurrent);
    connect(m_model, &DirectoryModel::stateChanged, this, &FilePanel::updateStatus);
    connect(m_model, &DirectoryModel::stateChanged, this, [this] {
        if (m_model->state() == DirectoryModel::State::Failed)
            showError();
    });
    connect(m_model, &DirectoryModel::rowsInserted, this, &FilePanel::updateStatus);
    connect(m_model, &DirectoryModel::rowsInserted, this, &FilePanel::ensureCurrentRow);
    connect(m_model, &DirectoryModel::folderOpened, this, [this] {
        updatePath();
        ensureCurrentRow();
        m_view->scrollToTop();
        recordHistory();
    });
    connect(m_model, &DirectoryModel::stateChanged, this, [this] {
        if (m_model->state() == DirectoryModel::State::Failed)
            m_historyTarget = -1;
    });
    connect(m_view->selectionModel(), &QItemSelectionModel::currentChanged, this, [this] {
        // Only while the history's current folder is shown: not while a
        // new folder replaces it.
        if (m_historyIndex < 0)
            return;
        Place &place = m_history[m_historyIndex];
        if (place.destination == m_model->destination() && place.path == m_model->path() &&
            m_view->currentIndex().isValid())
            place.current = m_view->currentIndex().data(DirectoryModel::NameRole).toString();
    });
    columns->setSectionsClickable(true);
    columns->setSortIndicatorShown(true);
    connect(columns, &QHeaderView::sectionClicked, this, [this](int section) {
        sortBy(section == DirectoryModel::SizeColumn       ? DirectoryModel::SortKey::Size
               : section == DirectoryModel::ModifiedColumn ? DirectoryModel::SortKey::Modified
                                                           : DirectoryModel::SortKey::Name);
    });
    updateSortIndicator();
    connect(m_model, &DirectoryModel::currentNameLoaded, this, [this](int row) {
        const QModelIndex index = m_model->index(row, DirectoryModel::NameColumn);
        m_view->setCurrentIndex(index);
        m_view->scrollTo(index, QAbstractItemView::PositionAtCenter);
    });

    updatePath();
    updateStatus();
    applyTheme();
    connect(ThemeManager::instance(), &ThemeManager::changed, this, &FilePanel::applyTheme);
}

bool FilePanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_pathEdit) {
        if (event->type() == QEvent::KeyPress &&
            static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            updatePath();
            m_view->setFocus();
            return true;
        }
        if (event->type() == QEvent::FocusIn) {
            updatePathColors();
            QTimer::singleShot(0, m_pathEdit, &QLineEdit::selectAll);
        } else if (event->type() == QEvent::FocusOut) {
            updatePath();
        }
        return QWidget::eventFilter(watched, event);
    }
    if (watched == m_searchEdit) {
        if (event->type() == QEvent::KeyPress) {
            auto *key = static_cast<QKeyEvent *>(event);
            const int row = m_view->currentIndex().row();
            switch (key->key()) {
            case Qt::Key_Down:
                findMatch(row + 1, 1);
                return true;
            case Qt::Key_Up:
                findMatch(row - 1, -1);
                return true;
            case Qt::Key_Return:
            case Qt::Key_Enter:
            case Qt::Key_Escape:
                m_view->setFocus();
                return true;
            default:
                break;
            }
        } else if (event->type() == QEvent::FocusIn) {
            setFocused(true);
        } else if (event->type() == QEvent::FocusOut) {
            setFocused(false);
            endQuickSearch();
        }
        return QWidget::eventFilter(watched, event);
    }
    if (watched == m_view->viewport() && event->type() == QEvent::MouseButtonPress)
        return handleMouse(static_cast<QMouseEvent *>(event));
    if (watched == m_view) {
        switch (event->type()) {
        case QEvent::FocusIn:
            setFocused(true);
            break;
        case QEvent::FocusOut:
            setFocused(false);
            break;
        case QEvent::KeyPress: {
            auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
                activateCurrent();
                return true;
            }
            if (key->key() == Qt::Key_Escape && m_model->isCounting()) {
                m_model->stopCounting();
                return true;
            }
            if (key->key() == Qt::Key_Backspace) {
                m_model->openParent();
                return true;
            }
            if ((key->key() == Qt::Key_Home || key->key() == Qt::Key_End) &&
                !(key->modifiers() & ~(Qt::KeypadModifier | Qt::ShiftModifier))) {
                const int rows = m_model->rowCount();
                if (rows > 0) {
                    const QModelIndex index = m_model->index(
                        key->key() == Qt::Key_Home ? 0 : rows - 1, DirectoryModel::NameColumn);
                    m_view->setCurrentIndex(index);
                    m_view->scrollTo(index);
                }
                return true;
            }
            const auto plainMods = key->modifiers() & ~Qt::KeypadModifier;
            if ((key->key() == Qt::Key_Insert || key->key() == Qt::Key_Space) &&
                plainMods == Qt::NoModifier) {
                toggleMarkAndMove(1);
                return true;
            }
            if ((key->key() == Qt::Key_Down || key->key() == Qt::Key_Up) &&
                plainMods == Qt::ShiftModifier) {
                toggleMarkAndMove(key->key() == Qt::Key_Down ? 1 : -1);
                return true;
            }
            if (key->key() == Qt::Key_Tab || key->key() == Qt::Key_Backtab) {
                emit switchPanelRequested();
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

QString FilePanel::currentName() const
{
    const QModelIndex index = m_view->currentIndex();
    if (!index.isValid() || index.data(DirectoryModel::IsParentRole).toBool())
        return {};
    return index.data(DirectoryModel::NameRole).toString();
}

void FilePanel::refresh()
{
    if (m_model->state() == DirectoryModel::State::Loaded ||
        m_model->state() == DirectoryModel::State::Failed)
        m_model->open(m_model->path(), {}, currentName());
}

QStringList FilePanel::selectedNames() const
{
    if (m_model->markedCount() > 0)
        return m_model->markedNames();
    const QString name = currentName();
    return name.isEmpty() ? QStringList() : QStringList{name};
}

void FilePanel::toggleMarkAndMove(int step)
{
    const int row = m_view->currentIndex().row();
    if (row < 0)
        return;
    m_model->setMarked(row, !m_model->isMarked(row));
    const int next = std::clamp(row + step, 0, m_model->rowCount() - 1);
    const QModelIndex index = m_model->index(next, DirectoryModel::NameColumn);
    m_view->setCurrentIndex(index);
    m_view->scrollTo(index);
}

bool FilePanel::handleMouse(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return false;
    const QModelIndex clicked = m_view->indexAt(event->position().toPoint());
    if (!clicked.isValid())
        return false;
    // Cmd on macOS: Qt reports it as Control.
    if (event->modifiers() == Qt::ControlModifier) {
        m_model->setMarked(clicked.row(), !m_model->isMarked(clicked.row()));
    } else if (event->modifiers() == Qt::ShiftModifier) {
        const int from = std::max(m_view->currentIndex().row(), 0);
        for (int row = std::min(from, clicked.row()); row <= std::max(from, clicked.row()); ++row)
            m_model->setMarked(row, true);
    } else {
        return false;
    }
    m_view->setFocus();
    m_view->setCurrentIndex(m_model->index(clicked.row(), DirectoryModel::NameColumn));
    return true;
}

void FilePanel::recordHistory()
{
    const Place place{m_model->destination(), m_model->path(), {}};
    if (const qsizetype target = std::exchange(m_historyTarget, -1);
        target >= 0 && target < m_history.size()) {
        m_historyIndex = target;
        m_history[target].destination = place.destination;
        m_history[target].path = place.path;
        return;
    }
    if (m_historyIndex >= 0 && m_history[m_historyIndex].destination == place.destination &&
        m_history[m_historyIndex].path == place.path)
        return;
    m_history.resize(m_historyIndex + 1);
    m_history.append(place);
    constexpr qsizetype MaxHistory = 100;
    if (m_history.size() > MaxHistory)
        m_history.removeFirst();
    m_historyIndex = m_history.size() - 1;
}

void FilePanel::goBack()
{
    if (!canGoBack())
        return;
    m_historyTarget = m_historyIndex - 1;
    const Place &place = m_history[m_historyTarget];
    m_model->openAt(place.destination, place.path, {}, place.current);
}

void FilePanel::goForward()
{
    if (!canGoForward())
        return;
    m_historyTarget = m_historyIndex + 1;
    const Place &place = m_history[m_historyTarget];
    m_model->openAt(place.destination, place.path, {}, place.current);
}

void FilePanel::goToParent()
{
    m_model->openParent();
}

void FilePanel::sortBy(DirectoryModel::SortKey key)
{
    using SortKey = DirectoryModel::SortKey;
    const bool descending = key == m_model->sortKey()
                                ? !m_model->isSortDescending()
                                : key == SortKey::Modified || key == SortKey::Size;
    m_model->setSort(key, descending);
    updateSortIndicator();
    const QModelIndex current = m_view->currentIndex();
    if (current.isValid())
        m_view->scrollTo(current);
}

void FilePanel::updateSortIndicator()
{
    using SortKey = DirectoryModel::SortKey;
    const SortKey key = m_model->sortKey();
    const int column = key == SortKey::Size       ? DirectoryModel::SizeColumn
                       : key == SortKey::Modified ? DirectoryModel::ModifiedColumn
                                                  : DirectoryModel::NameColumn;
    // Qt draws "ascending" as an arrow up on some systems and down on others;
    // what matters is that the arrow turns when the order does.
    m_view->horizontalHeader()->setSortIndicator(
        column, m_model->isSortDescending() ? Qt::DescendingOrder : Qt::AscendingOrder);
}

void FilePanel::setShowHidden(bool show)
{
    if (m_model->showsHidden() == show)
        return;
    m_model->setShowHidden(show);
    refresh();
}

void FilePanel::startQuickSearch()
{
    m_searchEdit->clear();
    m_searchFound = true;
    updateSearchColors();
    m_searchEdit->show();
    m_searchEdit->setFocus();
}

void FilePanel::endQuickSearch()
{
    m_searchEdit->hide();
    m_searchEdit->clear();
}

bool FilePanel::findMatch(int start, int step)
{
    const QString text = m_searchEdit->text();
    const int rows = m_model->rowCount();
    if (text.isEmpty() || rows == 0)
        return false;
    for (int i = 0; i < rows; ++i) {
        const int row = ((start + i * step) % rows + rows) % rows;
        const QModelIndex index = m_model->index(row, DirectoryModel::NameColumn);
        if (index.data(DirectoryModel::IsParentRole).toBool())
            continue;
        if (index.data(DirectoryModel::NameRole).toString().startsWith(text, Qt::CaseInsensitive)) {
            m_view->setCurrentIndex(index);
            m_view->scrollTo(index);
            return true;
        }
    }
    return false;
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

void FilePanel::setCurrent(bool current)
{
    m_current = current;
    updatePathColors();
}

void FilePanel::setFocused(bool focused)
{
    if (m_delegate->isFocused() == focused)
        return;
    m_delegate->setFocused(focused);
    m_view->viewport()->update();
}

void FilePanel::applyTheme()
{
    // The panel's background goes under the list and the status line.
    const ThemeManager *themes = ThemeManager::instance();
    QPalette colors = themes->theme().palette();
    colors.setColor(QPalette::Window, themes->color(ThemeColor::PanelBackground));
    setPalette(colors);
    setAutoFillBackground(true);
    m_view->setPalette(colors);
    m_userBadge->setStyleSheet(rootBadgeStyle());
    updatePathColors();
    updateSearchColors();
    updateStatus();
    m_view->horizontalHeader()->viewport()->update();
    m_view->viewport()->update();
}

void FilePanel::updatePathColors()
{
    const ThemeManager *themes = ThemeManager::instance();
    const bool active = m_current || m_pathEdit->hasFocus();
    const bool root = m_model->isLend();
    QPalette colors = themes->theme().palette();
    colors.setColor(QPalette::Base, themes->color(active && root ? ThemeColor::RootPathBarBackground
                                                  : active ? ThemeColor::PathBarActiveBackground
                                                           : ThemeColor::PathBarBackground));
    colors.setColor(QPalette::Text, themes->color(active ? ThemeColor::PathBarActiveText
                                                         : ThemeColor::PathBarText));
    m_pathEdit->setPalette(colors);
    m_pathEdit->setHostColor(themes->color(root     ? ThemeColor::RootText
                                           : active ? ThemeColor::PathBarActiveHost
                                                    : ThemeColor::PathBarHost));
}

void FilePanel::updateSearchColors()
{
    const ThemeManager *themes = ThemeManager::instance();
    QPalette colors = themes->theme().palette();
    if (!m_searchFound)
        colors.setColor(QPalette::Text, themes->color(ThemeColor::ErrorText));
    m_searchEdit->setPalette(colors);
}

void FilePanel::editPath()
{
    m_pathEdit->setFocus(Qt::ShortcutFocusReason);
}

bool FilePanel::parseLocation(const QString &text, QString *destination, QString *path)
{
    const QString input = text.trimmed();
    destination->clear();
    path->clear();
    if (input.isEmpty())
        return false;

    if (input.startsWith(QLatin1String("ssh://")) || input.startsWith(QLatin1String("sftp://"))) {
        const QUrl url(input);
        if (!url.isValid() || url.host().isEmpty())
            return false;
        QString server = url.host();
        if (server.contains(u':'))
            server = u'[' + server + u']';
        if (!url.userName().isEmpty())
            server = url.userName() + u'@' + server;
        if (url.port() > 0)
            server += u':' + QString::number(url.port());
        *destination = server;
        *path = url.path();
        return true;
    }

    // user@host:path or host:path (scp style). A single letter before the
    // colon is a Windows drive.
    static const QRegularExpression scp(QStringLiteral(R"(^((?:[^@/\\:]+@)?[^@/\\:]{2,}):(.*)$)"));
    if (const auto match = scp.match(input); match.hasMatch()) {
        *destination = match.captured(1);
        *path = match.captured(2);
        return true;
    }

    *path = input == u'~' || input.startsWith(QLatin1String("~/"))
                ? QDir::homePath() + input.mid(1)
                : QDir::fromNativeSeparators(input);
    return true;
}

bool FilePanel::openLocation(const QString &text)
{
    QString destination, path;
    if (!parseLocation(text, &destination, &path))
        return false;
    m_model->openAt(destination, path);
    return true;
}

void FilePanel::goToLocalDisk()
{
    if (!m_model->isLocal())
        m_model->openAt({}, m_model->lastLocalPath());
}

void FilePanel::updatePath()
{
    m_userBadge->setVisible(m_model->isLend());
    updatePathColors();
    if (m_pathEdit->hasFocus())
        return;
    const QString path = m_model->path();
    m_pathEdit->setText(m_model->isLocal() ? QDir::toNativeSeparators(path)
                                           : m_model->displayPath());
    m_pathEdit->setHostLength(m_model->isLocal() ? 0 : m_pathEdit->text().size() - path.size());
    // A tooltip that looks like HTML is shown as rich text: escape the names.
    m_pathEdit->setToolTip(QStringLiteral("<p style='white-space:pre'>%1</p>")
                               .arg(m_pathEdit->text().toHtmlEscaped()));
    m_pathEdit->setCursorPosition(0);
}

void FilePanel::updateStatus()
{
    const int count = m_model->entryCount();
    m_statusLabel->setToolTip({});
    const bool failed = m_model->state() == DirectoryModel::State::Failed && !m_model->isCounting();
    QPalette colors = m_statusLabel->palette();
    colors.setColor(QPalette::WindowText,
                    ThemeManager::instance()->color(failed ? ThemeColor::ErrorText
                                                    : m_model->markedCount() > 0
                                                        ? ThemeColor::PanelMarkedText
                                                        : ThemeColor::PanelMutedText));
    m_statusLabel->setPalette(colors);
    if (m_model->isCounting()) {
        m_statusLabel->setText(tr("Counting folder sizes… %1 of %2 (Esc stops)")
                                   .arg(m_model->countedFolders())
                                   .arg(m_model->foldersToCount()));
        return;
    }
    switch (m_model->state()) {
    case DirectoryModel::State::Empty:
        m_statusLabel->clear();
        break;
    case DirectoryModel::State::Connecting:
        m_statusLabel->setText(tr("Connecting…"));
        break;
    case DirectoryModel::State::Loading:
        m_statusLabel->setText(tr("Loading… %n item(s)", nullptr, count));
        break;
    case DirectoryModel::State::Loaded:
        if (m_model->markedCount() > 0) {
            m_statusLabel->setText(
                tr("%1 of %n item(s) marked, %2", nullptr, count)
                    .arg(m_model->markedCount())
                    .arg(QLocale().formattedDataSize(qint64(m_model->markedSize()))));
        } else {
            m_statusLabel->setText(tr("%n item(s)", nullptr, count));
        }
        break;
    case DirectoryModel::State::Failed:
        m_statusLabel->setText(tr("Could not open this location"));
        m_statusLabel->setToolTip(m_model->errorString());
        break;
    }
}

void FilePanel::showError()
{
    // One box per panel: a new error replaces the text of an open box.
    if (!m_errorBox) {
        m_errorBox = new QMessageBox(QMessageBox::Warning, tr("Could not open this location"),
                                     tr("Could not open this location."), QMessageBox::Ok, this);
        m_errorBox->setTextFormat(Qt::PlainText);
        m_errorBox->setAttribute(Qt::WA_DeleteOnClose);
    }
    m_errorBox->setInformativeText(m_model->errorString());
    m_errorBox->open();
}

void FilePanel::ensureCurrentRow()
{
    if (!m_view->currentIndex().isValid() && m_model->rowCount() > 0)
        m_view->setCurrentIndex(m_model->index(0, DirectoryModel::NameColumn));
}

} // namespace dirhatch
