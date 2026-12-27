// SPDX-License-Identifier: MPL-2.0

#include "editorview.h"

#include "connectionmanager.h"
#include "coreclient.h"
#include "keys.h"
#include "syntax.h"
#include "themedwidgets.h"
#include "thememanager.h"

#include <Scintilla.h>
#include <ScintillaEditBase.h>

#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QEvent>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

namespace dirhatch {

namespace {

// Encodings offered in the encoding menu: WHATWG labels and names.
struct EncodingChoice
{
    const char *label;
    const char *name;
};
constexpr EncodingChoice encodingChoices[] = {
    {"utf-8", "UTF-8"},
    {"utf-16le", "UTF-16 LE"},
    {"utf-16be", "UTF-16 BE"},
    {"windows-1252", "Western (Windows-1252)"},
    {"iso-8859-15", "Western (ISO-8859-15)"},
    {"windows-1250", "Central European (Windows-1250)"},
    {"iso-8859-2", "Central European (ISO-8859-2)"},
    {"windows-1251", "Cyrillic (Windows-1251)"},
    {"koi8-u", "Cyrillic (KOI8-U)"},
    {"koi8-r", "Cyrillic (KOI8-R)"},
    {"ibm866", "Cyrillic (DOS 866)"},
    {"windows-1253", "Greek (Windows-1253)"},
    {"windows-1254", "Turkish (Windows-1254)"},
    {"windows-1257", "Baltic (Windows-1257)"},
    {"macintosh", "Mac Roman"},
    {"shift_jis", "Japanese (Shift JIS)"},
    {"euc-jp", "Japanese (EUC-JP)"},
    {"gbk", "Chinese Simplified (GBK)"},
    {"big5", "Chinese Traditional (Big5)"},
    {"euc-kr", "Korean (EUC-KR)"},
};

QString encodingName(const QString &label)
{
    for (const EncodingChoice &choice : encodingChoices) {
        if (label == QLatin1String(choice.label))
            return QString::fromLatin1(choice.name);
    }
    return label.toUpper();
}

// Parts of the text sent per FileWriteDataRequest.
constexpr qint64 SavePartSize = 4 << 20;

} // namespace

EditorView::EditorView(CoreClient *core, QWidget *parent)
    : QWidget(parent)
    , m_core(core)
    , m_editor(new ScintillaEditBase(this))
    , m_header(new QWidget(this))
    , m_headerMode(new QLabel(m_header))
    , m_headerPath(new QLabel(m_header))
    , m_headerState(new QLabel(m_header))
    , m_findBar(new QWidget(this))
    , m_findEdit(new QLineEdit(m_findBar))
    , m_matchCase(new QCheckBox(tr("Match case"), m_findBar))
    , m_wholeWord(new QCheckBox(tr("Whole words"), m_findBar))
    , m_findStatus(new QLabel(m_findBar))
    , m_replaceRow(new QWidget(m_findBar))
    , m_replaceEdit(new QLineEdit(m_replaceRow))
    , m_position(new QLabel(this))
    , m_lineEnding(new QLabel(this))
    , m_encodingButton(new QToolButton(this))
    , m_languageButton(new QToolButton(this))
    , m_keys(new QLabel(this))
    , m_statusRow(new QWidget(this))
    , m_statusLine(new QWidget(this))
{
    constexpr int Margin = FileRowDelegate::Margin;
    m_header->setAutoFillBackground(true);
    auto *headerLayout = new QHBoxLayout(m_header);
    headerLayout->setContentsMargins(Margin, 6, Margin, 6);
    headerLayout->setSpacing(6);
    m_headerPath->setTextFormat(Qt::PlainText);
    m_headerPath->setTextInteractionFlags(Qt::TextSelectableByMouse);
    // Long paths must not make the window wider.
    m_headerPath->setMinimumWidth(1);
    headerLayout->addWidget(m_headerMode);
    headerLayout->addWidget(m_headerPath);
    headerLayout->addSpacing(6);
    headerLayout->addWidget(m_headerState);
    headerLayout->addStretch(1);
    for (QLabel *label : {m_headerMode, m_headerState}) {
        QFont font = label->font();
        font.setWeight(QFont::DemiBold);
        label->setFont(font);
    }

    auto *findBarLayout = new QVBoxLayout(m_findBar);
    findBarLayout->setContentsMargins(Margin, 4, Margin, 4);
    findBarLayout->setSpacing(4);
    auto *findLayout = new QHBoxLayout;
    m_findEdit->setPlaceholderText(tr("Find"));
    m_findEdit->setClearButtonEnabled(true);
    findLayout->addWidget(m_findEdit, 1);
    findLayout->addWidget(m_matchCase);
    findLayout->addWidget(m_wholeWord);
    findLayout->addWidget(m_findStatus);
    findBarLayout->addLayout(findLayout);
    auto *replaceLayout = new QHBoxLayout(m_replaceRow);
    replaceLayout->setContentsMargins(0, 0, 0, 0);
    m_replaceEdit->setPlaceholderText(tr("Replace with"));
    m_replaceEdit->setClearButtonEnabled(true);
    auto *replaceButton = new QPushButton(tr("Replace"), m_replaceRow);
    auto *replaceAllButton = new QPushButton(tr("Replace All"), m_replaceRow);
    replaceLayout->addWidget(m_replaceEdit, 1);
    replaceLayout->addWidget(replaceButton);
    replaceLayout->addWidget(replaceAllButton);
    for (QPushButton *button : {replaceButton, replaceAllButton})
        button->setFocusPolicy(Qt::NoFocus);
    connect(replaceButton, &QPushButton::clicked, this, &EditorView::replaceNext);
    connect(replaceAllButton, &QPushButton::clicked, this, &EditorView::replaceAll);
    findBarLayout->addWidget(m_replaceRow);
    m_replaceRow->hide();
    m_findBar->hide();
    m_findEdit->installEventFilter(this);
    m_replaceEdit->installEventFilter(this);
    for (QCheckBox *box : {m_matchCase, m_wholeWord})
        box->setFocusPolicy(Qt::NoFocus);
    connect(m_findEdit, &QLineEdit::textEdited, this, [this] {
        // Search as the user types, from the start of the selection.
        const sptr_t start = m_editor->send(SCI_GETSELECTIONSTART);
        m_editor->send(SCI_SETEMPTYSELECTION, start);
        findNext(true);
    });

    m_statusLine->setAutoFillBackground(true);
    m_statusLine->setFixedHeight(1);
    auto *status = new QHBoxLayout(m_statusRow);
    status->setContentsMargins(Margin, 2, Margin, 2);
    status->setSpacing(12);
    status->addWidget(m_keys, 1);
    status->addWidget(m_position);
    status->addWidget(m_lineEnding);
    for (QToolButton *button : {m_encodingButton, m_languageButton}) {
        button->setAutoRaise(true);
        button->setPopupMode(QToolButton::InstantPopup);
        button->setFocusPolicy(Qt::NoFocus);
        status->addWidget(button);
    }

    auto *encodings = new QMenu(m_encodingButton);
    for (const EncodingChoice &choice : encodingChoices) {
        const QString label = QString::fromLatin1(choice.label);
        encodings->addAction(QString::fromLatin1(choice.name), this,
                             [this, label] { reopen(label); });
    }
    m_encodingButton->setMenu(encodings);
    m_encodingButton->setToolTip(tr("Read the file again with another encoding"));
    auto *languageMenu = new QMenu(m_languageButton);
    languageMenu->addAction(tr("Plain Text"), this, [this] { setLanguage({}); });
    languageMenu->addSeparator();
    for (const QString &language : languages())
        languageMenu->addAction(language, this, [this, language] { setLanguage(language); });
    m_languageButton->setMenu(languageMenu);
    m_languageButton->setToolTip(tr("Syntax colors"));

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_header);
    layout->addWidget(m_editor, 1);
    layout->addWidget(m_findBar);
    layout->addWidget(m_statusLine);
    layout->addWidget(m_statusRow);

    setupEditor();
    m_editor->installEventFilter(this);
    setFocusProxy(m_editor);
    connect(m_editor, &ScintillaEditBase::updateUi, this, [this] { updateStatus(); });
    connect(m_editor, &ScintillaEditBase::savePointChanged, this, [this] { updateHeader(); });
    connect(m_editor, &ScintillaEditBase::linesAdded, this, [this] { updateLineNumberWidth(); });
    applyTheme();
    connect(ThemeManager::instance(), &ThemeManager::changed, this, &EditorView::applyTheme);
}

EditorView::~EditorView()
{
    if (m_call)
        m_call->cancel();
}

void EditorView::setupEditor()
{
    m_editor->send(SCI_SETCODEPAGE, SC_CP_UTF8);
    m_editor->send(SCI_SETSCROLLWIDTH, 1);
    m_editor->send(SCI_SETSCROLLWIDTHTRACKING, 1);
    m_editor->send(SCI_SETTABWIDTH, 4);
    m_editor->send(SCI_SETINDENTATIONGUIDES, SC_IV_LOOKBOTH);
    m_editor->send(SCI_SETMULTIPLESELECTION, 1);
    m_editor->send(SCI_SETADDITIONALSELECTIONTYPING, 1);
    m_editor->send(SCI_SETMULTIPASTE, SC_MULTIPASTE_EACH);
    m_editor->send(SCI_SETVIRTUALSPACEOPTIONS, SCVS_RECTANGULARSELECTION);
    m_editor->send(SCI_SETENDATLASTLINE, 0);
    m_editor->send(SCI_SETCARETLINEVISIBLEALWAYS, 1);

    // Margins: line numbers, then folding.
    m_editor->send(SCI_SETMARGINTYPEN, 0, SC_MARGIN_NUMBER);
    m_editor->send(SCI_SETMARGINTYPEN, 1, SC_MARGIN_SYMBOL);
    m_editor->send(SCI_SETMARGINWIDTHN, 1, 0);
    m_editor->send(SCI_SETMARGINTYPEN, 2, SC_MARGIN_SYMBOL);
    m_editor->send(SCI_SETMARGINMASKN, 2, SC_MASK_FOLDERS);
    m_editor->send(SCI_SETMARGINSENSITIVEN, 2, 1);
    m_editor->send(SCI_SETMARGINWIDTHN, 2, 14);
    m_editor->send(SCI_SETAUTOMATICFOLD,
                   SC_AUTOMATICFOLD_SHOW | SC_AUTOMATICFOLD_CLICK | SC_AUTOMATICFOLD_CHANGE);
    m_editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDEROPEN, SC_MARK_BOXMINUS);
    m_editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDER, SC_MARK_BOXPLUS);
    m_editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDERSUB, SC_MARK_VLINE);
    m_editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDERTAIL, SC_MARK_LCORNER);
    m_editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDEREND, SC_MARK_BOXPLUSCONNECTED);
    m_editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDEROPENMID, SC_MARK_BOXMINUSCONNECTED);
    m_editor->send(SCI_MARKERDEFINE, SC_MARKNUM_FOLDERMIDTAIL, SC_MARK_TCORNER);
    setupKeys();
}

void EditorView::setupKeys()
{
    const auto assign = [this](int key, int modifiers, int command) {
        m_editor->send(SCI_ASSIGNCMDKEY, uptr_t(key + (modifiers << 16)), command);
    };
    const auto clear = [this](int key, int modifiers) {
        m_editor->send(SCI_CLEARCMDKEY, uptr_t(key + (modifiers << 16)));
    };
    // The menu's commands take these keys (Ctrl+D, Ctrl+L, Ctrl+/, Ctrl+[
    // and ]); without the window, they do nothing rather than something else.
    for (const int key : {'D', 'L', '/', '[', ']'}) {
        clear(key, SCMOD_CTRL);
        clear(key, SCMOD_CTRL | SCMOD_SHIFT);
    }
    assign('Z', SCMOD_CTRL | SCMOD_SHIFT, SCI_REDO);
#ifdef Q_OS_MACOS
    // Qt reports Cmd as Ctrl: here SCMOD_CTRL is Cmd and SCMOD_ALT Option.
    // Scintilla never sees the Control key (see eventFilter()).
    constexpr int Cmd = SCMOD_CTRL;
    constexpr int Option = SCMOD_ALT;
    constexpr int Shift = SCMOD_SHIFT;
    assign(SCK_LEFT, Option, SCI_WORDLEFT);
    assign(SCK_RIGHT, Option, SCI_WORDRIGHTEND);
    assign(SCK_LEFT, Option | Shift, SCI_WORDLEFTEXTEND);
    assign(SCK_RIGHT, Option | Shift, SCI_WORDRIGHTENDEXTEND);
    assign(SCK_LEFT, Cmd, SCI_VCHOME);
    assign(SCK_RIGHT, Cmd, SCI_LINEEND);
    assign(SCK_LEFT, Cmd | Shift, SCI_VCHOMEEXTEND);
    assign(SCK_RIGHT, Cmd | Shift, SCI_LINEENDEXTEND);
    assign(SCK_UP, Cmd, SCI_DOCUMENTSTART);
    assign(SCK_DOWN, Cmd, SCI_DOCUMENTEND);
    assign(SCK_UP, Cmd | Shift, SCI_DOCUMENTSTARTEXTEND);
    assign(SCK_DOWN, Cmd | Shift, SCI_DOCUMENTENDEXTEND);
    assign(SCK_BACK, Option, SCI_DELWORDLEFT);
    assign(SCK_DELETE, Option, SCI_DELWORDRIGHT);
    assign(SCK_BACK, Cmd, SCI_DELLINELEFT);
    assign(SCK_DELETE, Cmd, SCI_DELLINERIGHT);
    assign(SCK_LEFT, Option | Shift | Cmd, SCI_CHARLEFTRECTEXTEND);
    assign(SCK_RIGHT, Option | Shift | Cmd, SCI_CHARRIGHTRECTEXTEND);
    assign(SCK_UP, Option | Shift | Cmd, SCI_LINEUPRECTEXTEND);
    assign(SCK_DOWN, Option | Shift | Cmd, SCI_LINEDOWNRECTEXTEND);
#endif
}

void EditorView::applySyntaxColors()
{
    applySyntax(m_editor, m_language, ThemeManager::instance()->theme(),
                QFontDatabase::systemFont(QFontDatabase::FixedFont));
    updateLineNumberWidth();
}

void EditorView::applyTheme()
{
    const ThemeManager *themes = ThemeManager::instance();
    const auto setColor = [themes](QWidget *widget, QPalette::ColorRole role, ThemeColor color) {
        QPalette colors = widget->palette();
        colors.setColor(role, themes->color(color));
        widget->setPalette(colors);
    };
    setColor(m_header, QPalette::Window,
             m_file.asRoot ? ThemeColor::RootPathBarBackground
                           : ThemeColor::PathBarActiveBackground);
    setColor(m_headerMode, QPalette::WindowText,
             m_file.asRoot ? ThemeColor::RootText : ThemeColor::PathBarActiveHost);
    setColor(m_headerPath, QPalette::WindowText, ThemeColor::PathBarActiveText);
    setColor(m_headerState, QPalette::WindowText, ThemeColor::PanelMarkedText);
    setColor(m_statusLine, QPalette::Window, ThemeColor::WindowBorder);
    for (QWidget *widget : std::initializer_list<QWidget *>{m_keys, m_position, m_lineEnding})
        setColor(widget, QPalette::WindowText, ThemeColor::WindowMutedText);
    const QString flat =
        QStringLiteral("QToolButton { border: none; background: transparent; color: %1; "
                       "padding: 2px 4px; } QToolButton:hover { color: %2; } "
                       "QToolButton::menu-indicator { image: none; }")
            .arg(themes->color(ThemeColor::WindowMutedText).name(),
                 themes->color(ThemeColor::WindowText).name());
    for (QToolButton *button : {m_encodingButton, m_languageButton})
        button->setStyleSheet(flat);
    showFindStatus(m_findStatus->text(), m_findFailed);
    applySyntaxColors();
    updateHeader();
    updateStatus();
}

void EditorView::open(const File &file, bool edit, const QString &encoding, bool create)
{
    if (m_call)
        m_call->cancel();
    m_file = file;
    m_editing = edit;
    m_encoding = encoding;
    m_create = create;
    m_new = false;
    m_loaded = false;
    m_editor->send(SCI_SETREADONLY, 0);
    m_editor->send(SCI_CLEARALL);
    m_editor->send(SCI_EMPTYUNDOBUFFER);
    applyTheme();
    // The viewer shows binary files as they are.
    read(!edit);
}

void EditorView::read(bool allowBinary)
{
    ipc::FileReadRequest read;
    read.setConnectionId(m_file.connectionId);
    read.setDir(m_file.dir);
    read.setName(m_file.name);
    read.setEncoding(m_encoding);
    read.setMaxSize(MaxSize);
    read.setAllowBinary(allowBinary);
    ipc::Request request;
    request.setFileRead(read);
    CoreCall *call = m_core->call(request);
    m_call = call;
    m_editor->send(SCI_SETUNDOCOLLECTION, 0);
    connect(call, &CoreCall::eventReceived, this, [this](const ipc::Event &event) {
        if (event.hasFileReadStarted()) {
            const ipc::FileReadStarted &started = event.fileReadStarted();
            m_path = started.path();
            m_size = qint64(started.size());
            m_modifiedMs = started.modifiedUnixMs();
            m_fileId = started.fileId();
            m_encoding = started.encoding();
            m_bom = started.bom();
            m_binary = started.binary();
            m_editor->send(SCI_ALLOCATE, sptr_t(m_size + 1));
            updateHeader();
        } else if (event.hasFileReadPage()) {
            const QByteArray data = event.fileReadPage().data();
            m_editor->send(SCI_APPENDTEXT, uptr_t(data.size()), sptr_t(data.constData()));
        }
    });
    connect(call, &CoreCall::finished, this, [this, allowBinary](const ipc::Response &response) {
        m_call = nullptr;
        if (response.hasError())
            onReadFinished(response.error().code(), response.error().message(), allowBinary);
        else
            onReadFinished({}, {}, allowBinary);
    });
}

void EditorView::onReadFinished(const QString &code, const QString &message, bool allowBinary)
{
    m_editor->send(SCI_SETUNDOCOLLECTION, 1);
    if (code.isEmpty()) {
        finishLoading();
        return;
    }
    if (code == QLatin1String("not_found") && m_create) {
        startNewFile();
        return;
    }
    if (code == QLatin1String("binary") && !allowBinary) {
        ask(tr("“%1” looks like a binary file. Editing it can damage it. Open it anyway?")
                .arg(m_file.name),
            tr("Open"), {}, [this](Answer answer) {
                if (answer == Answer::Yes)
                    read(true);
                else
                    emit closed();
            });
        return;
    }
    QString text;
    if (code == QLatin1String("too_big"))
        text = tr("“%1” is too big for the built-in viewer and editor (the limit is %2).")
                   .arg(m_file.name, QLocale().formattedDataSize(MaxSize));
    else if (code == QLatin1String("not_found"))
        text = tr("“%1” does not exist any more.").arg(m_file.name);
    else if (code == QLatin1String("permission_denied"))
        text = tr("You may not read “%1”.").arg(m_file.name);
    else if (code == QLatin1String("is_a_directory"))
        text = tr("“%1” is a folder.").arg(m_file.name);
    else if (code == QLatin1String("cancelled"))
        return;
    else if (code == QLatin1String("connection_lost") || code == CoreClient::CodeCoreLost ||
             code == CoreClient::CodeNotReady)
        text = ConnectionManager::errorText(code, message);
    else
        text = tr("Could not read “%1”: %2").arg(m_file.name, message);
    emit failed(text);
}

void EditorView::startNewFile()
{
    m_new = true;
    // The core joins local paths with the system's separators; server and
    // root panel paths always use "/".
    m_path = m_file.connectionId == 0
                 ? QDir::toNativeSeparators(QDir(m_file.dir).filePath(m_file.name))
                 : m_file.dir + (m_file.dir.endsWith(u'/') ? QString() : QStringLiteral("/")) +
                       m_file.name;
    m_size = 0;
    m_modifiedMs = 0;
    m_fileId.clear();
    if (m_encoding.isEmpty())
        m_encoding = QStringLiteral("utf-8");
    m_bom = false;
    m_binary = false;
    finishLoading();
}

void EditorView::finishLoading()
{
    m_loaded = true;
    m_editor->send(SCI_EMPTYUNDOBUFFER);
    m_editor->send(SCI_SETSAVEPOINT);

    // The file's own line endings and indentation are kept for new lines.
    const auto *text = reinterpret_cast<const char *>(m_editor->send(SCI_GETCHARACTERPOINTER));
    const QByteArrayView start(text, qMin<qint64>(m_editor->send(SCI_GETLENGTH), 64 << 10));
    const qsizetype newline = start.indexOf('\n');
    const qsizetype carriage = start.indexOf('\r');
    int eol = SC_EOL_LF;
    if (carriage >= 0 && (newline < 0 || carriage < newline))
        eol = carriage + 1 == newline ? SC_EOL_CRLF : SC_EOL_CR;
#ifdef Q_OS_WIN
    else if (newline < 0)
        eol = SC_EOL_CRLF;
#endif
    m_editor->send(SCI_SETEOLMODE, eol);
    const qsizetype tabs = start.count("\n\t");
    const qsizetype spaces = start.count("\n  ");
    m_editor->send(SCI_SETUSETABS, tabs > spaces ? 1 : 0);

    if (m_size <= MaxSyntaxSize && !m_binary) {
        const qsizetype end = start.indexOf('\n');
        m_language =
            languageForFile(m_file.name, start.first(end < 0 ? start.size() : end).toByteArray());
    } else {
        m_language.clear();
    }
    applySyntaxColors();

    if (m_restoreLine >= 0) {
        m_editor->send(SCI_GOTOLINE, m_restoreLine);
        m_editor->send(SCI_SETFIRSTVISIBLELINE, m_restoreFirstLine);
        m_restoreLine = -1;
    } else {
        m_editor->send(SCI_GOTOPOS, 0);
    }
    m_editor->send(SCI_SETREADONLY, m_editing ? 0 : 1);
    updateHeader();
    updateStatus();
}

bool EditorView::isModified() const
{
    return m_editor->send(SCI_GETMODIFY) != 0;
}

QByteArray EditorView::text() const
{
    const auto *data = reinterpret_cast<const char *>(m_editor->send(SCI_GETCHARACTERPOINTER));
    return QByteArray(data, qsizetype(m_editor->send(SCI_GETLENGTH)));
}

void EditorView::setLanguage(const QString &language)
{
    m_language = language;
    applySyntaxColors();
    updateStatus();
}

void EditorView::startEditing()
{
    if (m_editing || !m_loaded)
        return;
    auto edit = [this] {
        m_editing = true;
        m_editor->send(SCI_SETREADONLY, 0);
        m_editor->send(SCI_SETWRAPMODE, SC_WRAP_NONE);
        updateHeader();
        updateStatus();
        emit modeChanged();
    };
    if (!m_binary) {
        edit();
        return;
    }
    ask(tr("“%1” looks like a binary file. Editing it can damage it. Edit it anyway?")
            .arg(m_file.name),
        tr("Edit"), {}, [edit](Answer answer) {
            if (answer == Answer::Yes)
                edit();
        });
}

void EditorView::reopen(const QString &encoding)
{
    if (!m_loaded || m_saving)
        return;
    // Nothing to read yet: the encoding is for the first save.
    if (m_new) {
        m_encoding = encoding;
        m_bom = false;
        updateStatus();
        return;
    }
    auto go = [this, encoding] {
        m_restoreLine = m_editor->send(SCI_LINEFROMPOSITION, m_editor->send(SCI_GETCURRENTPOS));
        m_restoreFirstLine = m_editor->send(SCI_GETFIRSTVISIBLELINE);
        open(m_file, m_editing, encoding);
    };
    if (!isModified()) {
        go();
        return;
    }
    ask(tr("Reading “%1” again loses your changes.").arg(m_file.name), tr("Read Again"), {},
        [go](Answer answer) {
            if (answer == Answer::Yes)
                go();
        });
}

void EditorView::save()
{
    if (!m_editing || !m_loaded || m_saving)
        return;
    startSave(false);
}

void EditorView::startSave(bool overwrite)
{
    m_saving = true;
    m_editor->send(SCI_SETREADONLY, 1);
    m_saveText = text();
    m_saveOffset = 0;
    updateHeader();

    ipc::FileWriteRequest write;
    write.setConnectionId(m_file.connectionId);
    write.setPath(m_path);
    write.setEncoding(m_encoding);
    write.setBom(m_bom);
    write.setSize(quint64(m_saveText.size()));
    write.setExpectSize(quint64(m_size));
    write.setExpectModifiedUnixMs(m_modifiedMs);
    write.setExpectFileId(m_fileId);
    write.setOverwrite(overwrite);
    write.setCreate(m_new && !overwrite);
    write.setAllowUnsafeFolder(m_unsafeFolderOk);
    ipc::Request request;
    request.setFileWrite(write);
    CoreCall *call = m_core->call(request);
    m_call = call;
    const quint64 writeId = call->id();
    connect(call, &CoreCall::eventReceived, this, [this, writeId](const ipc::Event &event) {
        if (event.hasFileWriteNeed())
            sendNextPart(writeId);
    });
    connect(call, &CoreCall::finished, this, [this, overwrite](const ipc::Response &response) {
        m_call = nullptr;
        if (response.hasFileWrite()) {
            m_size = qint64(response.fileWrite().size());
            m_modifiedMs = response.fileWrite().modifiedUnixMs();
            m_fileId = response.fileWrite().fileId();
            onSaveFinished(true, {}, {}, overwrite);
        } else {
            onSaveFinished(false, response.error().code(), response.error().message(), overwrite);
        }
    });
}

void EditorView::sendNextPart(quint64 writeId)
{
    ipc::FileWriteDataRequest data;
    data.setWriteId(writeId);
    data.setData(m_saveText.mid(m_saveOffset, SavePartSize));
    m_saveOffset += SavePartSize;
    ipc::Request request;
    request.setFileWriteData(data);
    CoreCall *call = m_core->call(request);
    connect(call, &CoreCall::finished, this, [this](const ipc::Response &response) {
        // The write would wait for this part forever. A cancelled call
        // reports nothing, so the save ends here.
        if (response.hasError() && m_saving && m_call) {
            m_call->cancel();
            m_call = nullptr;
            onSaveFinished(false, response.error().code(), response.error().message(), false);
        }
    });
}

void EditorView::onSaveFinished(bool ok, const QString &code, const QString &message,
                                bool overwrite)
{
    m_saving = false;
    m_saveText.clear();
    m_editor->send(SCI_SETREADONLY, 0);
    if (ok) {
        m_new = false;
        m_editor->send(SCI_SETSAVEPOINT);
        updateHeader();
        emit saved();
        if (m_closeAfterSave)
            emit closed();
        return;
    }
    const bool closeAfterSave = m_closeAfterSave;
    m_closeAfterSave = false;
    updateHeader();
    if (closeAfterSave)
        emit closeCancelled();
    if (code == QLatin1String("changed")) {
        ask(tr("“%1” was changed or deleted since it was opened. Save your text over it anyway?")
                .arg(m_file.name),
            tr("Overwrite"), {}, [this, closeAfterSave](Answer answer) {
                if (answer == Answer::Yes) {
                    m_closeAfterSave = closeAfterSave;
                    startSave(true);
                }
            });
        return;
    }
    if (code == QLatin1String("exists")) {
        ask(tr("“%1” was created by someone else since the editor opened. Save your text over "
               "it anyway?")
                .arg(m_file.name),
            tr("Overwrite"), {}, [this, closeAfterSave](Answer answer) {
                if (answer == Answer::Yes) {
                    m_closeAfterSave = closeAfterSave;
                    startSave(true);
                }
            });
        return;
    }
    if (code == QLatin1String("unsafe_folder")) {
        ask(tr("This panel works as root, and %1. They could swap a folder there for a link, and "
               "DirHatch would save as root over another file.\n\nSave “%2” anyway? Do it only if "
               "you trust them.")
                .arg(message, m_file.name),
            tr("Save Anyway"), {}, [this, closeAfterSave, overwrite](Answer answer) {
                if (answer == Answer::Yes) {
                    m_unsafeFolderOk = true;
                    m_closeAfterSave = closeAfterSave;
                    startSave(overwrite);
                }
            });
        return;
    }
    if (code == QLatin1String("unsupported_character")) {
        ask(tr("The text has characters that %1 cannot store. Save it as UTF-8 instead?")
                .arg(encodingName(m_encoding)),
            tr("Save as UTF-8"), {}, [this, closeAfterSave](Answer answer) {
                if (answer == Answer::Yes) {
                    m_encoding = QStringLiteral("utf-8");
                    m_bom = false;
                    m_closeAfterSave = closeAfterSave;
                    startSave(false);
                    updateStatus();
                }
            });
        return;
    }
    QString text;
    if (code == QLatin1String("permission_denied"))
        text = tr("You may not change “%1”.").arg(m_file.name);
    else if (code == QLatin1String("connection_lost") || code == CoreClient::CodeCoreLost ||
             code == CoreClient::CodeNotReady)
        text = ConnectionManager::errorText(code, message);
    else
        text = tr("Could not save “%1”: %2").arg(m_file.name, message);
    auto *box = new QMessageBox(QMessageBox::Warning, tr("Save"), text, QMessageBox::Ok, this);
    box->setTextFormat(Qt::PlainText);
    box->setAttribute(Qt::WA_DeleteOnClose);
    box->open();
}

void EditorView::requestClose()
{
    if (m_saving) {
        m_closeAfterSave = true;
        return;
    }
    if (m_call)
        m_call->cancel();
    if (!m_editing || !m_loaded || !isModified()) {
        emit closed();
        return;
    }
    ask(tr("Save the changes to “%1”?").arg(m_file.name), tr("Save"), tr("Don't Save"),
        [this](Answer answer) {
            if (answer == Answer::Yes) {
                m_closeAfterSave = true;
                save();
            } else if (answer == Answer::No) {
                emit closed();
            } else {
                emit closeCancelled();
            }
        });
}

void EditorView::closeFindOrView()
{
    if (m_findBar->isVisible())
        hideFind();
    else
        requestClose();
}

void EditorView::ask(const QString &text, const QString &yes, const QString &no,
                     std::function<void(Answer)> done)
{
    auto *box =
        new QMessageBox(QMessageBox::Question, windowTitle(), text, QMessageBox::NoButton, this);
    box->setTextFormat(Qt::PlainText);
    box->setAttribute(Qt::WA_DeleteOnClose);
    QPushButton *yesButton = box->addButton(yes, QMessageBox::AcceptRole);
    QPushButton *noButton =
        no.isEmpty() ? nullptr : box->addButton(no, QMessageBox::DestructiveRole);
    box->addButton(QMessageBox::Cancel);
    box->setDefaultButton(yesButton);
    connect(box, &QMessageBox::finished, this, [this, box, yesButton, noButton, done] {
        QAbstractButton *clicked = box->clickedButton();
        done(clicked == yesButton              ? Answer::Yes
             : noButton && clicked == noButton ? Answer::No
                                               : Answer::Cancel);
        if (isVisible())
            m_editor->setFocus();
    });
    box->open();
}

void EditorView::showFind(bool replace)
{
    m_replaceRow->setVisible(replace && m_editing);
    const sptr_t start = m_editor->send(SCI_GETSELECTIONSTART);
    const sptr_t end = m_editor->send(SCI_GETSELECTIONEND);
    if (end > start && end - start < 200) {
        const QByteArray selected = text().mid(start, end - start);
        if (!selected.contains('\n'))
            m_findEdit->setText(QString::fromUtf8(selected));
    }
    m_findBar->show();
    m_findStatus->clear();
    m_findEdit->setFocus();
    m_findEdit->selectAll();
}

void EditorView::hideFind()
{
    m_findBar->hide();
    m_replaceRow->hide();
    m_editor->setFocus();
}

void EditorView::showFindStatus(const QString &text, bool failed)
{
    m_findFailed = failed;
    QPalette colors = m_findStatus->palette();
    colors.setColor(QPalette::WindowText,
                    ThemeManager::instance()->color(failed ? ThemeColor::ErrorText
                                                           : ThemeColor::WindowMutedText));
    m_findStatus->setPalette(colors);
    m_findStatus->setText(text);
}

bool EditorView::findNext(bool forward)
{
    const QByteArray needle = m_findEdit->text().toUtf8();
    if (needle.isEmpty())
        return false;
    setSearchFlags();
    const sptr_t length = m_editor->send(SCI_GETLENGTH);
    const sptr_t start = m_editor->send(SCI_GETSELECTIONSTART);
    const sptr_t end = m_editor->send(SCI_GETSELECTIONEND);
    auto search = [&](sptr_t from, sptr_t to) {
        // A range from a higher to a lower position searches backwards.
        m_editor->send(SCI_SETTARGETRANGE, uptr_t(from), to);
        return m_editor->send(SCI_SEARCHINTARGET, uptr_t(needle.size()),
                              sptr_t(needle.constData()));
    };
    sptr_t found = forward ? search(end, length) : search(start, 0);
    bool wrapped = false;
    if (found < 0) {
        found = forward ? search(0, end) : search(length, start);
        wrapped = found >= 0;
    }
    if (found < 0) {
        showFindStatus(tr("Not found"), true);
        return false;
    }
    const sptr_t foundEnd = m_editor->send(SCI_GETTARGETEND);
    m_editor->send(SCI_ENSUREVISIBLEENFORCEPOLICY, m_editor->send(SCI_LINEFROMPOSITION, found));
    m_editor->send(SCI_SETSEL, found, foundEnd);
    showFindStatus(wrapped ? tr("Wrapped around") : QString(), false);
    return true;
}

bool EditorView::eventFilter(QObject *watched, QEvent *event)
{
    const bool field = watched == m_findEdit || watched == m_replaceEdit;
    if (event->type() == QEvent::ShortcutOverride && field) {
        // Esc closes the find bar, not the view (a menu shortcut).
        if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Escape) {
            event->accept();
            return true;
        }
    }
    if (event->type() != QEvent::KeyPress)
        return QWidget::eventFilter(watched, event);
    auto *key = static_cast<QKeyEvent *>(event);
    const auto mods = key->modifiers() & ~Qt::KeypadModifier;

    if (field) {
        if (key->key() == Qt::Key_Escape) {
            hideFind();
            return true;
        }
        if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter) {
            if (watched == m_replaceEdit)
                replaceNext();
            else
                findNext(!(mods & Qt::ShiftModifier));
            return true;
        }
    }
#ifdef Q_OS_MACOS
    // Scintilla ignores keys with the Control key: the Mac text field ones.
    if (watched == m_editor && (mods & ~Qt::ShiftModifier) == PhysicalControl) {
        const bool shift = mods & Qt::ShiftModifier;
        int command = 0;
        if (key->key() == Qt::Key_A)
            command = shift ? SCI_VCHOMEEXTEND : SCI_VCHOME;
        else if (key->key() == Qt::Key_E)
            command = shift ? SCI_LINEENDEXTEND : SCI_LINEEND;
        else if (key->key() == Qt::Key_K && !shift && m_editing)
            command = SCI_DELLINERIGHT;
        if (command) {
            m_editor->send(command);
            return true;
        }
    }
#endif

    if (key->key() == Qt::Key_F10 && mods == Qt::NoModifier) {
        requestClose();
        return true;
    }
    if (watched == m_editor && key->key() == Qt::Key_Escape && mods == Qt::NoModifier) {
        closeFindOrView();
        return true;
    }
    if (!m_editing && key->key() == Qt::Key_F3 && mods == Qt::NoModifier) {
        requestClose();
        return true;
    }
    if (!m_editing && key->key() == Qt::Key_F4 && mods == Qt::NoModifier) {
        startEditing();
        return true;
    }
    if (key->key() == Qt::Key_F2 && mods == Qt::NoModifier) {
        if (m_editing)
            save();
        else
            toggleWrap();
        return true;
    }
    if (key->matches(QKeySequence::Save)) {
        save();
        return true;
    }
    if ((key->key() == Qt::Key_F7 && mods == Qt::NoModifier) || key->matches(QKeySequence::Find)) {
        showFind();
        return true;
    }
    if (key->matches(QKeySequence::FindNext) || key->matches(QKeySequence::FindPrevious)) {
        if (m_findEdit->text().isEmpty())
            showFind();
        else
            findNext(key->matches(QKeySequence::FindNext));
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void EditorView::setSearchFlags()
{
    int flags = 0;
    if (m_matchCase->isChecked())
        flags |= SCFIND_MATCHCASE;
    if (m_wholeWord->isChecked())
        flags |= SCFIND_WHOLEWORD;
    m_editor->send(SCI_SETSEARCHFLAGS, flags);
}

void EditorView::replaceNext()
{
    const QByteArray needle = m_findEdit->text().toUtf8();
    if (!m_editing || !m_loaded || m_saving || needle.isEmpty())
        return;
    // The selection is replaced only if it is a match.
    setSearchFlags();
    const sptr_t start = m_editor->send(SCI_GETSELECTIONSTART);
    const sptr_t end = m_editor->send(SCI_GETSELECTIONEND);
    m_editor->send(SCI_SETTARGETRANGE, uptr_t(start), end);
    if (end > start &&
        m_editor->send(SCI_SEARCHINTARGET, uptr_t(needle.size()), sptr_t(needle.constData())) ==
            start &&
        m_editor->send(SCI_GETTARGETEND) == end) {
        const QByteArray with = m_replaceEdit->text().toUtf8();
        m_editor->send(SCI_REPLACETARGET, uptr_t(with.size()), sptr_t(with.constData()));
        m_editor->send(SCI_SETSEL, start, m_editor->send(SCI_GETTARGETEND));
    }
    findNext(true);
}

int EditorView::replaceAll()
{
    const QByteArray needle = m_findEdit->text().toUtf8();
    if (!m_editing || !m_loaded || m_saving || needle.isEmpty())
        return 0;
    setSearchFlags();
    const QByteArray with = m_replaceEdit->text().toUtf8();
    int count = 0;
    sptr_t from = 0;
    m_editor->send(SCI_BEGINUNDOACTION);
    for (;;) {
        m_editor->send(SCI_SETTARGETRANGE, uptr_t(from), m_editor->send(SCI_GETLENGTH));
        if (m_editor->send(SCI_SEARCHINTARGET, uptr_t(needle.size()), sptr_t(needle.constData())) <
            0)
            break;
        m_editor->send(SCI_REPLACETARGET, uptr_t(with.size()), sptr_t(with.constData()));
        from = m_editor->send(SCI_GETTARGETEND);
        ++count;
    }
    m_editor->send(SCI_ENDUNDOACTION);
    showFindStatus(tr("Replaced %n", nullptr, count), false);
    return count;
}

void EditorView::saveAs()
{
    if (!m_editing || !m_loaded || m_saving)
        return;
    bool ok = false;
    const QString typed =
        QInputDialog::getText(this, tr("Save As"),
                              tr("Name, or a path in the same place (this computer or this "
                                 "server):"),
                              QLineEdit::Normal, m_file.name, &ok)
            .trimmed();
    if (!ok || typed.isEmpty())
        return;
    // Local files on this computer (not as root): the system's paths. Else
    // "/" paths on the server or through the root shell.
    const bool local = m_file.connectionId == 0;
    QString path =
        local ? QDir(QDir::fromNativeSeparators(m_file.dir))
                    .absoluteFilePath(QDir::fromNativeSeparators(typed))
        : typed.startsWith(u'/')
            ? typed
            : m_file.dir + (m_file.dir.endsWith(u'/') ? QString() : QStringLiteral("/")) + typed;
    path = QDir::cleanPath(path);
    const qsizetype cut = path.lastIndexOf(u'/');
    const QString name = path.mid(cut + 1);
    QString dir = cut <= 0 ? QStringLiteral("/") : path.left(cut);
    if (dir.endsWith(u':'))
        dir += u'/'; // a Windows drive
    if (name.isEmpty() || name == QLatin1String(".") || name == QLatin1String("..")) {
        auto *box =
            new QMessageBox(QMessageBox::Warning, tr("Save As"),
                            tr("“%1” is not a file name.").arg(typed), QMessageBox::Ok, this);
        box->setTextFormat(Qt::PlainText);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
        return;
    }
    if (dir == QDir::cleanPath(QDir::fromNativeSeparators(m_file.dir)) && name == m_file.name) {
        save();
        return;
    }
    m_file.dir = local ? QDir::toNativeSeparators(dir) : dir;
    m_file.name = name;
    m_path = local ? QDir::toNativeSeparators(path) : path;
    // A new file: the save creates it, or asks before it replaces one.
    m_new = true;
    m_size = 0;
    m_modifiedMs = 0;
    m_fileId.clear();
    m_unsafeFolderOk = false;
    if (m_language.isEmpty() && !m_binary)
        setLanguage(languageForFile(name));
    updateHeader();
    startSave(false);
}

void EditorView::reload()
{
    reopen(m_encoding);
}

void EditorView::goToLine()
{
    if (!m_loaded)
        return;
    const int lines = int(m_editor->send(SCI_GETLINECOUNT));
    const int current =
        int(m_editor->send(SCI_LINEFROMPOSITION, m_editor->send(SCI_GETCURRENTPOS))) + 1;
    bool ok = false;
    const int line = QInputDialog::getInt(this, tr("Go to Line"), tr("Line (1–%1):").arg(lines),
                                          current, 1, lines, 1, &ok);
    if (!ok)
        return;
    m_editor->send(SCI_ENSUREVISIBLEENFORCEPOLICY, line - 1);
    m_editor->send(SCI_GOTOLINE, line - 1);
    m_editor->setFocus();
}

void EditorView::toggleWrap()
{
    const bool wrap = m_editor->send(SCI_GETWRAPMODE) == SC_WRAP_NONE;
    m_editor->send(SCI_SETWRAPMODE, wrap ? SC_WRAP_WORD : SC_WRAP_NONE);
    updateStatus();
}

void EditorView::chooseEncoding()
{
    if (m_loaded && m_encodingButton->isVisible())
        m_encodingButton->showMenu();
}

std::pair<qint64, qint64> EditorView::selectedLines() const
{
    const sptr_t start = m_editor->send(SCI_GETSELECTIONSTART);
    const sptr_t end = m_editor->send(SCI_GETSELECTIONEND);
    const sptr_t first = m_editor->send(SCI_LINEFROMPOSITION, start);
    sptr_t last = m_editor->send(SCI_LINEFROMPOSITION, end);
    // A selection that ends at a line start does not take that line.
    if (last > first && m_editor->send(SCI_POSITIONFROMLINE, last) == end)
        --last;
    return {first, last};
}

void EditorView::toggleComment()
{
    if (!m_editing || !m_loaded)
        return;
    const QByteArray token = lineComment(m_language).toUtf8();
    if (token.isEmpty()) {
        QApplication::beep();
        return;
    }
    const auto [first, last] = selectedLines();
    const auto commentedAt = [this, &token](sptr_t pos) {
        for (qsizetype i = 0; i < token.size(); ++i) {
            if (m_editor->send(SCI_GETCHARAT, uptr_t(pos + i)) != token[i])
                return false;
        }
        return true;
    };
    // Comment the lines unless all of them (but blank ones) are comments.
    bool uncomment = true;
    bool anyText = false;
    sptr_t indent = -1;
    for (sptr_t line = first; line <= last; ++line) {
        const sptr_t textStart = m_editor->send(SCI_GETLINEINDENTPOSITION, line);
        if (textStart == m_editor->send(SCI_GETLINEENDPOSITION, line))
            continue;
        anyText = true;
        uncomment = uncomment && commentedAt(textStart);
        const sptr_t column = m_editor->send(SCI_GETLINEINDENTATION, line);
        indent = indent < 0 ? column : std::min(indent, column);
    }
    if (!anyText)
        return;
    m_editor->send(SCI_BEGINUNDOACTION);
    // From the last line up: earlier positions stay valid.
    for (sptr_t line = last; line >= first; --line) {
        const sptr_t textStart = m_editor->send(SCI_GETLINEINDENTPOSITION, line);
        if (textStart == m_editor->send(SCI_GETLINEENDPOSITION, line))
            continue;
        if (uncomment) {
            sptr_t length = token.size();
            if (m_editor->send(SCI_GETCHARAT, uptr_t(textStart + length)) == ' ')
                ++length;
            m_editor->send(SCI_DELETERANGE, uptr_t(textStart), length);
        } else {
            const QByteArray insert = token + ' ';
            m_editor->send(SCI_INSERTTEXT, uptr_t(m_editor->send(SCI_FINDCOLUMN, line, indent)),
                           sptr_t(insert.constData()));
        }
    }
    m_editor->send(SCI_ENDUNDOACTION);
}

void EditorView::selectNextMatch()
{
    if (!m_loaded)
        return;
    m_editor->send(SCI_SETSEARCHFLAGS, SCFIND_MATCHCASE);
    m_editor->send(SCI_TARGETWHOLEDOCUMENT);
    m_editor->send(SCI_MULTIPLESELECTADDNEXT);
    m_editor->send(SCI_SCROLLCARET);
}

void EditorView::duplicateLines()
{
    if (m_editing && m_loaded)
        m_editor->send(SCI_SELECTIONDUPLICATE);
}

void EditorView::deleteLines()
{
    if (!m_editing || !m_loaded)
        return;
    const auto [first, last] = selectedLines();
    const sptr_t from = m_editor->send(SCI_POSITIONFROMLINE, first);
    const sptr_t to = last + 1 < m_editor->send(SCI_GETLINECOUNT)
                          ? m_editor->send(SCI_POSITIONFROMLINE, last + 1)
                          : m_editor->send(SCI_GETLENGTH);
    m_editor->send(SCI_DELETERANGE, uptr_t(from), to - from);
}

void EditorView::moveLines(bool up)
{
    if (m_editing && m_loaded)
        m_editor->send(up ? SCI_MOVESELECTEDLINESUP : SCI_MOVESELECTEDLINESDOWN);
}

void EditorView::selectLines()
{
    if (!m_loaded)
        return;
    const sptr_t start = m_editor->send(SCI_GETSELECTIONSTART);
    const sptr_t end = m_editor->send(SCI_GETSELECTIONEND);
    const sptr_t first = m_editor->send(SCI_LINEFROMPOSITION, start);
    sptr_t last = m_editor->send(SCI_LINEFROMPOSITION, end);
    const sptr_t from = m_editor->send(SCI_POSITIONFROMLINE, first);
    // Whole lines are selected already: take the next one too. Then the
    // selection ends at the start of the line after it.
    if (end > start && start == from && m_editor->send(SCI_POSITIONFROMLINE, last) == end)
        --last;
    const sptr_t to = last + 1 < m_editor->send(SCI_GETLINECOUNT)
                          ? m_editor->send(SCI_POSITIONFROMLINE, last + 1)
                          : m_editor->send(SCI_GETLENGTH);
    const sptr_t next = to < m_editor->send(SCI_GETLENGTH) && end == to
                            ? (last + 2 < m_editor->send(SCI_GETLINECOUNT)
                                   ? m_editor->send(SCI_POSITIONFROMLINE, last + 2)
                                   : m_editor->send(SCI_GETLENGTH))
                            : to;
    m_editor->send(SCI_SETSEL, from, next);
}

void EditorView::indentLines(bool indent)
{
    if (m_editing && m_loaded)
        m_editor->send(indent ? SCI_LINEINDENT : SCI_LINEDEDENT);
}

void EditorView::goToMatchingBracket()
{
    if (!m_loaded)
        return;
    const sptr_t pos = m_editor->send(SCI_GETCURRENTPOS);
    // The bracket after the cursor, or else the one before it.
    sptr_t match = m_editor->send(SCI_BRACEMATCH, uptr_t(pos), 0);
    if (match < 0 && pos > 0) {
        match = m_editor->send(SCI_BRACEMATCH, uptr_t(pos - 1), 0);
        if (match >= 0)
            ++match;
    }
    if (match < 0) {
        QApplication::beep();
        return;
    }
    m_editor->send(SCI_GOTOPOS, uptr_t(match));
}

void EditorView::movePage(bool down)
{
    m_editor->send(down ? SCI_PAGEDOWN : SCI_PAGEUP);
}

void EditorView::goToEdge(bool end)
{
    m_editor->send(end ? SCI_DOCUMENTEND : SCI_DOCUMENTSTART);
}

void EditorView::updateHeader()
{
    QString where = m_path.isEmpty() ? m_file.name : m_path;
    where.prepend(m_file.location);
    QString state;
    if (!m_loaded)
        state = tr("Loading…");
    else if (m_saving)
        state = tr("Saving…");
    else if (m_editing && isModified())
        state = tr("Modified");
    else if (m_new)
        state = tr("New file");
    m_headerMode->setText(m_editing ? tr("Edit:") : tr("View:"));
    m_headerPath->setText(where);
    m_headerState->setText(state);
    setWindowTitle(m_editing ? tr("Edit") : tr("View"));
}

void EditorView::updateStatus()
{
    const sptr_t pos = m_editor->send(SCI_GETCURRENTPOS);
    const sptr_t line = m_editor->send(SCI_LINEFROMPOSITION, pos);
    const sptr_t column = m_editor->send(SCI_GETCOLUMN, pos);
    m_position->setText(tr("Ln %1, Col %2").arg(line + 1).arg(column + 1));
    switch (m_editor->send(SCI_GETEOLMODE)) {
    case SC_EOL_CRLF:
        m_lineEnding->setText(QStringLiteral("CRLF"));
        break;
    case SC_EOL_CR:
        m_lineEnding->setText(QStringLiteral("CR"));
        break;
    default:
        m_lineEnding->setText(QStringLiteral("LF"));
        break;
    }
    QString encoding = m_encoding.isEmpty() ? QString() : encodingName(m_encoding);
    if (m_bom)
        encoding += tr(" with BOM");
    if (m_binary)
        encoding = tr("Binary");
    m_encodingButton->setText(encoding);
    m_encodingButton->setVisible(!encoding.isEmpty());
    m_languageButton->setText(m_language.isEmpty() ? tr("Plain Text") : m_language);

    const bool wrapped = m_editor->send(SCI_GETWRAPMODE) != SC_WRAP_NONE;
    // Each key in the accent color, then what it does.
    const QString key = QStringLiteral("<span style=\"color: %1; font-weight: 600\">%2</span> %3");
    const QString accent = ThemeManager::instance()->color(ThemeColor::WindowAccent).name();
    QStringList keys;
    const auto add = [&](const char *name, const QString &action) {
        keys.append(key.arg(accent, QLatin1String(name), action.toHtmlEscaped()));
    };
    add("F2", m_editing ? tr("Save") : wrapped ? tr("Unwrap") : tr("Wrap"));
    if (!m_editing)
        add("F4", tr("Edit"));
    add("F7", tr("Find"));
    add("Esc", tr("Close"));
    m_keys->setText(keys.join(QStringLiteral("&nbsp;&nbsp;&nbsp; ")));
}

void EditorView::updateLineNumberWidth()
{
    const sptr_t lines = m_editor->send(SCI_GETLINECOUNT);
    const QByteArray sample = '_' + QByteArray::number(qMax<sptr_t>(lines, 99));
    const sptr_t width =
        m_editor->send(SCI_TEXTWIDTH, STYLE_LINENUMBER, sptr_t(sample.constData()));
    m_editor->send(SCI_SETMARGINWIDTHN, 0, width + 4);
}

} // namespace dirhatch
