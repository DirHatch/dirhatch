// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QPointer>
#include <QWidget>

#include <functional>
#include <utility>

class QCheckBox;
class QLabel;
class QLineEdit;
class QToolButton;
class ScintillaEditBase;

namespace dirhatch {

class CoreCall;
class CoreClient;

// The built-in viewer (F3) and editor (F4, and Shift+F4 for a new file), on
// Scintilla (ADR-0015). It covers the panels; Esc or F10 closes it.
//
// The core reads the file (local, on a server, or as root) and sends it as
// UTF-8; the view never touches the disk. Saving sends the text back, and
// the core converts it to the file's encoding and replaces the file safely.
//
// Keys: the window's Editor menu has the commands and their keys (see
// MainWindow). The view itself handles F2 (save; line wrap in the viewer),
// F3 (close the viewer), F4 (edit), F7, Esc, and F10 too, for when it is
// used outside a window. Enter and Shift+Enter in the find field go to the
// next and previous match; Enter in the replace field replaces.
//
// On macOS the text keys are the Mac ones (Scintilla's own table is the
// Windows one): Option+arrows move by word, Cmd+arrows to the line or file
// start and end, Option+Backspace and Cmd+Backspace delete a word and to the
// line start, Control+A, E, and K work as in Mac text fields, and
// Option+Shift+Cmd+arrows select a column. Everywhere, Ctrl+Shift+Z
// (Cmd+Shift+Z) redoes, and Ctrl+D, Ctrl+L, Ctrl+/, and Ctrl+[ ] are free
// for the menu's commands instead of Scintilla's defaults.
class EditorView : public QWidget
{
    Q_OBJECT

public:
    // A file in a panel.
    struct File
    {
        quint64 connectionId = 0; // 0: this computer
        QString dir;
        QString name;
        // Shown before the path: empty for this computer, "user@host:" or
        // "ssh://user@host:port" for a server (as in the panel's path bar).
        QString location;
        // Opened with the rights a root shell lends (ADR-0014).
        bool asRoot = false;
    };

    // Bigger files do not open: the text must fit in memory.
    static constexpr qint64 MaxSize = 64 << 20;
    // Bigger files have no syntax colors, so scrolling stays fast.
    static constexpr qint64 MaxSyntaxSize = 16 << 20;

    explicit EditorView(CoreClient *core, QWidget *parent = nullptr);
    ~EditorView() override;

    // Starts reading the file. encoding: a WHATWG label, or "" to detect it.
    // With create, a missing file opens empty, and the first save creates it.
    void open(const File &file, bool edit, const QString &encoding = {}, bool create = false);

    const File &file() const { return m_file; }
    bool isEditing() const { return m_editing; }
    bool isLoaded() const { return m_loaded; }
    bool isSaving() const { return m_saving; }
    // The file does not exist yet: open() created it in the editor only.
    bool isNew() const { return m_new; }
    bool isModified() const;
    // Closing now would lose changes: they are not saved, or being saved.
    bool hasUnsavedChanges() const { return m_saving || (m_editing && m_loaded && isModified()); }
    // Absolute path of the file, as the core reported it.
    QString path() const { return m_path; }
    QString encoding() const { return m_encoding; }
    bool hasBom() const { return m_bom; }
    bool isBinary() const { return m_binary; }
    QString language() const { return m_language; }
    void setLanguage(const QString &language);
    QByteArray text() const;
    ScintillaEditBase *editor() const { return m_editor; }
    QLineEdit *findField() const { return m_findEdit; }

    // Switches the viewer to the editor (asks first for a binary file).
    void startEditing();
    void save();
    // Closes the view, after asking to save unsaved changes.
    void requestClose();
    // Esc: closes the find bar if it is open, else the view.
    void closeFindOrView();
    // With replace (editor only), the replace field shows too.
    void showFind(bool replace = false);
    // Selects the next (or previous) match of the find field. Wraps around.
    bool findNext(bool forward = true);
    // Replaces the selected match with the replace field's text, then
    // selects the next match.
    void replaceNext();
    // Returns how many matches were replaced.
    int replaceAll();
    QLineEdit *replaceField() const { return m_replaceEdit; }

    // Asks for a name or a path (on the same computer or server) and saves
    // there; the view then edits the new file.
    void saveAs();
    // Reads the file again (asks first if there are changes).
    void reload();
    // Asks for a line number and goes there.
    void goToLine();
    void toggleWrap();
    // Opens the encoding menu.
    void chooseEncoding();

    // Editing commands, for the selection or the line of the cursor.
    void toggleComment();
    // Selects the word, then adds the next match as one more selection.
    void selectNextMatch();
    void duplicateLines();
    void deleteLines();
    void moveLines(bool up);
    // Selects the whole line; again, the next line too.
    void selectLines();
    void indentLines(bool indent);
    void goToMatchingBracket();
    // Moves by a page (the viewer's Space and Shift+Space).
    void movePage(bool down);
    // Goes to the start or the end of the file.
    void goToEdge(bool end);

signals:
    // The view is done and can be deleted.
    void closed();
    // The file could not be opened; the view is done.
    void failed(const QString &message);
    // The file was saved.
    void saved();
    // requestClose() did not close: the user cancelled, or saving failed.
    void closeCancelled();
    // The viewer started editing.
    void modeChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class Answer { Yes, No, Cancel };
    // Asks without blocking. no may be empty; Cancel is always offered.
    void ask(const QString &text, const QString &yes, const QString &no,
             std::function<void(Answer)> done);
    void read(bool allowBinary);
    void onReadFinished(const QString &errorCode, const QString &errorMessage, bool allowBinary);
    void startNewFile();
    void finishLoading();
    void startSave(bool overwrite);
    void sendNextPart(quint64 writeId);
    void onSaveFinished(bool ok, const QString &code, const QString &message, bool overwrite);
    void reopen(const QString &encoding);
    void setupEditor();
    // The text keys: see the class comment.
    void setupKeys();
    void applySyntaxColors();
    void applyTheme();
    void updateHeader();
    void updateStatus();
    void updateLineNumberWidth();
    void hideFind();
    void setSearchFlags();
    // The lines that the selection touches.
    std::pair<qint64, qint64> selectedLines() const;
    void showFindStatus(const QString &text, bool failed);

    CoreClient *m_core;
    ScintillaEditBase *m_editor;
    // Above the text: "Edit:", the path, and "Modified" or another state.
    QWidget *m_header;
    QLabel *m_headerMode;
    QLabel *m_headerPath;
    QLabel *m_headerState;
    QWidget *m_findBar;
    QLineEdit *m_findEdit;
    QCheckBox *m_matchCase;
    QCheckBox *m_wholeWord;
    QLabel *m_findStatus;
    QWidget *m_replaceRow;
    QLineEdit *m_replaceEdit;
    // m_findStatus says that nothing was found.
    bool m_findFailed = false;
    QLabel *m_position;
    QLabel *m_lineEnding;
    QToolButton *m_encodingButton;
    QToolButton *m_languageButton;
    QLabel *m_keys;
    QWidget *m_statusRow;
    QWidget *m_statusLine;

    File m_file;
    QPointer<CoreCall> m_call;
    bool m_editing = false;
    bool m_loaded = false;
    bool m_saving = false;
    bool m_closeAfterSave = false;
    // open() with create: a missing file starts empty.
    bool m_create = false;
    bool m_new = false;
    // Where to go back to after reading the file again.
    qint64 m_restoreLine = -1;
    qint64 m_restoreFirstLine = 0;

    QString m_path;
    qint64 m_size = 0;
    qint64 m_modifiedMs = 0;
    // Identifies the file read or saved, so a save notices another file there.
    QString m_fileId;
    // The user saves into a folder that other users can change (root panels).
    bool m_unsafeFolderOk = false;
    QString m_encoding;
    bool m_bom = false;
    bool m_binary = false;
    QString m_language;

    QByteArray m_saveText;
    qint64 m_saveOffset = 0;
};

} // namespace dirhatch
