// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QPointer>
#include <QWidget>

#include <functional>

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
// Keys: F2 saves (Ctrl+S, Cmd+S on macOS, too; in the viewer F2 turns line
// wrapping on and off), F3 closes the viewer, F4 in the viewer starts
// editing, F7 or Ctrl+F (Cmd+F) finds, Enter and Shift+Enter in the find
// field go to the next and previous match (F3/Shift+F3 or Cmd+G/Cmd+Shift+G
// too, except F3 in the viewer).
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
    void showFind();
    // Selects the next (or previous) match of the find field. Wraps around.
    bool findNext(bool forward = true);

signals:
    // The view is done and can be deleted.
    void closed();
    // The file could not be opened; the view is done.
    void failed(const QString &message);
    // The file was saved.
    void saved();
    // requestClose() did not close: the user cancelled, or saving failed.
    void closeCancelled();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void changeEvent(QEvent *event) override;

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
    void applyColors();
    void updateHeader();
    void updateStatus();
    void updateLineNumberWidth();
    void hideFind();

    CoreClient *m_core;
    ScintillaEditBase *m_editor;
    QLabel *m_header;
    QWidget *m_findBar;
    QLineEdit *m_findEdit;
    QCheckBox *m_matchCase;
    QCheckBox *m_wholeWord;
    QLabel *m_findStatus;
    QLabel *m_position;
    QLabel *m_lineEnding;
    QToolButton *m_encodingButton;
    QToolButton *m_languageButton;
    QLabel *m_keys;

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
