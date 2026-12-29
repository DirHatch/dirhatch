// SPDX-License-Identifier: MPL-2.0

#include "workspace.h"

#include "commandline.h"
#include "connectionmanager.h"
#include "copydialogs.h"
#include "coreclient.h"
#include "directorymodel.h"
#include "editorview.h"
#include "fileclipboard.h"
#include "filepanel.h"
#include "keys.h"
#include "propertiesdialog.h"
#include "shellquote.h"
#include "terminalsession.h"
#include "terminalwidget.h"
#include "themedwidgets.h"
#include "thememanager.h"
#include "updatechecker.h"
#include "updatedialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QMimeData>
#include <QProcess>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTableView>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include <functional>
#include <memory>
#include <utility>

namespace dirhatch {

namespace {

// The user DirHatch runs as.
QString localUser()
{
    static const QString name = [] {
        QString user = qEnvironmentVariable("USER");
        if (user.isEmpty())
            user = qEnvironmentVariable("USERNAME");
        return user.isEmpty() ? QDir::home().dirName() : user;
    }();
    return name;
}

QString showHiddenKey()
{
    return QStringLiteral("panels/showHidden");
}

QString markFoldersKey()
{
    return QStringLiteral("panels/markFolders");
}

// The last mask typed for marking, for all tabs.
QString &lastMask()
{
    static QString mask = QStringLiteral("*");
    return mask;
}

// name, or "name (2).ext", "name (3).ext", ... if taken is true for it.
QString freeName(const QString &name, bool folder,
                 const std::function<bool(const QString &)> &taken)
{
    const qsizetype dot = folder ? -1 : name.lastIndexOf(u'.');
    const QString base = dot > 0 ? name.left(dot) : name;
    const QString extension = dot > 0 ? name.mid(dot) : QString();
    QString candidate = name;
    for (int n = 2; taken(candidate); ++n)
        candidate = QStringLiteral("%1 (%2)%3").arg(base).arg(n).arg(extension);
    return candidate;
}

} // namespace

Workspace::Workspace(CoreClient *core, const Locations &start, QWidget *parent)
    : QWidget(parent)
    , m_core(core)
    , m_connections(new ConnectionManager(core, this))
    , m_pages(new QStackedWidget(this))
    , m_statusBar(new ThemedStatusBar(this))
    , m_updateButton(new QPushButton(this))
    , m_start(start)
    , m_promptHandler(std::make_unique<DialogPromptHandler>(this))
    , m_left(new FilePanel(core, m_connections, this))
    , m_right(new FilePanel(core, m_connections, this))
    , m_terminals(new QStackedWidget(this))
    , m_terminalArea(new QWidget(this))
    , m_fullButton(new QToolButton(m_terminalArea))
    , m_panelsArea(new ThemedSplitter(Qt::Horizontal, this))
    , m_commandLine(new CommandLine(this))
    , m_runTimer(new QTimer(this))
    , m_lastPanel(m_left)
    , m_coreStatus(new QLabel(this))
    , m_restartCore(new QPushButton(tr("Restart core"), this))
    , m_syncStatus(new QLabel(this))
    , m_enableSync(new QPushButton(tr("Turn on panel sync in this shell"), this))
    , m_syncWaitTimer(new QTimer(this))
{
    m_connections->setPromptHandler(m_promptHandler.get());

    m_panelsArea->setChildrenCollapsible(false);
    m_panelsArea->addWidget(m_left);
    m_panelsArea->addWidget(m_right);

    // The button sits over the terminal's top right corner.
    m_fullButton->setFocusPolicy(Qt::NoFocus);
    m_fullButton->setAutoRaise(true);
    connect(m_fullButton, &QToolButton::clicked, this, [this] {
        m_autoShown = false;
        setTerminalFull(!m_terminalFull);
    });
    auto *terminalLayout = new QGridLayout(m_terminalArea);
    terminalLayout->setContentsMargins(0, 0, 0, 0);
    terminalLayout->addWidget(m_terminals, 0, 0);
    terminalLayout->addWidget(m_fullButton, 0, 0, Qt::AlignTop | Qt::AlignRight);
    m_fullButton->raise();

    auto *main = new ThemedSplitter(Qt::Vertical, this);
    main->setChildrenCollapsible(false);
    main->addWidget(m_panelsArea);
    main->addWidget(m_terminalArea);
    m_terminalSession = sessionFor({});
    m_terminals->setCurrentWidget(m_terminalSession->widget());
    main->setStretchFactor(0, 3);
    main->setStretchFactor(1, 2);
    auto *central = new QWidget(this);
    auto *centralLayout = new QVBoxLayout(central);
    centralLayout->setContentsMargins(0, 0, 0, 0);
    centralLayout->setSpacing(0);
    centralLayout->addWidget(main, 1);
    centralLayout->addWidget(m_commandLine);
    m_pages->addWidget(central);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_pages, 1);
    layout->addWidget(m_statusBar);

    // Panels mode: keys typed in a panel may belong to the command line.
    m_left->view()->installEventFilter(this);
    m_right->view()->installEventFilter(this);
    m_runTimer->setSingleShot(true);
    m_runTimer->setInterval(1000);
    connect(m_runTimer, &QTimer::timeout, this, [this] {
        if (m_mode == Mode::Panels && m_terminalSession->isCommandRunning()) {
            setMode(Mode::Terminal);
            m_autoShown = true;
            applyLayout();
        }
    });

    // The active panel is the one used last. When it changes (Tab or a
    // click), the terminal follows it: it shows the shell for the panel's
    // location and changes to the panel's folder.
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *now) {
        FilePanel *panel = now == m_left->view()    ? m_left
                           : now == m_right->view() ? m_right
                                                    : nullptr;
        if (!panel || panel == m_lastPanel)
            return;
        setLastPanel(panel);
        showTerminalFor(panel);
        if (m_terminalSession->destination() == panel->model()->destination())
            m_terminalSession->followPanel(panel->model()->path());
        updatePrompt();
        emit titleChanged();
    });

    for (FilePanel *panel : {m_left, m_right})
        panel->model()->setShowHidden(showsHiddenFiles());
    connect(m_left, &FilePanel::switchPanelRequested, m_right->view(),
            qOverload<>(&QWidget::setFocus));
    connect(m_right, &FilePanel::switchPanelRequested, m_left->view(),
            qOverload<>(&QWidget::setFocus));
    setLastPanel(start.rightActive ? m_right : m_left);
    giveFocus(m_lastPanel->view());

    // Keep keyboard focus in the panels.
    m_restartCore->setFocusPolicy(Qt::NoFocus);

    statusBar()->addWidget(m_coreStatus, 1);
    m_shellUser = new QLabel(this);
    m_shellUser->setObjectName(QStringLiteral("shellUser"));
    // The user name comes from text printed in the terminal.
    m_shellUser->setTextFormat(Qt::PlainText);
    m_shellUser->hide();
    statusBar()->addPermanentWidget(m_shellUser);
    statusBar()->addPermanentWidget(m_syncStatus);
    statusBar()->addPermanentWidget(m_enableSync);
    statusBar()->addPermanentWidget(m_restartCore);
    statusBar()->addPermanentWidget(m_updateButton);
    m_updateButton->setObjectName(QStringLiteral("updateButton"));
    m_updateButton->setFocusPolicy(Qt::NoFocus);
    connect(m_updateButton, &QPushButton::clicked, this, [this] {
        if (const std::optional<Update> update = UpdateChecker::instance()->available())
            UpdateDialog::present(*update, window(), true);
    });
    connect(UpdateChecker::instance(), &UpdateChecker::changed, this,
            &Workspace::showAvailableUpdate);
    showAvailableUpdate();
    // Without this, the status bar is as high as a dialog's buttons on macOS.
    for (QPushButton *button : {m_enableSync, m_restartCore, m_updateButton})
        button->setAttribute(Qt::WA_MacSmallSize);
    m_shellUser->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    // Panel sync: the active panel follows `cd` in the terminal, and the
    // terminal follows the active panel while it waits at an empty prompt.
    m_enableSync->setFocusPolicy(Qt::NoFocus);
    m_enableSync->setToolTip(
        tr("Use this after starting another shell in the terminal, for example with sudo -s. "
           "It types a command that loads the DirHatch hooks into that shell."));
    connect(m_enableSync, &QPushButton::clicked, this, [this] {
        m_terminalSession->enableSyncInShell();
        terminal()->setFocus();
    });
    // Commands usually finish quickly: only say sync is waiting after a moment.
    m_syncWaitTimer->setSingleShot(true);
    m_syncWaitTimer->setInterval(1500);
    connect(m_syncWaitTimer, &QTimer::timeout, this, &Workspace::updateSyncStatus);
    for (FilePanel *panel : {m_left, m_right}) {
        connect(panel->model(), &DirectoryModel::countingFailed, this,
                [this](const QString &message) {
                    statusBar()->showMessage(tr("Counting folder sizes stopped: %1").arg(message),
                                             10000);
                });
        connect(panel->model(), &DirectoryModel::folderOpened, this, [this, panel] {
            if (panel == m_serverPanel)
                m_serverPanel = nullptr;
            onPanelFolderOpened(panel);
            updatePrompt();
            emit titleChanged();
        });
        connect(panel->model(), &DirectoryModel::stateChanged, this, [this, panel] {
            // The panel may be hidden behind the terminal: say why nothing
            // opened.
            if (panel == m_serverPanel &&
                panel->model()->state() == DirectoryModel::State::Failed) {
                m_serverPanel = nullptr;
                statusBar()->showMessage(panel->model()->errorString(), 10000);
            }
        });
    }
    updateSyncStatus();

    connect(m_restartCore, &QPushButton::clicked, m_core, &CoreClient::restart);
    connect(m_core, &CoreClient::stateChanged, this, &Workspace::updateCoreStatus);
    connect(m_core, &CoreClient::stateChanged, this, [this](CoreClient::State state) {
        if (state == CoreClient::State::Ready)
            onCoreReady();
    });
    updateCoreStatus();
    applyTheme();
    connect(ThemeManager::instance(), &ThemeManager::changed, this, &Workspace::applyTheme);
    applyLayout();
    updatePrompt();
    // A new tab while the core runs.
    if (m_core->state() == CoreClient::State::Ready)
        onCoreReady();
}

void Workspace::onCoreReady()
{
    // The old shells are gone: start them again when shown.
    m_startedSessions.clear();
    if (const std::optional<Locations> start = std::exchange(m_start, std::nullopt)) {
        m_left->model()->openAt(start->leftDestination, start->leftPath);
        m_right->model()->openAt(start->rightDestination, start->rightPath);
        // Start the shell in the active panel's folder, which the panel
        // opens later: then it needs no cd.
        const bool local =
            (start->rightActive ? start->rightDestination : start->leftDestination).isEmpty();
        if (local) {
            TerminalSession *session = sessionFor({});
            m_startedSessions.insert(session);
            session->start(start->rightActive ? start->rightPath : start->leftPath);
        }
    } else {
        // After a restart of the core, what was on screen may be out of date.
        m_left->model()->reload();
        m_right->model()->reload();
    }
    showTerminalFor(m_lastPanel);
}

Workspace::Locations Workspace::locations() const
{
    if (m_start)
        return *m_start;
    return Locations{m_left->model()->destination(), m_left->model()->path(),
                     m_right->model()->destination(), m_right->model()->path(),
                     m_lastPanel == m_right};
}

QString Workspace::title() const
{
    const DirectoryModel *model = m_lastPanel->model();
    const QString path = model->path();
    if (path.isEmpty())
        return tr("New Tab");
    QString folder;
    if (model->isLocal()) {
        // Windows paths come with backslashes.
        const QString clean = QDir::fromNativeSeparators(path);
        folder = QDir(clean).isRoot() ? QDir::toNativeSeparators(clean)
                                      : clean.section(u'/', -1, -1, QString::SectionSkipEmpty);
    } else {
        folder = path.section(u'/', -1, -1, QString::SectionSkipEmpty);
        if (folder.isEmpty())
            folder = path;
    }
    QString host = QStringLiteral("local");
    if (!model->isLocal()) {
        // The name the user typed or the ~/.ssh/config alias, without the
        // port: host:2222:folder would be unclear.
        host = model->label().section(u'@', -1);
        if (host.isEmpty())
            host = model->destination().section(u'@', -1);
        host = host.startsWith(u'[') ? host.section(u']', 0, 0) + u']' : host.section(u':', 0, 0);
    }
    const QString user = this->user();
    return (user.isEmpty() ? QString() : user + u'@') + host + u':' + folder;
}

bool Workspace::runsAsRoot() const
{
    bool root = false;
    user(&root);
    return root;
}

QString Workspace::user(bool *root) const
{
    const DirectoryModel *model = m_lastPanel->model();
    const TerminalSession *session = m_terminalSession;
    QString user;
    bool isRoot = false;
    if (session->destination() == model->destination() && session->isRunning() &&
        session->isOtherUser()) {
        // After sudo -s or su in the terminal.
        user = session->user();
        isRoot = session->isRoot();
    } else {
        user = model->isLocal() ? localUser() : model->label().section(u'@', 0, -2);
        isRoot = user == QLatin1String("root");
    }
    if (root)
        *root = isRoot;
    return user;
}

QString Workspace::description() const
{
    QStringList lines;
    for (const FilePanel *panel : {m_left, m_right}) {
        const DirectoryModel *model = panel->model();
        lines.append(model->isLocal() ? QDir::toNativeSeparators(model->path())
                                      : model->displayPath());
    }
    return lines.join(u'\n');
}

void Workspace::restoreFocus()
{
    QWidget *target = m_focusLater ? m_focusLater.data() : focusWidget();
    m_focusLater = nullptr;
    if (!target || !target->isVisibleTo(this)) {
        target = m_editorView               ? m_editorView
                 : m_mode == Mode::Terminal ? static_cast<QWidget *>(terminal())
                                            : m_lastPanel->view();
    }
    target->setFocus(Qt::OtherFocusReason);
}

void Workspace::giveFocus(QWidget *widget, Qt::FocusReason reason)
{
    // A hidden widget in the active window would still take the keyboard,
    // from the tab that is shown: wait until this tab is shown.
    if (!isVisible()) {
        m_focusLater = widget;
        return;
    }
    m_focusLater = nullptr;
    widget->setFocus(reason);
}

TerminalWidget *Workspace::terminal() const
{
    return m_terminalSession->widget();
}

TerminalSession *Workspace::sessionFor(const QString &destination)
{
    if (TerminalSession *session = m_sessions.value(destination))
        return session;
    auto *widget = new TerminalWidget(m_terminals);
    m_terminals->addWidget(widget);
    auto *session = new TerminalSession(m_core, widget, m_connections, destination, this);
    m_sessions.insert(destination, session);

    connect(widget, &TerminalWidget::focusToggleRequested, this, &Workspace::toggleTerminalFocus);
    connect(session, &TerminalSession::directoryChanged, this,
            [this, session](const QString &path) { followTerminal(session, path); });
    connect(session, &TerminalSession::serverRequested, this,
            [this, session](const QString &destination) {
                if (session == m_terminalSession)
                    openServer(destination);
            });
    connect(session, &TerminalSession::shellExited, this,
            [this, session] { onShellExited(session); });
    connect(session, &TerminalSession::commandFinished, this, [this, session] {
        if (session != m_terminalSession)
            return;
        m_runTimer->stop();
        if (m_autoShown)
            setMode(Mode::Panels);
    });
    connect(session, &TerminalSession::userChanged, this, [this, session] {
        if (session != m_terminalSession)
            return;
        updateSyncStatus();
        emit titleChanged();
    });
    connect(session, &TerminalSession::lendMessage, this, [this, session](const QString &message) {
        if (session == m_terminalSession)
            statusBar()->showMessage(message, 15000);
    });
    connect(session, &TerminalSession::syncStateChanged, this, [this, session] {
        if (session != m_terminalSession)
            return;
        if (session->syncState() == TerminalSession::SyncState::Waiting)
            m_syncWaitTimer->start();
        else
            m_syncWaitTimer->stop();
        updateSyncStatus();
    });
    return session;
}

void Workspace::showTerminalFor(FilePanel *panel)
{
    TerminalSession *session = sessionFor(panel->model()->destination());
    if (session != m_terminalSession) {
        const bool hadFocus = terminal()->hasFocus();
        m_terminalSession = session;
        m_terminals->setCurrentWidget(session->widget());
        if (hadFocus)
            session->widget()->setFocus();
        m_syncWaitTimer->stop();
        updateSyncStatus();
        emit titleChanged();
    }
    // Start each shell the first time it is shown; a shell the user exited
    // is started again with Enter.
    if (m_core->state() == CoreClient::State::Ready && !session->isRunning() &&
        !m_startedSessions.contains(session)) {
        m_startedSessions.insert(session);
        session->start(panel->model()->path());
    }
}

void Workspace::toggleTerminalFocus()
{
    if (m_editorView)
        return;
    if (m_mode == Mode::Panels) {
        setMode(Mode::Terminal);
        return;
    }
    m_autoShown = false;
    if (terminal()->hasFocus()) {
        // The panels have to be visible to get the focus.
        if (m_terminalFull)
            setTerminalFull(false);
        m_lastPanel->view()->setFocus(Qt::ShortcutFocusReason);
    } else {
        applyLayout();
        terminal()->setFocus(Qt::ShortcutFocusReason);
    }
}

void Workspace::toggleMode()
{
    if (m_editorView)
        return;
    setMode(m_mode == Mode::Panels ? Mode::Terminal : Mode::Panels);
}

void Workspace::setMode(Mode mode)
{
    m_autoShown = false;
    m_mode = mode;
    applyLayout();
    if (mode == Mode::Terminal)
        giveFocus(terminal(), Qt::ShortcutFocusReason);
    else
        giveFocus(m_lastPanel->view(), Qt::ShortcutFocusReason);
}

void Workspace::setTerminalFull(bool full)
{
    // The user decides now, also while a long command showed the terminal.
    m_autoShown = false;
    m_terminalFull = full;
    applyLayout();
}

void Workspace::applyLayout()
{
    const bool terminalMode = m_mode == Mode::Terminal;
    const bool full = isTerminalFull();
    m_terminalArea->setVisible(terminalMode);
    m_panelsArea->setVisible(!terminalMode || !full);
    m_commandLine->setVisible(!terminalMode);
    m_fullButton->setText(full ? QStringLiteral("⤡") : QStringLiteral("⤢"));
    m_fullButton->setToolTip(full ? tr("Show the panels above the terminal")
                                  : tr("Show the terminal in the whole window"));
    emit modeChanged();
}

bool Workspace::eventFilter(QObject *watched, QEvent *event)
{
    if (watched != m_left->view() && watched != m_right->view())
        return QWidget::eventFilter(watched, event);
    if (event->type() == QEvent::ShortcutOverride) {
        // Keys that edit the command line win over the menus' shortcuts.
        if (m_mode == Mode::Panels && m_commandLine->takesKey(static_cast<QKeyEvent *>(event))) {
            event->accept();
            return true;
        }
    } else if (event->type() == QEvent::KeyPress) {
        auto *key = static_cast<QKeyEvent *>(event);
        // Before the command line: Option+O on macOS types a letter.
        const bool altO = isAltLetter(key, Qt::Key_O);
        if (altO || isAltLetter(key, Qt::Key_I)) {
            openInOtherPanel(watched == m_left->view() ? m_left : m_right, altO);
            return true;
        }
        // The menus' shortcuts for + - * may not match every keyboard (the
        // number pad, or + typed with Shift): the same here.
        const QString text = key->text();
        if ((m_mode == Mode::Terminal || m_commandLine->text().isEmpty()) &&
            !(key->modifiers() & (Qt::ControlModifier | Qt::MetaModifier | Qt::AltModifier)) &&
            (text == u"+" || text == u"-" || text == u"*")) {
            if (text == u"*")
                invertMarks();
            else
                startMarkByMask(text == u"+");
            return true;
        }
        if (m_mode == Mode::Panels)
            return handleCommandLineKey(key);
    }
    return QWidget::eventFilter(watched, event);
}

void Workspace::openInOtherPanel(FilePanel *panel, bool underCursor)
{
    FilePanel *other = panel == m_left ? m_right : m_left;
    DirectoryModel *model = panel->model();
    QString child;
    if (underCursor) {
        const QModelIndex index = panel->view()->currentIndex();
        if (index.data(DirectoryModel::IsParentRole).toBool())
            child = QStringLiteral("..");
        else if (index.data(DirectoryModel::IsDirectoryRole).toBool())
            child = index.data(DirectoryModel::NameRole).toString();
    }
    other->model()->openAt(model->destination(), model->path(), child);
}

bool Workspace::handleCommandLineKey(QKeyEvent *event)
{
    // The menus have these; here for keys their shortcuts may miss (the
    // number pad's Enter).
    const bool enter = event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter;
    if (enter && (event->modifiers() & PhysicalControl)) {
        insertCurrentName(event->modifiers() & Qt::ShiftModifier);
        return true;
    }
    if (event->matches(QKeySequence::Paste)) {
        paste(false);
        return true;
    }
    if (m_commandLine->text().isEmpty()) {
        // Backspace belongs to the command line here: on an empty line it
        // does nothing, so a stray press does not leave the folder.
        if (event->key() == Qt::Key_Backspace)
            return true;
        return !enter && event->key() != Qt::Key_Escape && m_commandLine->handleKey(event);
    }
    if (enter) {
        runCommandLine();
        return true;
    }
    if (event->key() == Qt::Key_Escape) {
        m_commandLine->clear();
        return true;
    }
    return m_commandLine->handleKey(event);
}

void Workspace::runCommandLine()
{
    const QString command = m_commandLine->text().trimmed();
    if (command.isEmpty())
        return;
    showTerminalFor(m_lastPanel);
    TerminalSession *session = m_terminalSession;
    if (!session->isRunning()) {
        m_startedSessions.insert(session);
        session->start(m_lastPanel->model()->path());
    }
    switch (session->runCommand(command)) {
    case TerminalSession::RunResult::Started:
        m_commandLine->clear();
        m_runTimer->start();
        break;
    case TerminalSession::RunResult::Untracked:
        // This shell does not say when the command is done: show it.
        m_commandLine->clear();
        setMode(Mode::Terminal);
        break;
    case TerminalSession::RunResult::Busy:
        setMode(Mode::Terminal);
        statusBar()->showMessage(
            tr("The shell is busy or has typed text. Finish or clear it, then try again."), 8000);
        break;
    }
}

void Workspace::openServer(const QString &destination)
{
    m_serverPanel = m_lastPanel;
    statusBar()->showMessage(tr("Opening %1…").arg(destination), 5000);
    m_lastPanel->model()->openAt(destination, {});
}

void Workspace::onShellExited(TerminalSession *session)
{
    if (session->destination().isEmpty())
        return;
    // A new shell starts the next time the panel goes there.
    m_startedSessions.remove(session);
    if (m_lastPanel->model()->destination() == session->destination())
        m_lastPanel->goToLocalDisk();
}

void Workspace::startCopy(bool move)
{
    const QStringList names = m_lastPanel->selectedNames();
    if (names.isEmpty())
        return;
    FilePanel *other = m_lastPanel == m_left ? m_right : m_left;
    QString dest = other->model()->isLocal() ? QDir::toNativeSeparators(other->model()->path())
                                             : other->model()->displayPath();
    const QString source = m_lastPanel->model()->destination();
    bool direct = false;
    const auto canDirect = [this, source](const QString &text) {
        QString destination;
        QString path;
        return !source.isEmpty() && parseTypedLocation(text, &destination, &path) &&
               !destination.isEmpty() && destination != source;
    };
    if (!askCopyDestination(this, move, names, &dest, &direct, canDirect))
        return;
    if (!copy(move, dest, direct))
        QMessageBox::warning(this, move ? tr("Move") : tr("Copy"),
                             tr("“%1” is not a folder or server location.").arg(dest));
}

void Workspace::startCopyInPlace(bool move)
{
    const QString name = m_lastPanel->currentName();
    if (name.isEmpty())
        return;
    const bool folder =
        m_lastPanel->view()->currentIndex().data(DirectoryModel::IsDirectoryRole).toBool();
    QString newName = move     ? name
                      : folder ? name + QStringLiteral(" (2)")
                               : suggestedCopyName(name);
    if (!askNewName(this, move, folder, name, &newName) || newName == name)
        return;
    if (!copyInPlace(move, newName))
        QMessageBox::warning(this, move ? tr("Rename") : tr("Copy"),
                             tr("“%1” is not a new name in this folder. To copy or move to "
                                "another folder, use F5 or F6.")
                                 .arg(newName));
}

CopyJob *Workspace::copyInPlace(bool move, const QString &newName)
{
    FilePanel *panel = m_lastPanel;
    DirectoryModel *model = panel->model();
    const QString name = panel->currentName();
#ifdef Q_OS_WIN
    const bool badChar = newName.contains(u'/') || (model->isLocal() && newName.contains(u'\\'));
#else
    const bool badChar = newName.contains(u'/');
#endif
    if (name.isEmpty() || newName.isEmpty() || newName == name || badChar ||
        newName == QLatin1String(".") || newName == QLatin1String(".."))
        return nullptr;

    const QString dir = model->path();
    const QString dest =
        model->isLocal() ? QDir(dir).filePath(newName)
                         : dir + (dir.endsWith(u'/') ? QString() : QStringLiteral("/")) + newName;
    CopyJob *job = startJob(CopyJob::Spec{model->destination(),
                                          dir,
                                          {name},
                                          model->destination(),
                                          dest,
                                          move ? CopyJob::Kind::Move : CopyJob::Kind::Copy});
    // Put the cursor on the new name once it is there.
    const QString destination = model->destination();
    connect(job, &CopyJob::finished, panel, [job, panel, destination, dir, newName] {
        DirectoryModel *m = panel->model();
        if (job->state() == CopyJob::State::Finished && m->destination() == destination &&
            m->path() == dir)
            m->open(dir, {}, newName);
    });
    return job;
}

void Workspace::startMakeDir()
{
    bool ok = false;
    const QString name =
        QInputDialog::getText(this, tr("New Folder"),
                              tr("Name (a/b/c creates the folders inside each other):"),
                              QLineEdit::Normal, {}, &ok)
            .trimmed();
    if (ok && !name.isEmpty())
        makeDir(name);
}

void Workspace::makeDir(const QString &name)
{
    FilePanel *panel = m_lastPanel;
    DirectoryModel *model = panel->model();
    QString path = QDir::fromNativeSeparators(name);
    while (path.endsWith(u'/') && path.size() > 1)
        path.chop(1);
    const bool absolute = model->isLocal() ? QDir::isAbsolutePath(path) : path.startsWith(u'/');
    if (!absolute)
        path =
            model->path() + (model->path().endsWith(u'/') ? QString() : QStringLiteral("/")) + path;
    // The cursor goes to the new folder, or the first one of a/b/c.
    const QString select = absolute ? QString() : name.section(u'/', 0, 0).section(u'\\', 0, 0);

    ipc::MakeDirRequest makeDir;
    makeDir.setConnectionId(model->connectionId());
    makeDir.setPath(model->isLocal() ? QDir::toNativeSeparators(path) : path);
    ipc::Request request;
    request.setMakeDir(makeDir);
    CoreCall *call = m_core->call(request);
    const QString destination = model->destination();
    const QString folder = model->path();
    connect(call, &CoreCall::finished, this,
            [this, panel, destination, folder, select, name](const ipc::Response &response) {
                if (response.hasError()) {
                    const QString code = response.error().code();
                    const QString text =
                        code == QLatin1String("exists")
                            ? tr("“%1” already exists.").arg(name)
                            : ConnectionManager::errorText(code, response.error().message());
                    statusBar()->showMessage(text, 10000);
                    auto *box = new QMessageBox(QMessageBox::Warning, tr("New Folder"), text,
                                                QMessageBox::Ok, this);
                    box->setTextFormat(Qt::PlainText);
                    box->setAttribute(Qt::WA_DeleteOnClose);
                    box->open();
                    return;
                }
                for (FilePanel *p : {m_left, m_right}) {
                    if (p->model()->destination() != destination || p->model()->path() != folder)
                        continue;
                    if (p == panel && !select.isEmpty())
                        p->model()->open(folder, {}, select);
                    else
                        p->refresh();
                }
            });
}

void Workspace::startProperties()
{
    const DirectoryModel *model = m_lastPanel->model();
    if (model->path().isEmpty())
        return;
    // Without names (on ".."): the panel's folder. While the panel reads it,
    // there are no names either, but the user means the entry that was there.
    const QStringList names = m_lastPanel->selectedNames();
    if (names.isEmpty() && model->state() != DirectoryModel::State::Loaded) {
        statusBar()->showMessage(tr("Wait until the panel has read its folder."), 5000);
        return;
    }
    auto *dialog = new PropertiesDialog(
        m_core, m_connections,
        PropertiesDialog::Target{model->destination(), model->connectionId(), model->path(), names},
        this);
    connect(dialog, &PropertiesDialog::changeRequested, this, &Workspace::startJob);
    dialog->open();
}

bool Workspace::canCountFolders()
{
    // After a failed attempt to open another folder, this one is still there.
    const DirectoryModel::State state = m_lastPanel->model()->state();
    if (state == DirectoryModel::State::Loaded || state == DirectoryModel::State::Failed)
        return true;
    statusBar()->showMessage(tr("Wait until the panel has read its folder."), 5000);
    return false;
}

void Workspace::countFolderSizes()
{
    if (canCountFolders() && !m_lastPanel->model()->countFolderSizes())
        statusBar()->showMessage(tr("There are no folders to count here."), 5000);
}

void Workspace::countCurrentFolder()
{
    if (canCountFolders() &&
        !m_lastPanel->model()->countFolderSize(m_lastPanel->view()->currentIndex().row()))
        statusBar()->showMessage(
            tr("Move the cursor to a folder to count its size. Links are not counted."), 5000);
}

void Workspace::startDelete(bool permanent)
{
    FilePanel *panel = m_lastPanel;
    const QStringList names = panel->selectedNames();
    if (names.isEmpty())
        return;
    // Root's files do not go to the user's Trash.
    const bool asRoot = panel->model()->isLend();
    const bool trash = !permanent && panel->model()->isLocal() && !asRoot;
    QString what = names.size() == 1 ? QStringLiteral("“%1”").arg(names.first())
                                     : tr("%n item(s)", nullptr, int(names.size()));
    if (panel->model()->markedCount() > 0 && panel->model()->markedSize() > 0)
        what += QStringLiteral(" (%1)").arg(
            QLocale().formattedDataSize(qint64(panel->model()->markedSize())));
#ifdef Q_OS_WIN
    const QString trashName = tr("Recycle Bin");
#else
    const QString trashName = tr("Trash");
#endif
    QMessageBox box(QMessageBox::Question, tr("Delete"), {}, QMessageBox::NoButton, this);
    // Names come from the disk or a server: not rich text.
    box.setTextFormat(Qt::PlainText);
    QPushButton *yes = nullptr;
    if (trash) {
        box.setText(tr("Move %1 to the %2?").arg(what, trashName));
        yes = box.addButton(tr("Move to %1").arg(trashName), QMessageBox::AcceptRole);
    } else {
        box.setText(panel->model()->isLocal()
                        ? tr("Delete %1 for good?").arg(what)
                        : tr("Delete %1 on %2 for good?")
                              .arg(what, panel->model()->displayPath().section(u':', 0, 0)));
        QString info = panel->model()->isLocal()
                           ? tr("This cannot be undone.")
                           : tr("Servers have no trash: this cannot be undone.");
        if (asRoot)
            info += u' ' + tr("It runs as root.");
        box.setInformativeText(info);
        box.setIcon(QMessageBox::Warning);
        yes = box.addButton(tr("Delete"), QMessageBox::DestructiveRole);
    }
    box.addButton(QMessageBox::Cancel);
    // Enter deletes, Esc cancels. The native macOS alert never gives Enter
    // to a destructive button, so this one is Qt's own.
    box.setOptions(QMessageBox::Option::DontUseNativeDialog);
    box.setDefaultButton(yes);
    box.setEscapeButton(QMessageBox::Cancel);
    yes->setFocus();
    box.exec();
    if (box.clickedButton() != yes)
        return;
    if (trash)
        moveToTrash(panel, names);
    else
        startJob(CopyJob::Spec{panel->model()->destination(),
                               panel->model()->path(),
                               names,
                               {},
                               {},
                               CopyJob::Kind::Delete});
}

void Workspace::moveToTrash(FilePanel *panel, const QStringList &names)
{
    // The operating system's own trash (Qt calls the native API), on a
    // worker thread: a slow disk must not freeze the window.
    const QString folder = panel->model()->path();
    auto failures = std::make_shared<QStringList>();
    QThread *thread = QThread::create([folder, names, failures] {
        for (const QString &name : names) {
            QFile file(QDir(folder).filePath(name));
            if (!file.moveToTrash())
                failures->append(name + QStringLiteral(": ") + file.errorString());
        }
    });
    m_trashThreads.append(thread);
    connect(thread, &QThread::finished, this, [this, thread, folder, names, failures] {
        m_trashThreads.removeOne(thread);
        thread->deleteLater();
        for (FilePanel *p : {m_left, m_right}) {
            if (p->model()->isLocal() && p->model()->path() == folder)
                p->refresh();
        }
        const qsizetype moved = names.size() - failures->size();
        statusBar()->showMessage(tr("Moved %n item(s) to the Trash", nullptr, int(moved)), 10000);
        if (!failures->isEmpty()) {
            auto *box = new QMessageBox(
                QMessageBox::Warning, tr("Delete"),
                tr("Some items could not be moved to the Trash. Shift+F8 deletes them for good."),
                QMessageBox::Ok, this);
            box->setDetailedText(failures->join(u'\n'));
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
        }
        emit trashFinished();
    });
    thread->start();
}

bool Workspace::parseTypedLocation(const QString &text, QString *destination, QString *path) const
{
    if (!FilePanel::parseLocation(text, destination, path))
        return false;
    for (FilePanel *panel : {m_left, m_right}) {
        QString shown;
        QString unused;
        if (!panel->model()->isLocal() &&
            FilePanel::parseLocation(panel->model()->displayPath(), &shown, &unused) &&
            shown == *destination)
            *destination = panel->model()->destination();
    }
    return true;
}

CopyJob *Workspace::copy(bool move, const QString &dest, bool direct)
{
    FilePanel *source = m_lastPanel;
    const QStringList names = source->selectedNames();
    QString destination;
    QString path;
    if (names.isEmpty() || !parseTypedLocation(dest, &destination, &path))
        return nullptr;
    // A relative local path is relative to the source folder.
    if (destination.isEmpty() && source->model()->isLocal())
        path = QDir(source->model()->path()).absoluteFilePath(QDir::fromNativeSeparators(path));

    CopyJob::Spec spec{source->model()->destination(),
                       source->model()->path(),
                       names,
                       destination,
                       path,
                       move ? CopyJob::Kind::Move : CopyJob::Kind::Copy,
                       direct};
    return startJob(spec);
}

CopyJob *Workspace::startJob(const CopyJob::Spec &spec)
{
    auto *job = new CopyJob(m_core, m_connections, spec, this);
    auto *dialog = new CopyProgressDialog(job, this);
    auto *button = new QToolButton(this);
    button->setFocusPolicy(Qt::NoFocus);
    button->setAutoRaise(true);
    button->setToolTip(tr("Show the progress window"));
    statusBar()->addPermanentWidget(button);
    const auto updateButton = [job, button] { button->setText(CopyProgressDialog::summary(job)); };
    connect(job, &CopyJob::progressChanged, button, updateButton);
    connect(job, &CopyJob::pausedChanged, button, updateButton);
    connect(button, &QToolButton::clicked, dialog, [dialog] {
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
    });
    updateButton();

    job->setQuestionHandler([this, dialog](CopyJob *j, const ipc::CopyQuestion &question) {
        if (m_copyQuestions) {
            m_copyQuestions(j, question);
            return;
        }
        dialog->show();
        dialog->raise();
        askCopyQuestion(dialog, j, question);
    });
    connect(job, &CopyJob::finished, this, [this, job, dialog, button] {
        // Give the keyboard back to the panels if the progress window had it.
        const bool wasActive = dialog->isActiveWindow();
        dialog->hide();
        if (wasActive) {
            window()->activateWindow();
            giveFocus(m_lastPanel->view());
        }
        dialog->deleteLater();
        statusBar()->removeWidget(button);
        button->deleteLater();
        onCopyFinished(job);
    });
    m_jobs.append(job);
    // Changing the permissions of a few files takes a moment: no window for
    // that. The dialog is gone if the job is done by then.
    if (spec.kind == CopyJob::Kind::Attributes)
        QTimer::singleShot(500, dialog, &QWidget::show);
    else
        dialog->show();
    job->start();
    return job;
}

void Workspace::onCopyFinished(CopyJob *job)
{
    m_jobs.removeOne(job);
    const CopyJob::Spec &spec = job->spec();
    // Show the result in both panels where it changed something.
    for (FilePanel *panel : {m_left, m_right}) {
        const QString at = panel->model()->destination();
        if ((!spec.inPlace() && at == spec.dstDestination) ||
            (spec.kind != CopyJob::Kind::Copy && at == spec.srcDestination))
            panel->refresh();
    }
    const int done = int(job->filesDone());
    const int failed = int(job->errors());
    QString title;
    QString result;
    QString errors;
    switch (spec.kind) {
    case CopyJob::Kind::Copy:
        title = tr("Copy");
        result = tr("%1 %n file(s)", nullptr, done).arg(tr("Copied"));
        errors = tr(", %n not copied because of errors", nullptr, failed);
        break;
    case CopyJob::Kind::Move:
        title = tr("Move");
        result = tr("%1 %n file(s)", nullptr, done).arg(tr("Moved"));
        errors = tr(", %n not copied because of errors", nullptr, failed);
        break;
    case CopyJob::Kind::Delete:
        title = tr("Delete");
        result = tr("Deleted %n item(s)", nullptr, done);
        errors = tr(", %n not deleted because of errors", nullptr, failed);
        break;
    case CopyJob::Kind::Attributes:
        title = tr("Properties");
        result = tr("Changed %n item(s)", nullptr, done);
        errors = tr(", %n not changed because of errors", nullptr, failed);
        break;
    }
    switch (job->state()) {
    case CopyJob::State::Finished: {
        QString text = result;
        if (job->skipped() > 0)
            text += spec.kind == CopyJob::Kind::Attributes
                        ? tr(", %n link(s) left as they are", nullptr, int(job->skipped()))
                        : tr(", %n skipped", nullptr, int(job->skipped()));
        if (failed > 0)
            text += errors;
        statusBar()->showMessage(text, 10000);
        break;
    }
    case CopyJob::State::Cancelled:
        statusBar()->showMessage(tr("%1 cancelled").arg(title), 10000);
        break;
    case CopyJob::State::Failed: {
        statusBar()->showMessage(job->errorString(), 10000);
        if (!m_copyQuestions) {
            auto *box = new QMessageBox(QMessageBox::Warning, title, job->errorString(),
                                        QMessageBox::Ok, this);
            box->setTextFormat(Qt::PlainText);
            box->setAttribute(Qt::WA_DeleteOnClose);
            box->open();
        }
        break;
    }
    default:
        break;
    }
    job->deleteLater();
}

void Workspace::updatePrompt()
{
    QString location = m_lastPanel->model()->displayPath();
    const QString home = QDir::homePath();
    if (m_lastPanel->model()->destination().isEmpty() &&
        (location == home || location.startsWith(home + u'/')))
        location = u'~' + location.mid(home.size());
    m_commandLine->setPrompt(location + QStringLiteral(" $ "));
}

Workspace::~Workspace()
{
    // Shells and panels release their server connections when they go.
    // Delete them, then the connection manager, while the workspace is whole:
    // Qt would delete the manager first, as it was created first.
    disconnect(qApp, nullptr, this, nullptr);
    for (TerminalSession *session : std::as_const(m_sessions)) {
        session->disconnect(this);
        delete session;
    }
    m_sessions.clear();
    m_terminalSession = nullptr;
    for (QThread *thread : std::as_const(m_trashThreads)) {
        thread->disconnect(this);
        thread->wait();
        delete thread;
    }
    // Copies hold server connections too.
    for (CopyJob *job : std::as_const(m_jobs)) {
        job->disconnect(this);
        delete job;
    }
    m_jobs.clear();
    for (FilePanel *panel : {m_left, m_right}) {
        panel->model()->disconnect(this);
        panel->disconnect(this);
        delete panel;
    }
    m_left = m_right = m_lastPanel = nullptr;
    m_connections->setPromptHandler(nullptr);
    delete m_connections;
    m_connections = nullptr;
}

void Workspace::openEditor(bool edit)
{
    if (m_editorView)
        return;
    FilePanel *panel = m_lastPanel;
    const QString name = panel->currentName();
    if (name.isEmpty() ||
        panel->view()->currentIndex().data(DirectoryModel::IsDirectoryRole).toBool())
        return;
    openFile(name, edit, false);
}

void Workspace::startNewFile()
{
    if (m_editorView || m_lastPanel->model()->state() != DirectoryModel::State::Loaded)
        return;
    bool ok = false;
    const QString name =
        QInputDialog::getText(this, tr("New File"), tr("Name:"), QLineEdit::Normal, {}, &ok)
            .trimmed();
    if (!ok || name.isEmpty() || editNewFile(name))
        return;
    auto *box = new QMessageBox(QMessageBox::Warning, tr("New File"),
                                tr("“%1” is not a file name. To create a file in another "
                                   "folder, open that folder first.")
                                    .arg(name),
                                QMessageBox::Ok, this);
    box->setTextFormat(Qt::PlainText);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->open();
}

bool Workspace::editNewFile(const QString &name)
{
    DirectoryModel *model = m_lastPanel->model();
#ifdef Q_OS_WIN
    const bool badChar = name.contains(u'/') || (model->isLocal() && name.contains(u'\\'));
#else
    const bool badChar = name.contains(u'/');
#endif
    if (name.isEmpty() || badChar || name == QLatin1String(".") || name == QLatin1String(".."))
        return false;
    if (!m_editorView && model->state() == DirectoryModel::State::Loaded)
        openFile(name, true, true);
    return true;
}

void Workspace::openFile(const QString &name, bool edit, bool create)
{
    FilePanel *panel = m_lastPanel;
    DirectoryModel *model = panel->model();
    EditorView::File file;
    file.connectionId = model->connectionId();
    file.dir = model->path();
    file.name = name;
    // "user@host:" or "ssh://user@host:port", as the path bar shows it.
    file.location = model->displayPath().chopped(model->path().size());
    file.asRoot = model->isLend();

    m_editorView = new EditorView(m_core, m_pages);
    EditorView *view = m_editorView;
    const QString destination = model->destination();
    connect(view, &EditorView::closed, this, &Workspace::closeEditor);
    connect(view, &EditorView::closeCancelled, this, [this] {
        if (std::exchange(m_closeAfterEditor, false))
            emit closeCancelled();
    });
    connect(view, &EditorView::failed, this, [this](const QString &message) {
        closeEditor();
        statusBar()->showMessage(message, 10000);
        auto *box =
            new QMessageBox(QMessageBox::Warning, tr("Open File"), message, QMessageBox::Ok, this);
        box->setTextFormat(Qt::PlainText);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
    });
    connect(view, &EditorView::modeChanged, this, &Workspace::editorChanged);
    connect(view, &EditorView::saved, this, [this, view, panel, destination] {
        // Save As may have changed the name and folder.
        const QString folder = view->file().dir;
        const QString name = view->file().name;
        for (FilePanel *p : {m_left, m_right}) {
            if (p->model()->destination() != destination || p->model()->path() != folder)
                continue;
            // The cursor goes to the file, which may be new.
            if (p == panel)
                p->model()->open(folder, {}, name);
            else
                p->refresh();
        }
    });
    m_pages->addWidget(view);
    m_pages->setCurrentWidget(view);
    view->open(file, edit, {}, create);
    view->setFocus(Qt::OtherFocusReason);
    emit editorChanged();
}

void Workspace::closeEditor()
{
    EditorView *view = m_editorView;
    if (!view)
        return;
    m_editorView = nullptr;
    m_pages->setCurrentIndex(0);
    m_pages->removeWidget(view);
    view->deleteLater();
    giveFocus(m_lastPanel->view());
    emit editorChanged();
    if (m_closeAfterEditor) {
        m_closeAfterEditor = false;
        // Not from inside the editor's signal: the owner deletes this.
        QTimer::singleShot(0, this, &Workspace::readyToClose);
    }
}

bool Workspace::prepareClose()
{
    if (!m_editorView || !m_editorView->hasUnsavedChanges())
        return true;
    // The editor may be asking already.
    if (!std::exchange(m_closeAfterEditor, true))
        m_editorView->requestClose();
    return false;
}

void Workspace::showConnectDialog()
{
    FilePanel *panel = m_lastPanel;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Connect to Server"));
    auto *server = new QComboBox(&dialog);
    server->setEditable(true);
    server->setMinimumContentsLength(30);
    server->lineEdit()->setPlaceholderText(tr("host, user@host, or user@host:port"));
    m_connections->listHosts(&dialog, [server](const QStringList &hosts) {
        const QString typed = server->currentText();
        server->addItems(hosts);
        server->setEditText(typed);
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("Connect"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("Server:"), server);
    form->addRow(new QLabel(tr("Hosts from ~/.ssh/config are listed. The panel opens the "
                               "server's home folder."),
                            &dialog));
    form->addRow(buttons);
    if (dialog.exec() != QDialog::Accepted || server->currentText().trimmed().isEmpty())
        return;
    panel->model()->openAt(server->currentText().trimmed(), {});
    panel->view()->setFocus();
}

void Workspace::followTerminal(TerminalSession *session, const QString &path)
{
    // Only the terminal shown moves the active panel, and only if both are
    // in the same place.
    if (session != m_terminalSession ||
        m_lastPanel->model()->destination() != session->destination())
        return;
    if (QDir::cleanPath(m_lastPanel->model()->path()) == QDir::cleanPath(path))
        return;
    m_followingTerminalTo = path;
    m_lastPanel->model()->open(path);
}

void Workspace::onPanelFolderOpened(FilePanel *panel)
{
    const QString path = panel->model()->path();
    if (!m_followingTerminalTo.isEmpty()) {
        const bool fromTerminal = QDir::cleanPath(path) == QDir::cleanPath(m_followingTerminalTo);
        m_followingTerminalTo.clear();
        if (fromTerminal)
            return;
    }
    if (panel != m_lastPanel)
        return;
    showTerminalFor(panel);
    if (m_terminalSession->destination() == panel->model()->destination())
        m_terminalSession->followPanel(path);
}

void Workspace::setLastPanel(FilePanel *panel)
{
    m_lastPanel = panel;
    m_left->setCurrent(panel == m_left);
    m_right->setCurrent(panel == m_right);
}

void Workspace::applyTheme()
{
    const ThemeManager *themes = ThemeManager::instance();
    QPalette colors = themes->theme().palette();
    colors.setColor(QPalette::WindowText, themes->color(ThemeColor::WindowMutedText));
    m_statusBar->setPalette(colors);
    // Over the terminal's text.
    m_fullButton->setStyleSheet(
        QStringLiteral("QToolButton { background: %1; color: %2; border: 1px solid %3; "
                       "border-radius: 5px; margin: 6px; padding: 2px 5px; font-size: 15px; }"
                       "QToolButton:hover { color: %4; }")
            .arg(themes->color(ThemeColor::WindowBackground).name(),
                 themes->color(ThemeColor::WindowMutedText).name(),
                 themes->color(ThemeColor::WindowBorder).name(),
                 themes->color(ThemeColor::WindowText).name()));
    updateSyncStatus();
}

void Workspace::showAvailableUpdate()
{
    const std::optional<Update> &update = UpdateChecker::instance()->available();
    if (update)
        m_updateButton->setText(tr("Update available: %1").arg(update->version));
    m_updateButton->setVisible(update.has_value());
}

void Workspace::updateSyncStatus()
{
    bool canEnable = false;
    const QString on =
        tr("Panel sync: %1")
            .arg(QStringLiteral("<span style=\"color: %1; font-weight: 600\">%2</span>")
                     .arg(ThemeManager::instance()->color(ThemeColor::WindowAccent).name(),
                          tr("on", "panel sync")));
    switch (m_terminalSession->syncState()) {
    case TerminalSession::SyncState::Off:
        m_syncStatus->setText(m_terminalSession->isRunning()
                                  ? tr("Panel sync: not available for this shell")
                                  : QString());
        break;
    case TerminalSession::SyncState::Ready:
        m_syncStatus->setText(on);
        break;
    case TerminalSession::SyncState::Waiting:
        if (m_syncWaitTimer->isActive()) {
            m_syncStatus->setText(on);
        } else {
            m_syncStatus->setText(tr("Panel sync: waiting for the shell prompt"));
            canEnable = !m_terminalSession->integrationScript().isEmpty();
        }
        break;
    }
    m_syncStatus->setVisible(!m_syncStatus->text().isEmpty());
    m_enableSync->setVisible(canEnable);

    // After sudo -s or su: who runs the terminal's shell now.
    const bool otherUser = m_terminalSession->isRunning() && m_terminalSession->isOtherUser();
    QString who = tr("Terminal: %1").arg(m_terminalSession->user());
    QString why;
    if (otherUser && !m_terminalSession->hasLend()) {
        // Only a root shell started with sudo -s, sudo -i, or su (with the
        // hooks) lends its rights; see ADR-0014.
        who += u' ' + tr("(panels: %1)").arg(m_terminalSession->baseUser());
        why = m_terminalSession->isRoot()
                  ? tr("The panels work as root only after sudo -s, sudo -i, sudo su, or su typed "
                       "in DirHatch's terminal.")
                  : tr("The panels work as another user only for root.");
    }
    m_shellUser->setText(otherUser ? who : QString());
    m_shellUser->setToolTip(why);
    m_shellUser->setStyleSheet(otherUser && m_terminalSession->isRoot()
                                   ? rootBadgeStyle() +
                                         QStringLiteral("QLabel { border-radius: 4px; }")
                                   : QString());
    m_shellUser->setVisible(otherUser);
}

void Workspace::updateCoreStatus()
{
    bool canRestart = false;
    switch (m_core->state()) {
    case CoreClient::State::Stopped:
        m_coreStatus->setText(tr("Core stopped"));
        break;
    case CoreClient::State::Starting:
        m_coreStatus->setText(tr("Starting core…"));
        break;
    case CoreClient::State::Ready:
        m_coreStatus->setText(tr("Core %1 ready").arg(m_core->coreVersion()));
        break;
    case CoreClient::State::Unresponsive:
        m_coreStatus->setText(tr("The core does not respond."));
        canRestart = true;
        break;
    case CoreClient::State::Failed:
        m_coreStatus->setText(m_core->errorString());
        canRestart = true;
        break;
    }
    m_restartCore->setVisible(canRestart);
}

bool Workspace::showsHiddenFiles()
{
    return QSettings().value(showHiddenKey(), true).toBool();
}

void Workspace::setShowsHiddenFiles(bool show)
{
    QSettings().setValue(showHiddenKey(), show);
}

void Workspace::setShowHidden(bool show)
{
    m_left->setShowHidden(show);
    m_right->setShowHidden(show);
}

QString Workspace::fullPath(const FilePanel *panel, const QString &name, bool location) const
{
    const DirectoryModel *model = panel->model();
    const QString dir = model->path();
    if (model->isLocal())
        return QDir::toNativeSeparators(name.isEmpty() ? dir : QDir(dir).filePath(name));
    QString path =
        name.isEmpty() ? dir : dir + (dir.endsWith(u'/') ? QString() : QStringLiteral("/")) + name;
    if (location)
        path.prepend(model->displayPath().chopped(dir.size()));
    return path;
}

void Workspace::swapPanels()
{
    const Locations here = locations();
    const QString leftName = m_left->currentName();
    const QString rightName = m_right->currentName();
    // The active panel's folder moves to the other side, and the keyboard
    // with it: the terminal stays where it is. Set before the focus moves,
    // so the terminal does not follow the other panel's old folder.
    FilePanel *other = m_lastPanel == m_left ? m_right : m_left;
    const bool focused = m_lastPanel->view()->hasFocus();
    setLastPanel(other);
    m_left->model()->openAt(here.rightDestination, here.rightPath, {}, rightName);
    m_right->model()->openAt(here.leftDestination, here.leftPath, {}, leftName);
    if (focused)
        other->view()->setFocus(Qt::OtherFocusReason);
}

void Workspace::startMarkByMask(bool mark)
{
    FilePanel *panel = m_lastPanel;
    QDialog dialog(this);
    dialog.setWindowTitle(mark ? tr("Mark by Mask") : tr("Unmark by Mask"));
    auto *mask = new QLineEdit(lastMask(), &dialog);
    mask->selectAll();
    auto *folders = new QCheckBox(mark ? tr("Mark folders") : tr("Unmark folders"), &dialog);
    folders->setChecked(marksFolders());
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(new QLabel(mark ? tr("Mark the entries that match (for example *.log *.txt):")
                                      : tr("Unmark the entries that match (for example *.log):"),
                                 &dialog));
    layout->addWidget(mask);
    layout->addWidget(folders);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted || mask->text().trimmed().isEmpty())
        return;
    const QString masks = mask->text().trimmed();
    lastMask() = masks;
    setMarksFolders(folders->isChecked());
    const int changed = panel->model()->markMatching(masks, mark, folders->isChecked());
    statusBar()->showMessage(mark ? tr("Marked %n item(s)", nullptr, changed)
                                  : tr("Unmarked %n item(s)", nullptr, changed),
                             5000);
}

void Workspace::invertMarks()
{
    m_lastPanel->model()->invertMarks(marksFolders());
}

bool Workspace::marksFolders()
{
    return QSettings().value(markFoldersKey(), false).toBool();
}

void Workspace::setMarksFolders(bool folders)
{
    QSettings().setValue(markFoldersKey(), folders);
}

void Workspace::markAll(bool mark)
{
    if (mark)
        m_lastPanel->model()->markAll();
    else
        m_lastPanel->model()->clearMarks();
}

void Workspace::compareFolders()
{
    struct Info
    {
        bool folder;
        quint64 size;
        qint64 modified;
    };
    const auto entries = [](const FilePanel *panel) {
        QHash<QString, Info> result;
        const DirectoryModel *model = panel->model();
        for (int row = 0; row < model->rowCount(); ++row) {
            const QModelIndex index = model->index(row, DirectoryModel::NameColumn);
            if (index.data(DirectoryModel::IsParentRole).toBool())
                continue;
            result.insert(index.data(DirectoryModel::NameRole).toString(),
                          Info{index.data(DirectoryModel::IsDirectoryRole).toBool(),
                               index.data(DirectoryModel::SizeRole).toULongLong(),
                               index.data(DirectoryModel::ModifiedRole).toLongLong()});
        }
        return result;
    };
    for (const FilePanel *panel : {m_left, m_right}) {
        if (panel->model()->state() != DirectoryModel::State::Loaded) {
            statusBar()->showMessage(tr("Wait until both panels have read their folders."), 5000);
            return;
        }
    }
    const QHash<QString, Info> left = entries(m_left);
    const QHash<QString, Info> right = entries(m_right);
    // File times differ by up to 2 seconds between file systems (FAT).
    constexpr qint64 Tolerance = 2000;
    const auto mark = [](FilePanel *panel, const QHash<QString, Info> &mine,
                         const QHash<QString, Info> &other) {
        QSet<QString> names;
        for (auto it = mine.cbegin(); it != mine.cend(); ++it) {
            const auto there = other.constFind(it.key());
            bool differs = there == other.cend();
            if (!differs && !it->folder && !there->folder) {
                const qint64 newer = it->modified - there->modified;
                differs =
                    newer > Tolerance || (qAbs(newer) <= Tolerance && it->size != there->size);
            }
            if (differs)
                names.insert(it.key());
        }
        // One change for the whole folder: big folders stay fast.
        panel->model()->clearMarks();
        panel->model()->markNames(names);
        return int(names.size());
    };
    const int leftCount = mark(m_left, left, right);
    const int rightCount = mark(m_right, right, left);
    statusBar()->showMessage(
        leftCount + rightCount == 0
            ? tr("The folders have the same files.")
            : tr("Marked in the left panel: %1, in the right panel: %2 (files that are newer, "
                 "or missing in the other panel)")
                  .arg(leftCount)
                  .arg(rightCount),
        10000);
}

void Workspace::copyFilesToClipboard(bool cut)
{
    const DirectoryModel *model = m_lastPanel->model();
    const QStringList names = m_lastPanel->selectedNames();
    if (names.isEmpty())
        return;
    const QString location = model->displayPath().chopped(model->path().size());
    QGuiApplication::clipboard()->setMimeData(
        fileClipboardData({model->destination(), model->path(), names}, cut, location));
    statusBar()->showMessage(
        cut ? tr("Cut %n item(s): paste in another folder moves them", nullptr, int(names.size()))
            : tr("Copied %n item(s) to the clipboard", nullptr, int(names.size())),
        5000);
}

void Workspace::paste(bool move)
{
    const FileClipboard files = readFileClipboard(QGuiApplication::clipboard()->mimeData());
    // While a command is typed, files paste as their paths.
    if (files.groups.isEmpty() || (!move && !m_commandLine->text().isEmpty())) {
        if (!move && m_mode == Mode::Panels)
            m_commandLine->insert(QGuiApplication::clipboard()->text());
        return;
    }
    DirectoryModel *model = m_lastPanel->model();
    // While the folder is read again (after a copy, for example), the files
    // still go to the folder shown.
    const DirectoryModel::State state = model->state();
    if (state != DirectoryModel::State::Loaded && state != DirectoryModel::State::Loading) {
        statusBar()->showMessage(tr("Wait until the panel has opened its folder, then paste."),
                                 5000);
        return;
    }
    move = move || files.cut;
    const QString here = model->destination();
    const QString folder = model->path();
    const auto samePath = [&](const QString &dir) {
        return here.isEmpty() ? QDir::cleanPath(QDir::fromNativeSeparators(dir)) ==
                                    QDir::cleanPath(QDir::fromNativeSeparators(folder))
                              : dir == folder;
    };
    QSet<QString> names;
    for (int row = 0; row < model->rowCount(); ++row)
        names.insert(model->index(row, 0).data(DirectoryModel::NameRole).toString());
    for (const ClipboardFiles &group : files.groups) {
        if (group.destination == here && samePath(group.dir)) {
            // Into its own folder: a copy with a free name, as in Finder.
            if (move)
                continue;
            for (const QString &name : group.names) {
                const QString copy = freeName(name, false, [&names](const QString &candidate) {
                    return names.contains(candidate);
                });
                names.insert(copy);
                const QString dest =
                    model->isLocal()
                        ? QDir(folder).filePath(copy)
                        : folder + (folder.endsWith(u'/') ? QString() : QStringLiteral("/")) + copy;
                startJob(CopyJob::Spec{here, folder, {name}, here, dest});
            }
            continue;
        }
        startJob(CopyJob::Spec{group.destination, group.dir, group.names, here, folder,
                               move ? CopyJob::Kind::Move : CopyJob::Kind::Copy});
    }
    // Like Explorer: what was cut is gone from the clipboard once moved.
    if (files.cut)
        QGuiApplication::clipboard()->clear();
}

void Workspace::copyFullPath()
{
    QStringList names = m_lastPanel->selectedNames();
    if (names.isEmpty())
        names.append(QString()); // ".." under the cursor: the folder itself
    QStringList paths;
    for (const QString &name : std::as_const(names))
        paths.append(fullPath(m_lastPanel, name, true));
    QGuiApplication::clipboard()->setText(paths.join(u'\n'));
    statusBar()->showMessage(paths.size() == 1
                                 ? tr("Copied %1").arg(paths.first())
                                 : tr("Copied %n path(s)", nullptr, int(paths.size())),
                             5000);
}

void Workspace::insertCurrentName(bool full)
{
    const QString name = m_lastPanel->currentName();
    if (name.isEmpty() && !full)
        return;
#ifdef Q_OS_WIN
    const bool posix = !m_lastPanel->model()->destination().isEmpty();
#else
    const bool posix = true;
#endif
    const QString word = shellWord(full ? fullPath(m_lastPanel, name, false) : name, posix) + u' ';
    if (m_mode == Mode::Panels)
        m_commandLine->insert(word);
    else
        terminal()->screen()->paste(word);
}

void Workspace::openWithSystemApp()
{
    FilePanel *panel = m_lastPanel;
    DirectoryModel *model = panel->model();
    const QString name = panel->currentName();
    if (name.isEmpty())
        return;
    if (model->isLocal()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(fullPath(panel, name, false)));
        return;
    }
    if (panel->view()->currentIndex().data(DirectoryModel::IsDirectoryRole).toBool()) {
        statusBar()->showMessage(tr("Folders on a server open only in the panel."), 5000);
        return;
    }
    QTemporaryDir temp(QDir::tempPath() + QStringLiteral("/DirHatch-XXXXXX"));
    if (!temp.isValid()) {
        statusBar()->showMessage(
            tr("Could not create a temporary folder: %1").arg(temp.errorString()), 10000);
        return;
    }
    // The app may read the file after DirHatch quits: the folder stays.
    temp.setAutoRemove(false);
    const QString local = QDir(temp.path()).filePath(name);
    CopyJob *job =
        startJob(CopyJob::Spec{model->destination(), model->path(), {name}, {}, temp.path()});
    connect(job, &CopyJob::finished, this, [job, local] {
        if (job->state() == CopyJob::State::Finished && QFileInfo::exists(local))
            QDesktopServices::openUrl(QUrl::fromLocalFile(local));
    });
}

void Workspace::revealInFileManager()
{
    FilePanel *panel = m_lastPanel;
    if (!panel->model()->isLocal()) {
        statusBar()->showMessage(
            tr("Only files on this computer can be shown in the file manager."), 5000);
        return;
    }
    const QString path = fullPath(panel, panel->currentName(), false);
#if defined(Q_OS_MACOS)
    QProcess::startDetached(QStringLiteral("open"), {QStringLiteral("-R"), path});
#elif defined(Q_OS_WIN)
    QProcess explorer;
    explorer.setProgram(QStringLiteral("explorer.exe"));
    // Explorer reads its own command line: the path must be quoted after the comma.
    explorer.setNativeArguments(QStringLiteral("/select,\"%1\"").arg(path));
    explorer.startDetached();
#else
    // The desktop's file manager selects the file; if none answers, open the
    // folder.
    QString url = QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded);
    url.replace(u',', QStringLiteral("%2C")); // dbus-send splits arrays at commas
    auto *process = new QProcess(this);
    const QString folder = QFileInfo(path).absolutePath();
    connect(process, &QProcess::finished, this, [process, folder](int code) {
        if (code != 0)
            QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
        process->deleteLater();
    });
    connect(process, &QProcess::errorOccurred, this,
            [process, folder](QProcess::ProcessError error) {
                if (error != QProcess::FailedToStart)
                    return;
                QDesktopServices::openUrl(QUrl::fromLocalFile(folder));
                process->deleteLater();
            });
    process->start(QStringLiteral("dbus-send"),
                   {QStringLiteral("--session"), QStringLiteral("--print-reply"),
                    QStringLiteral("--dest=org.freedesktop.FileManager1"),
                    QStringLiteral("--type=method_call"),
                    QStringLiteral("/org/freedesktop/FileManager1"),
                    QStringLiteral("org.freedesktop.FileManager1.ShowItems"),
                    QStringLiteral("array:string:") + url, QStringLiteral("string:")});
#endif
}

void Workspace::viewSiblingFile(int step)
{
    EditorView *view = m_editorView;
    if (!view || view->isEditing())
        return;
    FilePanel *panel = m_lastPanel;
    DirectoryModel *model = panel->model();
    // Only while the panel still shows the viewer's folder.
    if (model->connectionId() != view->file().connectionId || model->path() != view->file().dir)
        return;
    int row = -1;
    for (int r = 0; r < model->rowCount(); ++r) {
        if (model->index(r, 0).data(DirectoryModel::NameRole).toString() == view->file().name) {
            row = r;
            break;
        }
    }
    if (row < 0)
        return;
    for (int r = row + step; r >= 0 && r < model->rowCount(); r += step) {
        const QModelIndex index = model->index(r, DirectoryModel::NameColumn);
        if (index.data(DirectoryModel::IsDirectoryRole).toBool())
            continue;
        panel->view()->setCurrentIndex(index);
        EditorView::File file = view->file();
        file.name = index.data(DirectoryModel::NameRole).toString();
        view->open(file, false);
        return;
    }
    statusBar()->showMessage(
        step > 0 ? tr("This is the last file.") : tr("This is the first file."), 3000);
}

} // namespace dirhatch
