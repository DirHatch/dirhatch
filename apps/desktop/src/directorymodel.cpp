// SPDX-License-Identifier: MPL-2.0

#include "directorymodel.h"

#include "coreclient.h"

#include <QDateTime>
#include <QFileIconProvider>
#include <QFont>
#include <QLocale>

#include <algorithm>
#include <numeric>

namespace dirhatch {

namespace {

bool lessThan(bool aDir, const QString &aName, bool bDir, const QString &bName)
{
    if (aDir != bDir)
        return aDir;
    const int c = aName.compare(bName, Qt::CaseInsensitive);
    return c != 0 ? c < 0 : aName < bName;
}

QString errorText(const ipc::Error &error)
{
    const QString code = error.code();
    if (code == QLatin1String("not_found"))
        return DirectoryModel::tr("The folder does not exist.");
    if (code == QLatin1String("permission_denied"))
        return DirectoryModel::tr("You do not have permission to open this folder.");
    if (code == QLatin1String("not_a_directory"))
        return DirectoryModel::tr("This is not a folder.");
    if (code == CoreClient::CodeCoreLost)
        return DirectoryModel::tr("Reading the folder was interrupted.");
    if (code == CoreClient::CodeNotReady)
        return DirectoryModel::tr("The core is not ready.");
    return DirectoryModel::tr("Could not read the folder: %1").arg(error.message());
}

} // namespace

DirectoryModel::DirectoryModel(CoreClient *core, QObject *parent)
    : QAbstractTableModel(parent)
    , m_core(core)
{}

DirectoryModel::~DirectoryModel()
{
    cancelCall();
}

void DirectoryModel::open(const QString &path, const QString &child, const QString &selectName)
{
    cancelCall();
    m_selectName = selectName;
    m_errorString.clear();
    setState(State::Loading);

    ipc::ListDirRequest list;
    list.setPath(path);
    list.setChild(child);
    ipc::Request request;
    request.setListDir(list);
    m_call = m_core->call(request);
    connect(m_call, &CoreCall::eventReceived, this, &DirectoryModel::onEvent);
    connect(m_call, &CoreCall::finished, this, &DirectoryModel::onFinished);
}

void DirectoryModel::openChild(const QString &name)
{
    open(m_path, name);
}

void DirectoryModel::openParent()
{
    if (!m_hasParent)
        return;
    // Select the folder we came from, like Midnight Commander does.
    const qsizetype cut = std::max(m_path.lastIndexOf(u'/'), m_path.lastIndexOf(u'\\'));
    open(m_path, QStringLiteral(".."), m_path.mid(cut + 1));
}

void DirectoryModel::reload()
{
    open(m_path);
}

void DirectoryModel::cancelCall()
{
    if (m_call)
        m_call->cancel();
    m_call = nullptr;
}

void DirectoryModel::onEvent(const ipc::Event &event)
{
    if (event.hasListDirStarted()) {
        beginResetModel();
        m_path = event.listDirStarted().path();
        m_hasParent = event.listDirStarted().hasParent();
        m_entries.clear();
        endResetModel();
        emit folderOpened();
        return;
    }
    if (!event.hasListDirPage())
        return;

    const auto &entries = event.listDirPage().entries();
    std::vector<Entry> page;
    page.reserve(size_t(entries.size()));
    for (const ipc::DirEntry &e : entries) {
        const bool isSymlink = e.type() == ipc::DirEntry::Type::TYPE_SYMLINK;
        const bool isDirectory =
            e.type() == ipc::DirEntry::Type::TYPE_DIRECTORY ||
            (isSymlink && e.targetType() == ipc::DirEntry::Type::TYPE_DIRECTORY);
        page.push_back(
            Entry{e.name(), quint64(e.size()), qint64(e.modifiedUnixMs()), isDirectory, isSymlink});
    }
    addPage(std::move(page));
}

void DirectoryModel::addPage(std::vector<Entry> page)
{
    if (page.empty())
        return;
    const auto less = [](const Entry &a, const Entry &b) {
        return lessThan(a.isDirectory, a.name, b.isDirectory, b.name);
    };
    std::sort(page.begin(), page.end(), less);

    // Append the page at the end, then merge it into sorted order. Row count
    // and order change in separate steps, as Qt's model rules require.
    const int oldCount = int(m_entries.size());
    const int first = firstEntryRow();
    beginInsertRows({}, first + oldCount, first + oldCount + int(page.size()) - 1);
    std::move(page.begin(), page.end(), std::back_inserter(m_entries));
    endInsertRows();

    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    // order[newPos] = oldPos
    std::vector<int> order(m_entries.size());
    std::iota(order.begin(), order.end(), 0);
    std::inplace_merge(order.begin(), order.begin() + oldCount, order.end(),
                       [this, &less](int a, int b) { return less(m_entries[a], m_entries[b]); });
    std::vector<int> newPos(order.size());
    std::vector<Entry> sorted;
    sorted.reserve(m_entries.size());
    for (size_t i = 0; i < order.size(); ++i) {
        newPos[size_t(order[i])] = int(i);
        sorted.push_back(std::move(m_entries[size_t(order[i])]));
    }
    m_entries = std::move(sorted);

    const QModelIndexList from = persistentIndexList();
    QModelIndexList to;
    to.reserve(from.size());
    for (const QModelIndex &index : from) {
        if (index.row() < first)
            to.append(index);
        else
            to.append(createIndex(newPos[size_t(index.row() - first)] + first, index.column()));
    }
    changePersistentIndexList(from, to);
    emit layoutChanged({}, QAbstractItemModel::VerticalSortHint);
}

void DirectoryModel::onFinished(const ipc::Response &response)
{
    m_call = nullptr;
    if (response.hasError()) {
        m_errorString = errorText(response.error());
        setState(State::Failed);
        return;
    }
    setState(State::Loaded);
    if (m_selectName.isEmpty())
        return;
    const auto it = std::find_if(m_entries.begin(), m_entries.end(),
                                 [this](const Entry &e) { return e.name == m_selectName; });
    if (it != m_entries.end())
        emit currentNameLoaded(int(it - m_entries.begin()) + firstEntryRow());
    m_selectName.clear();
}

void DirectoryModel::setState(State state)
{
    m_state = state;
    emit stateChanged();
}

int DirectoryModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : firstEntryRow() + int(m_entries.size());
}

int DirectoryModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : ColumnCount;
}

QVariant DirectoryModel::data(const QModelIndex &index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid))
        return {};

    if (index.row() < firstEntryRow()) {
        switch (role) {
        case Qt::DisplayRole:
            return index.column() == NameColumn ? QStringLiteral("..") : QVariant();
        case Qt::DecorationRole:
            if (index.column() == NameColumn)
                return icon(true);
            return {};
        case IsDirectoryRole:
        case IsParentRole:
            return true;
        case NameRole:
            return QStringLiteral("..");
        default:
            return {};
        }
    }

    const Entry &e = entryAt(index.row());
    switch (role) {
    case Qt::DisplayRole:
        switch (index.column()) {
        case NameColumn:
            return e.name;
        case SizeColumn:
            return e.isDirectory ? QVariant() : QLocale().formattedDataSize(qint64(e.size));
        case ModifiedColumn:
            return QLocale().toString(QDateTime::fromMSecsSinceEpoch(e.modifiedMs),
                                      QLocale::ShortFormat);
        }
        return {};
    case Qt::DecorationRole:
        if (index.column() == NameColumn)
            return icon(e.isDirectory);
        return {};
    case Qt::FontRole:
        if (e.isSymlink) {
            QFont font;
            font.setItalic(true);
            return font;
        }
        return {};
    case Qt::TextAlignmentRole:
        if (index.column() != NameColumn)
            return QVariant::fromValue(Qt::AlignRight | Qt::AlignVCenter);
        return {};
    case IsDirectoryRole:
        return e.isDirectory;
    case IsParentRole:
        return false;
    case NameRole:
        return e.name;
    default:
        return {};
    }
}

QIcon DirectoryModel::icon(bool isDirectory) const
{
    if (m_folderIcon.isNull()) {
        const QFileIconProvider provider;
        m_folderIcon = provider.icon(QFileIconProvider::Folder);
        m_fileIcon = provider.icon(QFileIconProvider::File);
    }
    return isDirectory ? m_folderIcon : m_fileIcon;
}

QVariant DirectoryModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
        return {};
    switch (section) {
    case NameColumn:
        return tr("Name");
    case SizeColumn:
        return tr("Size");
    case ModifiedColumn:
        return tr("Modified");
    }
    return {};
}

} // namespace dirhatch
