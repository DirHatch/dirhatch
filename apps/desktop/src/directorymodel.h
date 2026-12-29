// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QAbstractTableModel>
#include <QIcon>
#include <QList>
#include <QPersistentModelIndex>
#include <QPointer>
#include <QSet>
#include <QString>

#include <functional>
#include <optional>
#include <vector>

namespace dirhatch::ipc {
class Event;
class Response;
} // namespace dirhatch::ipc

namespace dirhatch {

class ConnectionManager;
class CoreCall;
class CoreClient;

// The entries of one folder, read from the core in pages. Row 0 is ".." when
// the folder has a parent. Folders come first, then files, each sorted by
// name ignoring case (see setSort()). Names that start with "." are left out
// when hidden files are not shown.
//
// The folder is on the local disk or on a server (an SSH destination, opened
// through the ConnectionManager). Navigation only takes effect once the core
// has opened the new folder: if that fails, the model keeps showing the
// previous folder.
//
// Folders have no size until countFolderSizes() counts what is in them.
class DirectoryModel : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column { NameColumn, SizeColumn, ModifiedColumn, ColumnCount };

    enum Roles {
        IsDirectoryRole = Qt::UserRole + 1, // bool: can be opened as a folder
        IsParentRole,                       // bool: the ".." row
        NameRole,                           // QString: entry name
        MarkedRole,                         // bool: marked for an operation
        SizeRole,                           // quint64: size in bytes (0 for any folder)
        ModifiedRole,                       // qint64: modified time, ms since 1970
    };

    // Folders always come first, by name, except by date. Name and
    // extension sort A to Z first; date and size newest and biggest first.
    // By size, folders with a counted size go by that.
    enum class SortKey { Name, Extension, Modified, Size };
    Q_ENUM(SortKey)

    enum class State { Empty, Connecting, Loading, Loaded, Failed };
    Q_ENUM(State)

    DirectoryModel(CoreClient *core, ConnectionManager *connections, QObject *parent = nullptr);
    explicit DirectoryModel(CoreClient *core, QObject *parent = nullptr);
    ~DirectoryModel() override;

    // Opens path joined with child (child may be "" or "..") where the model
    // is now: the local disk or the current server. An empty path means the
    // home folder. When the listing finishes, the entry called selectName is
    // reported with currentNameLoaded().
    void open(const QString &path, const QString &child = {}, const QString &selectName = {});
    // Opens a folder on a server (destination: alias, user@host, ...), or on
    // the local disk if destination is empty. Connects if needed.
    void openAt(const QString &destination, const QString &path, const QString &child = {},
                const QString &selectName = {});
    void openChild(const QString &name);
    void openParent();
    void reload();

    QString path() const { return m_path; }
    // Empty for the local disk.
    QString destination() const { return m_destination; }
    bool isLocal() const { return m_destination.isEmpty(); }
    // The path as shown to the user: user@host:/path for a server
    // (ssh://user@host:port/path if the port is not 22).
    QString displayPath() const;
    // The connection's user@host (with :port if not 22), root's in root
    // mode. Empty for the local disk outside root mode.
    QString label() const { return m_label; }
    // Last local folder shown, for going back from a server.
    QString lastLocalPath() const { return m_lastLocalPath; }
    State state() const { return m_state; }
    // Number of entries, without the ".." row.
    int entryCount() const { return int(m_entries.size()); }
    // ID of the server connection, 0 for the local disk. While a root shell
    // lends its rights to this location (ADR-0014), the lend's ID.
    quint64 connectionId() const { return m_connection; }
    // The folder is read through a root shell's lend.
    bool isLend() const { return m_connectionIsLend; }

    // Marked entries, for copying several at once. Opening a folder (also
    // reloading) clears the marks. The ".." row cannot be marked.
    bool isMarked(int row) const;
    void setMarked(int row, bool marked);
    QStringList markedNames() const;
    int markedCount() const { return m_markedCount; }
    // Total size of the marked files and of the marked folders that were
    // counted (the others count as 0).
    quint64 markedSize() const;
    void clearMarks();
    void markAll();
    // Marks the entries called names; the others keep their marks.
    void markNames(const QSet<QString> &names);
    // Marks (or unmarks) the entries whose names match one of masks:
    // wildcards like *.log, separated by spaces, commas, or semicolons,
    // ignoring case. Folders only with folders; else they keep their marks,
    // as in Midnight Commander. Returns how many entries changed.
    int markMatching(const QString &masks, bool mark, bool folders = false);
    // Marks the unmarked entries and unmarks the marked ones: files, and
    // folders only with folders.
    void invertMarks(bool folders = false);

    // Counts what is in the marked folders, or in all folders if none is
    // marked, and shows it as their size. Links are not followed: a link to a
    // folder gets no size. While it already counts, adds the folders that
    // have no size yet. Returns false if there is no folder to count.
    // Opening a folder (also reloading) stops counting and forgets the sizes.
    bool countFolderSizes();
    // The same for the folder in one row, marked or not.
    bool countFolderSize(int row);
    // Keeps the sizes of the folders that are done.
    void stopCounting();
    bool isCounting() const { return m_countTotal > 0; }
    // How many folders are done, of how many, while counting.
    int countedFolders() const { return m_countDone; }
    int foldersToCount() const { return m_countTotal; }

    QString errorString() const { return m_errorString; }

    SortKey sortKey() const { return m_sortKey; }
    bool isSortDescending() const { return m_sortDescending; }
    void setSort(SortKey key, bool descending);
    // Whether names that start with "." are listed. Takes effect when the
    // folder is read again.
    bool showsHidden() const { return m_showHidden; }
    void setShowHidden(bool show) { m_showHidden = show; }

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation,
                        int role = Qt::DisplayRole) const override;

signals:
    void stateChanged();
    // The folder changed: views should move to the first row.
    void folderOpened();
    // The listing finished and row holds the entry that should become current.
    void currentNameLoaded(int row);
    void marksChanged();
    // Counting folder sizes started, went on, or ended.
    void countingChanged();
    // Counting stopped early, because the server or the core is gone.
    void countingFailed(const QString &message);

private:
    enum class Count : quint8 { None, Waiting, Running };

    struct Entry
    {
        QString name;
        quint64 size = 0;
        qint64 modifiedMs = 0;
        bool isDirectory = false; // a folder or a link to one
        bool isSymlink = false;
        bool marked = false;
        Count count = Count::None;
        // Not everything in the folder could be read: it is bigger.
        bool folderSizeIsPartial = false;
        std::optional<quint64> folderSize; // once counted

        // The core does not follow links.
        bool isCountable() const { return isDirectory && !isSymlink; }
    };

    void onEvent(const ipc::Event &event);
    void onFinished(const ipc::Response &response);
    void addPage(std::vector<Entry> page);
    bool lessThan(const Entry &a, const Entry &b) const;
    // Puts the entries in the order order[newPos] = oldPos, moving the
    // persistent indexes with them.
    void reorder(const std::vector<int> &order);
    // Sets the marks of the rows where mark(entry) has a value.
    int setMarks(const std::function<std::optional<bool>(const Entry &)> &mark);
    void queueCount(Entry &e);
    // Counts what is in the queue. Returns false if it is empty.
    bool startCounting();
    // Asks the core for the sizes of the next waiting folders.
    void countNext();
    void onCounted(CoreCall *call, const QPersistentModelIndex &index,
                   const ipc::Response &response);
    void cancelCounting();
    void sortEntries();
    static QString folderSizeText(const Entry &e);
    void setState(State state);
    void cancelCall();
    void startListing(const QString &destination, quint64 connection, const QString &path,
                      const QString &child);
    void releasePending();
    void onLendChanged(const QString &destination);
    int firstEntryRow() const { return m_hasParent ? 1 : 0; }
    const Entry &entryAt(int row) const { return m_entries[size_t(row - firstEntryRow())]; }
    QIcon icon(bool isDirectory) const;

    CoreClient *m_core;
    ConnectionManager *m_connections = nullptr;
    QPointer<CoreCall> m_call;
    QString m_selectName;
    quint64 m_openSerial = 0; // ignores answers to older open requests

    // Where the folder being opened is, until the core reports it opened.
    QString m_pendingDestination;
    quint64 m_pendingConnection = 0; // retained, unless it is a lend
    bool m_pendingIsLend = false;

    QString m_destination;
    quint64 m_connection = 0; // retained unless a lend, 0 for the local disk
    // Lends belong to the terminal that opened them: never retained here.
    bool m_connectionIsLend = false;
    QString m_label;
    // A lend started or ended: if the folder cannot be read now, go home.
    bool m_homeOnFailure = false;
    QString m_lastLocalPath;

    QString m_path;
    bool m_hasParent = false;
    std::vector<Entry> m_entries;
    int m_markedCount = 0;
    QList<CoreCall *> m_countCalls;
    int m_countDone = 0;
    int m_countTotal = 0;   // 0 when not counting
    size_t m_countNext = 0; // no entry before this one waits to be counted
    SortKey m_sortKey = SortKey::Name;
    bool m_sortDescending = false;
    bool m_showHidden = true;
    State m_state = State::Empty;
    QString m_errorString;

    // Created on first use: icons need a running GUI application.
    mutable QIcon m_folderIcon;
    mutable QIcon m_fileIcon;
};

} // namespace dirhatch
