// SPDX-License-Identifier: MPL-2.0

#pragma once

#include <QAbstractTableModel>
#include <QIcon>
#include <QPointer>
#include <QString>

#include <vector>

namespace dirhatch::ipc {
class Event;
class Response;
} // namespace dirhatch::ipc

namespace dirhatch {

class CoreCall;
class CoreClient;

// The entries of one folder, read from the core in pages. Row 0 is ".." when
// the folder has a parent. Folders come first, then files, each sorted by
// name ignoring case.
//
// Navigation only takes effect once the core has opened the new folder: if
// that fails, the model keeps showing the previous folder.
class DirectoryModel : public QAbstractTableModel
{
    Q_OBJECT

public:
    enum Column { NameColumn, SizeColumn, ModifiedColumn, ColumnCount };

    enum Roles {
        IsDirectoryRole = Qt::UserRole + 1, // bool: can be opened as a folder
        IsParentRole,                       // bool: the ".." row
        NameRole,                           // QString: entry name
    };

    enum class State { Empty, Loading, Loaded, Failed };
    Q_ENUM(State)

    explicit DirectoryModel(CoreClient *core, QObject *parent = nullptr);
    ~DirectoryModel() override;

    // Opens path joined with child (child may be "" or ".."). An empty path
    // means the home folder. When the listing finishes, the entry called
    // selectName is reported with currentNameLoaded().
    void open(const QString &path, const QString &child = {}, const QString &selectName = {});
    void openChild(const QString &name);
    void openParent();
    void reload();

    QString path() const { return m_path; }
    State state() const { return m_state; }
    // Number of entries, without the ".." row.
    int entryCount() const { return int(m_entries.size()); }
    QString errorString() const { return m_errorString; }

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

private:
    struct Entry
    {
        QString name;
        quint64 size = 0;
        qint64 modifiedMs = 0;
        bool isDirectory = false; // a folder or a link to one
        bool isSymlink = false;
    };

    void onEvent(const ipc::Event &event);
    void onFinished(const ipc::Response &response);
    void addPage(std::vector<Entry> page);
    void setState(State state);
    void cancelCall();
    int firstEntryRow() const { return m_hasParent ? 1 : 0; }
    const Entry &entryAt(int row) const { return m_entries[size_t(row - firstEntryRow())]; }
    QIcon icon(bool isDirectory) const;

    CoreClient *m_core;
    QPointer<CoreCall> m_call;
    QString m_selectName;

    QString m_path;
    bool m_hasParent = false;
    std::vector<Entry> m_entries;
    State m_state = State::Empty;
    QString m_errorString;

    // Created on first use: icons need a running GUI application.
    mutable QIcon m_folderIcon;
    mutable QIcon m_fileIcon;
};

} // namespace dirhatch
