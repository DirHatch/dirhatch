// SPDX-License-Identifier: MPL-2.0

#include "mainwindow.h"

#include "connectionmanager.h"
#include "directorymodel.h"
#include "filepanel.h"
#include "themedwidgets.h"
#include "themeimport.h"
#include "thememanager.h"
#include "updatechecker.h"
#include "updatedialog.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QStatusBar>
#include <QStyleFactory>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>

#include <utility>

namespace dirhatch {

namespace {

QString askBeforeClosingKey()
{
    return QStringLiteral("window/askBeforeClosing");
}

} // namespace

MainWindow::MainWindow(CoreClient *core, const QList<Workspace::Locations> &tabs, int current)
    : m_core(core)
    , m_tabs(new QTabWidget(this))
{
    setUp();
    for (const Workspace::Locations &start : tabs)
        addWorkspace(start, -1);
    if (tabs.isEmpty())
        addWorkspace({}, -1);
    m_tabs->setCurrentIndex(qBound(0, current, m_tabs->count() - 1));
    onCurrentChanged();
}

MainWindow::MainWindow(CoreClient *core, Workspace *tab)
    : m_core(core)
    , m_tabs(new QTabWidget(this))
{
    setUp();
    insertWorkspace(tab, -1);
    onCurrentChanged();
}

void MainWindow::setUp()
{
    setWindowTitle(tr("DirHatch"));
    m_tabs->setDocumentMode(true);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_tabs->setTabBarAutoHide(true);
    m_tabs->setUsesScrollButtons(true);
    // Titles are cut in updateTab(); tabs that still do not fit scroll.
    m_tabs->setElideMode(Qt::ElideNone);
    QTabBar *bar = m_tabs->tabBar();
    bar->setExpanding(false);
    // Clicking a tab leaves the keyboard in the panels.
    bar->setFocusPolicy(Qt::NoFocus);
    // The window owns the style: it must live longer than the tab bar.
    auto *style = new TabBarStyle(QStyleFactory::create(QApplication::style()->name()));
    style->setParent(this);
    bar->setStyle(style);
    // For the line beside the tabs.
    m_tabs->setStyle(style);
    bar->installEventFilter(this);
    setCentralWidget(m_tabs);
    createMenus();
    applyTheme();
    connect(ThemeManager::instance(), &ThemeManager::changed, this, &MainWindow::applyTheme);
    connect(ThemeManager::instance(), &ThemeManager::problemsChanged, this,
            &MainWindow::showThemeProblem);

    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &MainWindow::closeTab);
    // The menus' commands depend on where the keyboard is.
    connect(qApp, &QApplication::focusChanged, this, &MainWindow::updateActions);
    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::onCurrentChanged);
    // A dialog that opens, or another app, ends dragging a tab out: the
    // mouse release would not reach the tab bar.
    connect(qApp, &QGuiApplication::focusWindowChanged, this, [this](QWindow *focus) {
        if (m_dragOut && focus != windowHandle())
            finishTabDrag({}, true);
    });
}

MainWindow::~MainWindow()
{
    // The tabs are deleted after this part of the window: no more signals.
    disconnect(qApp, nullptr, this, nullptr);
    m_tabs->disconnect(this);
    for (int i = 0; i < m_tabs->count(); ++i)
        workspace(i)->disconnect(this);
}

Workspace *MainWindow::currentWorkspace() const
{
    return qobject_cast<Workspace *>(m_tabs->currentWidget());
}

Workspace *MainWindow::workspace(int index) const
{
    return qobject_cast<Workspace *>(m_tabs->widget(index));
}

int MainWindow::workspaceCount() const
{
    return m_tabs->count();
}

Workspace *MainWindow::addWorkspace(const Workspace::Locations &start, int index)
{
    auto *workspace = new Workspace(m_core, start);
    insertWorkspace(workspace, index);
    return workspace;
}

void MainWindow::insertWorkspace(Workspace *workspace, int index)
{
    connect(workspace, &Workspace::titleChanged, this, [this, workspace] { updateTab(workspace); });
    for (const auto signal : {&Workspace::editorChanged, &Workspace::modeChanged}) {
        connect(workspace, signal, this, [this, workspace] {
            if (workspace == currentWorkspace())
                updateActions();
        });
    }
    connect(workspace, &Workspace::readyToClose, this, [this, workspace] {
        if (m_closing)
            close();
        else
            removeWorkspace(workspace);
    });
    connect(workspace, &Workspace::closeCancelled, this, [this] { m_closing = false; });
    index = m_tabs->insertTab(index, workspace, QString());
    // The close button does not take the tab bar's style.
    if (QWidget *button = m_tabs->tabBar()->tabButton(index, QTabBar::RightSide))
        button->setStyle(m_tabs->tabBar()->style());
    updateTab(workspace);
    updateActions();
}

void MainWindow::takeWorkspace(Workspace *workspace)
{
    workspace->disconnect(this);
    m_tabs->removeTab(m_tabs->indexOf(workspace));
    updateActions();
}

void MainWindow::removeWorkspace(Workspace *workspace)
{
    if (m_tabs->count() == 1) {
        close();
        return;
    }
    takeWorkspace(workspace);
    workspace->deleteLater();
}

Workspace *MainWindow::newTab()
{
    Workspace *workspace = addWorkspace({}, -1);
    m_tabs->setCurrentWidget(workspace);
    return workspace;
}

Workspace *MainWindow::newTabWithCurrentPanels()
{
    Workspace *workspace =
        addWorkspace(currentWorkspace()->locations(), m_tabs->currentIndex() + 1);
    m_tabs->setCurrentWidget(workspace);
    return workspace;
}

MainWindow *MainWindow::newWindow()
{
    return openWindow({}, 0);
}

MainWindow *MainWindow::newWindowWithCurrentTabs()
{
    QList<Workspace::Locations> tabs;
    for (int i = 0; i < m_tabs->count(); ++i)
        tabs.append(workspace(i)->locations());
    return openWindow(tabs, m_tabs->currentIndex());
}

MainWindow *MainWindow::openWindow(const QList<Workspace::Locations> &tabs, int current)
{
    return showNewWindow(new MainWindow(m_core, tabs, current));
}

MainWindow *MainWindow::showNewWindow(MainWindow *window)
{
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->resize(size());
    window->move(pos() + QPoint(30, 30));
    window->show();
    window->raise();
    window->activateWindow();
    return window;
}

void MainWindow::closeTab(int index)
{
    Workspace *workspace = this->workspace(index);
    if (!workspace || !confirmClose(workspace))
        return;
    if (m_tabs->count() == 1) {
        close();
        return;
    }
    if (workspace->prepareClose())
        removeWorkspace(workspace);
    else
        m_tabs->setCurrentWidget(workspace); // its editor asks to save
}

void MainWindow::closeWindow()
{
    if (confirmClose(nullptr))
        close();
}

void MainWindow::showPreviousTab()
{
    showTab(-1);
}

void MainWindow::showNextTab()
{
    showTab(1);
}

void MainWindow::showTab(int step)
{
    const int count = m_tabs->count();
    if (count > 1)
        m_tabs->setCurrentIndex((m_tabs->currentIndex() + step + count) % count);
}

MainWindow *MainWindow::moveTabToNewWindow(Workspace *tab)
{
    if (m_tabs->count() < 2 || m_tabs->indexOf(tab) < 0)
        return nullptr;
    takeWorkspace(tab);
    return showNewWindow(new MainWindow(m_core, tab));
}

void MainWindow::moveTab(Workspace *tab, MainWindow *target, int index)
{
    if (!target || target == this || m_tabs->indexOf(tab) < 0)
        return;
    takeWorkspace(tab);
    target->insertWorkspace(tab, index);
    target->m_tabs->setCurrentWidget(tab);
    target->raise();
    target->activateWindow();
    if (m_tabs->count() == 0)
        close();
}

void MainWindow::dropTab(Workspace *tab, const QPoint &globalPos)
{
    QWidget *under = QApplication::topLevelAt(globalPos);
    if (!under) {
        // Outside the app's windows: the new window's tab bar is there.
        if (MainWindow *window = moveTabToNewWindow(tab))
            window->move(globalPos - QPoint(window->width() / 4, 10));
        return;
    }
    auto *target = qobject_cast<MainWindow *>(under);
    if (!target || target == this)
        return;
    QTabBar *bar = target->m_tabs->tabBar();
    const QPoint at = bar->mapFromGlobal(globalPos);
    int index = bar->isVisible() && bar->rect().contains(at) ? bar->tabAt(at) : -1;
    if (index >= 0 && at.x() > bar->tabRect(index).center().x())
        ++index;
    moveTab(tab, target, index);
}

bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_tabs->tabBar() && !m_endingBarDrag) {
        switch (event->type()) {
        case QEvent::MouseButtonPress:
        case QEvent::MouseMove:
        case QEvent::MouseButtonRelease:
            if (dragTab(static_cast<QMouseEvent *>(event)))
                return true;
            break;
        case QEvent::ShortcutOverride:
            // No shortcuts while a tab is dragged out: their dialogs would
            // keep the mouse release from the tab bar.
            if (m_dragOut) {
                event->accept();
                return true;
            }
            break;
        case QEvent::KeyPress:
            // The tab bar has the keyboard while a tab is dragged out.
            if (m_dragOut) {
                if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape)
                    finishTabDrag({}, true);
                return true;
            }
            break;
        default:
            break;
        }
    }
    return QMainWindow::eventFilter(watched, event);
}

bool MainWindow::dragTab(QMouseEvent *event)
{
    QTabBar *bar = m_tabs->tabBar();
    const QPoint pos = event->position().toPoint();
    switch (event->type()) {
    case QEvent::MouseButtonPress:
        if (m_dragOut)
            finishTabDrag({}, true);
        m_draggedTab = event->button() == Qt::LeftButton ? workspace(bar->tabAt(pos)) : nullptr;
        return false;
    case QEvent::MouseMove:
        if (!(event->buttons() & Qt::LeftButton)) {
            // The release went elsewhere.
            if (m_dragOut)
                finishTabDrag({}, true);
            return false;
        }
        if (!m_draggedTab)
            return false;
        if (!m_dragOut) {
            // The tab leaves the bar once the mouse is a bar's height away.
            const int margin = bar->height();
            if (bar->rect().adjusted(-margin, -margin, margin, margin).contains(pos))
                return false;
            m_dragOut = true;
            // QTabBar stops moving the tab within the bar.
            QMouseEvent release(QEvent::MouseButtonRelease, event->position(),
                                event->globalPosition(), Qt::LeftButton, Qt::NoButton,
                                event->modifiers());
            m_endingBarDrag = true;
            QCoreApplication::sendEvent(bar, &release);
            m_endingBarDrag = false;
            m_dragPreview = std::make_unique<QLabel>();
            m_dragPreview->setWindowFlags(Qt::ToolTip | Qt::FramelessWindowHint);
            m_dragPreview->setAttribute(Qt::WA_TransparentForMouseEvents);
            m_dragPreview->setAttribute(Qt::WA_ShowWithoutActivating);
            m_dragPreview->setTextFormat(Qt::PlainText);
            m_dragPreview->setText(m_draggedTab->title());
            m_dragPreview->setFrameShape(QFrame::StyledPanel);
            m_dragPreview->setAutoFillBackground(true);
            m_dragPreview->setMargin(6);
            m_dragPreview->setWindowOpacity(0.9);
            m_dragPreview->adjustSize();
            m_dragPreview->show();
            // For Esc.
            bar->grabKeyboard();
        }
        m_dragPreview->move(event->globalPosition().toPoint() -
                            QPoint(m_dragPreview->width() / 2, m_dragPreview->height() / 2));
        return true;
    case QEvent::MouseButtonRelease:
        if (!m_dragOut) {
            m_draggedTab = nullptr;
            return false;
        }
        if (event->button() == Qt::LeftButton)
            finishTabDrag(event->globalPosition().toPoint(), false);
        return true;
    default:
        return false;
    }
}

void MainWindow::finishTabDrag(const QPoint &globalPos, bool cancelled)
{
    const QPointer<Workspace> tab = std::exchange(m_draggedTab, nullptr);
    m_dragOut = false;
    // Before dropping: the preview is a window under the mouse too.
    m_dragPreview.reset();
    m_tabs->tabBar()->releaseKeyboard();
    if (!cancelled && tab)
        dropTab(tab, globalPos);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (event->spontaneous() && !confirmClose(nullptr)) {
        event->ignore();
        return;
    }
    for (int i = 0; i < m_tabs->count(); ++i) {
        Workspace *workspace = this->workspace(i);
        if (!workspace->prepareClose()) {
            // Its editor asks to save; readyToClose() closes again.
            m_closing = true;
            m_tabs->setCurrentWidget(workspace);
            event->ignore();
            return;
        }
    }
    m_closing = false;
    QMainWindow::closeEvent(event);
}

bool MainWindow::confirmClose(Workspace *tab)
{
    if (!asksBeforeClosing())
        return true;
    qsizetype copies = 0;
    for (int i = 0; i < m_tabs->count(); ++i) {
        if (!tab || workspace(i) == tab)
            copies += workspace(i)->copyJobs().size();
    }
    QString info = tab || m_tabs->count() == 1
                       ? tr("Its terminals close.")
                       : tr("Its %n tabs close, with their terminals.", nullptr, m_tabs->count());
    if (copies > 0)
        info += u' ' + tr("Copies that still run stop.");

    // While the question is open, a tab whose editor was saving can close,
    // and so can this window: the box goes with it.
    const QPointer<Workspace> asked = tab;
    const QPointer<QMessageBox> box = new QMessageBox(
        QMessageBox::Question, tab ? tr("Close Tab") : tr("Close Window"),
        tab ? tr("Close the tab “%1”?").arg(tab->title()) : tr("Close this window?"),
        QMessageBox::NoButton, this);
    // Folder names are not rich text.
    box->setTextFormat(Qt::PlainText);
    box->setInformativeText(info);
    box->setOptions(QMessageBox::Option::DontUseNativeDialog);
    QPushButton *yes =
        box->addButton(tab ? tr("Close Tab") : tr("Close Window"), QMessageBox::AcceptRole);
    box->addButton(QMessageBox::Cancel);
    box->setDefaultButton(yes);
    box->setEscapeButton(QMessageBox::Cancel);
    auto *dontAsk = new QCheckBox(tr("Don't ask again"), box);
    box->setCheckBox(dontAsk);
    box->exec();
    if (!box)
        return false;
    const bool accepted = box->clickedButton() == yes && (!tab || asked);
    if (accepted && dontAsk->isChecked())
        setAsksBeforeClosing(false);
    delete box;
    return accepted;
}

bool MainWindow::asksBeforeClosing()
{
    return QSettings().value(askBeforeClosingKey(), true).toBool();
}

void MainWindow::setAsksBeforeClosing(bool ask)
{
    QSettings().setValue(askBeforeClosingKey(), ask);
}

void MainWindow::updateTab(Workspace *workspace)
{
    const int index = m_tabs->indexOf(workspace);
    if (index < 0)
        return;
    QTabBar *bar = m_tabs->tabBar();
    const QFontMetrics metrics(bar->font());
    // Cut in the middle: user@host at the start, the folder at the end.
    QString title =
        metrics.elidedText(workspace->title(), Qt::ElideMiddle, metrics.averageCharWidth() * 30);
    // A tab's text uses & for keyboard shortcuts.
    m_tabs->setTabText(index, title.replace(u'&', QStringLiteral("&&")));
    m_tabs->setTabToolTip(index, workspace->description());
    bar->setTabTextColor(index, workspace->runsAsRoot()
                                    ? ThemeManager::instance()->color(ThemeColor::RootText)
                                    : QColor());
}

void MainWindow::applyTheme()
{
    setPalette(ThemeManager::instance()->theme().palette());
    for (int i = 0; i < m_tabs->count(); ++i)
        updateTab(workspace(i));
    m_tabs->update();
    m_tabs->tabBar()->update();
}

void MainWindow::fillThemeMenu(QMenu *menu)
{
    ThemeManager *themes = ThemeManager::instance();
    menu->clear();
    qDeleteAll(menu->findChildren<QActionGroup *>(Qt::FindDirectChildrenOnly));
    qDeleteAll(menu->findChildren<QMenu *>(Qt::FindDirectChildrenOnly));

    using Mode = ThemeManager::Mode;
    auto *modes = new QActionGroup(menu);
    for (const auto &[mode, text] :
         {std::pair(Mode::MatchSystem, tr("&Match System")), std::pair(Mode::Light, tr("&Light")),
          std::pair(Mode::Dark, tr("&Dark"))}) {
        QAction *action = modes->addAction(text);
        action->setCheckable(true);
        action->setChecked(themes->mode() == mode);
        connect(action, &QAction::triggered, themes, [themes, mode] { themes->setMode(mode); });
    }
    menu->addActions(modes->actions());
    menu->addSeparator();

    for (const bool dark : {false, true}) {
        auto *choices = new QMenu(dark ? tr("Da&rk Theme") : tr("L&ight Theme"), menu);
        menu->addMenu(choices);
        auto *group = new QActionGroup(choices);
        for (const Theme &theme : themes->themes(dark)) {
            // & marks a keyboard shortcut in menus.
            QAction *action =
                group->addAction(QString(theme.name).replace(u'&', QStringLiteral("&&")));
            action->setCheckable(true);
            action->setChecked(themes->chosen(dark) == theme.id);
            connect(action, &QAction::triggered, themes,
                    [themes, dark, id = theme.id] { themes->choose(dark, id); });
        }
        choices->addActions(group->actions());
    }
    menu->addSeparator();

    connect(menu->addAction(tr("D&uplicate Current Theme…")), &QAction::triggered, this,
            &MainWindow::duplicateTheme);
    auto *import = new QMenu(tr("&Import Theme"), menu);
    menu->addMenu(import);
    bool fileManagers = false;
    import->addSection(tr("Terminals"));
    for (const ThemeSourceInfo &source : themeSources()) {
        if (source.fileManager && !fileManagers) {
            fileManagers = true;
            import->addSection(tr("File Managers"));
        }
        connect(import->addAction(tr("%1…").arg(source.name)), &QAction::triggered, this,
                [this, source] { openThemeOf(source); });
    }
    connect(menu->addAction(tr("&Show Themes Folder")), &QAction::triggered, this,
            [this] { showThemesFolder({}); });
    if (!themes->problems().isEmpty()) {
        connect(menu->addAction(tr("Theme &Problems…")), &QAction::triggered, this, [this] {
            auto *box =
                new QMessageBox(QMessageBox::Warning, tr("Theme Problems"),
                                tr("Some theme files have mistakes."), QMessageBox::Ok, this);
            box->setTextFormat(Qt::PlainText);
            box->setInformativeText(ThemeManager::instance()->problems().join(u'\n'));
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
        });
    }
}

void MainWindow::duplicateTheme()
{
    ThemeManager *themes = ThemeManager::instance();
    bool ok = false;
    const QString name =
        QInputDialog::getText(this, tr("Duplicate Theme"), tr("Name of the new theme:"),
                              QLineEdit::Normal, tr("My %1").arg(themes->theme().name), &ok);
    if (!ok || name.trimmed().isEmpty())
        return;
    QString error;
    const QString fileName = themes->duplicate(name, &error);
    if (fileName.isEmpty()) {
        QMessageBox::warning(this, tr("Duplicate Theme"), error);
        return;
    }
    showThemesFolder(fileName);
}

void MainWindow::openThemeOf(const ThemeSourceInfo &source)
{
    QString folder = QDir::homePath();
    for (const QString &candidate : source.folders) {
        if (QFileInfo(candidate).isDir()) {
            folder = candidate;
            break;
        }
    }
    QString filter = tr("All files (*)");
    if (!source.pattern.isEmpty())
        filter.prepend(QStringLiteral("%1 (%2);;").arg(source.name, source.pattern));
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Import a Theme from %1").arg(source.name), folder, filter);
    if (!path.isEmpty())
        importTheme(source, path);
}

void MainWindow::importTheme(const ThemeSourceInfo &source, const QString &path)
{
    // Settings files and exports of the Windows registry can be large.
    constexpr qint64 MaxFileSize = 8 * 1024 * 1024;
    const QString title = tr("Import Theme");
    const QFileInfo info(path);
    QFile file(path);
    QString error;
    QList<Theme> found;
    if (!file.open(QIODevice::ReadOnly))
        error = file.errorString();
    else if (file.size() > MaxFileSize)
        error = tr("The file is too large for a theme.");
    else
        found =
            importThemes(source.source, file.read(MaxFileSize), info.completeBaseName(), &error);
    if (found.isEmpty()) {
        QMessageBox::warning(this, title,
                             tr("Could not import a %1 theme from %2.\n%3")
                                 .arg(source.name, info.fileName(), error));
        return;
    }
    Theme theme = found.first();
    if (found.size() > 1) {
        QStringList names;
        for (const Theme &candidate : std::as_const(found))
            names.append(candidate.name);
        bool ok = false;
        const QString name = QInputDialog::getItem(
            this, title, tr("The file has several themes. Import:"), names, 0, false, &ok);
        if (!ok)
            return;
        theme = found.at(std::max<qsizetype>(names.indexOf(name), 0));
    }
    ThemeManager *themes = ThemeManager::instance();
    if (themes->add(theme, &error).isEmpty()) {
        QMessageBox::warning(this, title, error);
        return;
    }
    QString message = tr("Imported the theme %1.").arg(theme.name);
    if (themes->theme().dark != theme.dark) {
        message += u' ' + (theme.dark ? tr("To see it, choose View > Theme > Dark.")
                                      : tr("To see it, choose View > Theme > Light."));
    }
    currentWorkspace()->statusBar()->showMessage(message, 15000);
}

void MainWindow::showThemesFolder(const QString &fileName)
{
    ThemeManager *themes = ThemeManager::instance();
    if (!themes->createThemesFolder()) {
        QMessageBox::warning(this, tr("Themes Folder"),
                             tr("Could not create the folder %1.")
                                 .arg(QDir::toNativeSeparators(themes->themesFolder())));
        return;
    }
    Workspace *workspace = currentWorkspace();
    // The editor covers the panels.
    if (workspace->editorView())
        workspace = newTab();
    FilePanel *panel = workspace->activePanel();
    panel->model()->openAt({}, themes->themesFolder(), {}, fileName);
    if (!fileName.isEmpty()) {
        workspace->statusBar()->showMessage(
            tr("Press F4 to edit %1. The window changes when you save.").arg(fileName), 15000);
    }
}

void MainWindow::showThemeProblem()
{
    const QStringList problems = ThemeManager::instance()->problems();
    if (problems.isEmpty())
        currentWorkspace()->statusBar()->clearMessage();
    else
        currentWorkspace()->statusBar()->showMessage(problems.first(), 15000);
}

void MainWindow::checkForUpdates()
{
    if (m_checkingForUpdates)
        return;
    m_checkingForUpdates = true;
    Workspace *tab = currentWorkspace();
    const QString checking = tr("Checking for updates…");
    tab->statusBar()->showMessage(checking, 20000);
    UpdateChecker::instance()->checkNow([window = QPointer(this), tab = QPointer(tab),
                                         checking](const UpdateChecker::Result &result) {
        // Not a message that came meanwhile, such as a failed copy.
        if (tab && tab->statusBar()->currentMessage() == checking)
            tab->statusBar()->clearMessage();
        if (!window)
            return;
        window->m_checkingForUpdates = false;
        if (result.update) {
            UpdateDialog::present(*result.update, window, true);
            return;
        }
        const bool failed = !result.error.isEmpty();
        auto *box = new QMessageBox(failed ? QMessageBox::Warning : QMessageBox::Information,
                                    tr("Software Update"),
                                    failed ? tr("Could not check for updates.")
                                           : tr("You have the latest version of DirHatch."),
                                    QMessageBox::Ok, window);
        box->setTextFormat(Qt::PlainText);
        box->setInformativeText(
            failed ? result.error : tr("Version %1").arg(QCoreApplication::applicationVersion()));
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
    });
}

void MainWindow::announceUpdate()
{
    const std::optional<Update> &update = UpdateChecker::instance()->available();
    // A question is open, and the user could not use the dialog. The status
    // bar tells about the update too.
    if (!update || QApplication::activeModalWidget())
        return;
    auto *window = qobject_cast<MainWindow *>(QApplication::activeWindow());
    for (QWidget *widget : QApplication::topLevelWidgets()) {
        if (window)
            break;
        if (widget->isVisible() && !widget->isMinimized())
            window = qobject_cast<MainWindow *>(widget);
    }
    if (window)
        UpdateDialog::present(*update, window, false);
}

void MainWindow::onCurrentChanged()
{
    updateActions();
    if (Workspace *workspace = currentWorkspace())
        workspace->restoreFocus();
}

} // namespace dirhatch
