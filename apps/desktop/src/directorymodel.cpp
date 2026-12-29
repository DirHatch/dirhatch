// SPDX-License-Identifier: MPL-2.0

#include "directorymodel.h"

#include "connectionmanager.h"
#include "coreclient.h"

#include <QDateTime>
#include <QFileIconProvider>
#include <QFont>
#include <QLocale>
#include <QRegularExpression>
#include <QTimer>

#include <algorithm>
#include <numeric>
#include <utility>

namespace dirhatch {

namespace {

// Folders counted at the same time. On a server most of the time goes to
// waiting for answers, so several at once are faster.
constexpr int MaxCountCalls = 4;

// The part after the last dot; none for ".profile".
QStringView extension(const QString &name)
{
    const qsizetype dot = name.lastIndexOf(u'.');
    return dot > 0 ? QStringView(name).mid(dot + 1) : QStringView();
}

int compareNames(const QString &a, const QString &b)
{
    const int c = a.compare(b, Qt::CaseInsensitive);
    return c != 0 ? c : a.compare(b);
}

template <typename T> int compareValues(T a, T b)
{
    return a < b ? -1 : (b < a ? 1 : 0);
}

// Wildcard masks separated by spaces, commas, or semicolons.
QList<QRegularExpression> wildcards(const QString &masks)
{
    static const QRegularExpression separators(QStringLiteral("[\\s,;]+"));
    QList<QRegularExpression> result;
    for (const QString &mask : masks.split(separators, Qt::SkipEmptyParts))
        result.append(QRegularExpression(QRegularExpression::wildcardToRegularExpression(
                                             mask, QRegularExpression::NonPathWildcardConversion),
                                         QRegularExpression::CaseInsensitiveOption));
    return result;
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
    if (code == QLatin1String("connection_lost") || code == QLatin1String("not_connected"))
        return ConnectionManager::errorText(code, error.message());
    if (code == CoreClient::CodeCoreLost)
        return DirectoryModel::tr("Reading the folder was interrupted.");
    if (code == CoreClient::CodeNotReady)
        return DirectoryModel::tr("The core is not ready.");
    return DirectoryModel::tr("Could not read the folder: %1").arg(error.message());
}

} // namespace

DirectoryModel::DirectoryModel(CoreClient *core, ConnectionManager *connections, QObject *parent)
    : QAbstractTableModel(parent)
    , m_core(core)
    , m_connections(connections)
{
    if (connections)
        connect(connections, &ConnectionManager::lendChanged, this, &DirectoryModel::onLendChanged);
}

DirectoryModel::DirectoryModel(CoreClient *core, QObject *parent)
    : DirectoryModel(core, nullptr, parent)
{}

DirectoryModel::~DirectoryModel()
{
    cancelCounting();
    cancelCall();
    releasePending();
    if (m_connection && m_connections && !m_connectionIsLend)
        m_connections->release(m_connection);
}

void DirectoryModel::open(const QString &path, const QString &child, const QString &selectName)
{
    openAt(m_destination, path, child, selectName);
}

void DirectoryModel::openAt(const QString &destination, const QString &path, const QString &child,
                            const QString &selectName)
{
    stopCounting();
    cancelCall();
    releasePending();
    const quint64 serial = ++m_openSerial;
    m_selectName = selectName;
    m_errorString.clear();

    // A root shell lends its rights to this location: read through it.
    if (const quint64 lend = m_connections ? m_connections->lend(destination) : 0) {
        m_pendingConnection = lend;
        m_pendingIsLend = true;
        startListing(destination, lend, path, child);
        return;
    }
    if (destination.isEmpty()) {
        startListing({}, 0, path, child);
        return;
    }
    if (!m_connections) {
        m_errorString = tr("Servers are not available here.");
        setState(State::Failed);
        return;
    }
    setState(State::Connecting);
    m_connections->connect(
        destination, this,
        [this, serial, destination, path, child](quint64 id, const QString &error) {
            if (serial != m_openSerial)
                return;
            if (!id) {
                m_errorString = error;
                setState(State::Failed);
                return;
            }
            m_connections->retain(id);
            m_pendingConnection = id;
            startListing(destination, id, path, child);
        });
}

void DirectoryModel::startListing(const QString &destination, quint64 connection,
                                  const QString &path, const QString &child)
{
    m_pendingDestination = destination;
    setState(State::Loading);

    ipc::ListDirRequest list;
    list.setPath(path);
    list.setChild(child);
    list.setConnectionId(connection);
    ipc::Request request;
    request.setListDir(list);
    m_call = m_core->call(request);
    connect(m_call, &CoreCall::eventReceived, this, &DirectoryModel::onEvent);
    connect(m_call, &CoreCall::finished, this, &DirectoryModel::onFinished);
}

void DirectoryModel::releasePending()
{
    if (m_pendingConnection && m_connections && !m_pendingIsLend)
        m_connections->release(m_pendingConnection);
    m_pendingConnection = 0;
    m_pendingIsLend = false;
}

QString DirectoryModel::displayPath() const
{
    if (isLocal())
        return m_path;
    // A label with a port (user@host:2222) would be ambiguous in scp style.
    if (m_label.contains(u':'))
        return QStringLiteral("ssh://") + m_label + m_path;
    return m_label + u':' + m_path;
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

void DirectoryModel::onLendChanged(const QString &destination)
{
    if (destination != m_destination || m_state == State::Empty)
        return;
    // Later: a lend may end while this model handles an answer (a lost
    // connection), and opening now would replace the call being handled.
    QTimer::singleShot(0, this, [this, destination] {
        if (destination != m_destination)
            return;
        open(m_path);
        m_homeOnFailure = true;
    });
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
        // The new folder is open: from now on the model is where it is.
        if (m_connection && m_connections && !m_connectionIsLend)
            m_connections->release(m_connection);
        m_connection = std::exchange(m_pendingConnection, 0);
        m_connectionIsLend = std::exchange(m_pendingIsLend, false);
        m_destination = m_pendingDestination;
        m_label = m_connections && m_connection ? m_connections->label(m_connection) : QString();
        beginResetModel();
        m_path = event.listDirStarted().path();
        if (isLocal())
            m_lastLocalPath = m_path;
        m_hasParent = event.listDirStarted().hasParent();
        m_entries.clear();
        const bool hadMarks = std::exchange(m_markedCount, 0) > 0;
        endResetModel();
        if (hadMarks)
            emit marksChanged();
        emit folderOpened();
        return;
    }
    if (!event.hasListDirPage())
        return;

    const auto &entries = event.listDirPage().entries();
    std::vector<Entry> page;
    page.reserve(size_t(entries.size()));
    for (const ipc::DirEntry &e : entries) {
        if (!m_showHidden && e.name().startsWith(u'.'))
            continue;
        const bool isSymlink = e.type() == ipc::DirEntry::Type::TYPE_SYMLINK;
        const bool isDirectory =
            e.type() == ipc::DirEntry::Type::TYPE_DIRECTORY ||
            (isSymlink && e.targetType() == ipc::DirEntry::Type::TYPE_DIRECTORY);
        Entry entry;
        entry.name = e.name();
        entry.size = quint64(e.size());
        entry.modifiedMs = qint64(e.modifiedUnixMs());
        entry.isDirectory = isDirectory;
        entry.isSymlink = isSymlink;
        page.push_back(std::move(entry));
    }
    addPage(std::move(page));
}

void DirectoryModel::addPage(std::vector<Entry> page)
{
    if (page.empty())
        return;
    const auto less = [this](const Entry &a, const Entry &b) { return lessThan(a, b); };
    std::sort(page.begin(), page.end(), less);

    // Append the page at the end, then merge it into sorted order. Row count
    // and order change in separate steps, as Qt's model rules require.
    const int oldCount = int(m_entries.size());
    const int first = firstEntryRow();
    beginInsertRows({}, first + oldCount, first + oldCount + int(page.size()) - 1);
    std::move(page.begin(), page.end(), std::back_inserter(m_entries));
    endInsertRows();

    std::vector<int> order(m_entries.size());
    std::iota(order.begin(), order.end(), 0);
    std::inplace_merge(order.begin(), order.begin() + oldCount, order.end(),
                       [this](int a, int b) { return lessThan(m_entries[a], m_entries[b]); });
    reorder(order);
}

bool DirectoryModel::lessThan(const Entry &a, const Entry &b) const
{
    if (a.isDirectory != b.isDirectory)
        return a.isDirectory;
    int c = 0;
    switch (m_sortKey) {
    case SortKey::Name:
        break;
    case SortKey::Extension:
        if (!a.isDirectory)
            c = extension(a.name).compare(extension(b.name), Qt::CaseInsensitive);
        break;
    case SortKey::Modified:
        c = compareValues(a.modifiedMs, b.modifiedMs);
        break;
    case SortKey::Size:
        // Folders that were not counted are smaller than empty ones.
        c = a.isDirectory ? compareValues(a.folderSize ? qint64(*a.folderSize) : -1,
                                          b.folderSize ? qint64(*b.folderSize) : -1)
                          : compareValues(a.size, b.size);
        break;
    }
    if (c == 0)
        c = compareNames(a.name, b.name);
    return m_sortDescending ? c > 0 : c < 0;
}

void DirectoryModel::reorder(const std::vector<int> &order)
{
    emit layoutAboutToBeChanged({}, QAbstractItemModel::VerticalSortHint);
    const int first = firstEntryRow();
    std::vector<int> newPos(order.size());
    std::vector<Entry> sorted;
    sorted.reserve(m_entries.size());
    for (size_t i = 0; i < order.size(); ++i) {
        newPos[size_t(order[i])] = int(i);
        sorted.push_back(std::move(m_entries[size_t(order[i])]));
    }
    m_entries = std::move(sorted);
    m_countNext = 0;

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

void DirectoryModel::setSort(SortKey key, bool descending)
{
    if (key == m_sortKey && descending == m_sortDescending)
        return;
    m_sortKey = key;
    m_sortDescending = descending;
    sortEntries();
}

void DirectoryModel::sortEntries()
{
    std::vector<int> order(m_entries.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(),
                     [this](int a, int b) { return lessThan(m_entries[a], m_entries[b]); });
    reorder(order);
}

void DirectoryModel::onFinished(const ipc::Response &response)
{
    m_call = nullptr;
    if (response.hasError()) {
        const QString code = response.error().code();
        if (code == QLatin1String("connection_lost") || code == QLatin1String("not_connected")) {
            if (m_connections) {
                m_connections->markLost(m_pendingConnection);
                m_connections->markLost(m_connection);
            }
        }
        releasePending();
        if (std::exchange(m_homeOnFailure, false)) {
            // Root mode ended and the user cannot read this folder.
            openAt(m_destination, {});
            return;
        }
        m_errorString = errorText(response.error());
        setState(State::Failed);
        return;
    }
    m_homeOnFailure = false;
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

bool DirectoryModel::isMarked(int row) const
{
    return row >= firstEntryRow() && row < rowCount() && entryAt(row).marked;
}

void DirectoryModel::setMarked(int row, bool marked)
{
    if (row < firstEntryRow() || row >= rowCount())
        return;
    Entry &e = m_entries[size_t(row - firstEntryRow())];
    if (e.marked == marked)
        return;
    e.marked = marked;
    m_markedCount += marked ? 1 : -1;
    emit dataChanged(index(row, 0), index(row, ColumnCount - 1));
    emit marksChanged();
}

QStringList DirectoryModel::markedNames() const
{
    QStringList names;
    for (const Entry &e : m_entries) {
        if (e.marked)
            names.append(e.name);
    }
    return names;
}

quint64 DirectoryModel::markedSize() const
{
    quint64 size = 0;
    for (const Entry &e : m_entries) {
        if (e.marked)
            size += e.isDirectory ? e.folderSize.value_or(0) : e.size;
    }
    return size;
}

void DirectoryModel::clearMarks()
{
    setMarks([](const Entry &) { return false; });
}

void DirectoryModel::markAll()
{
    setMarks([](const Entry &) { return true; });
}

void DirectoryModel::markNames(const QSet<QString> &names)
{
    setMarks([&names](const Entry &e) -> std::optional<bool> {
        if (names.contains(e.name))
            return true;
        return std::nullopt;
    });
}

int DirectoryModel::markMatching(const QString &masks, bool mark, bool folders)
{
    const QList<QRegularExpression> patterns = wildcards(masks);
    return setMarks([&](const Entry &e) -> std::optional<bool> {
        if (e.isDirectory && !folders)
            return std::nullopt;
        for (const QRegularExpression &pattern : patterns) {
            if (pattern.match(e.name).hasMatch())
                return mark;
        }
        return std::nullopt;
    });
}

void DirectoryModel::invertMarks(bool folders)
{
    setMarks([folders](const Entry &e) -> std::optional<bool> {
        if (e.isDirectory && !folders)
            return std::nullopt;
        return !e.marked;
    });
}

int DirectoryModel::setMarks(const std::function<std::optional<bool>(const Entry &)> &mark)
{
    int changed = 0;
    for (Entry &e : m_entries) {
        const std::optional<bool> marked = mark(e);
        if (!marked || *marked == e.marked)
            continue;
        e.marked = *marked;
        m_markedCount += e.marked ? 1 : -1;
        ++changed;
    }
    if (changed == 0)
        return 0;
    emit dataChanged(index(0, 0), index(rowCount() - 1, ColumnCount - 1));
    emit marksChanged();
    return changed;
}

bool DirectoryModel::countFolderSizes()
{
    const bool onlyMarked = std::any_of(m_entries.cbegin(), m_entries.cend(),
                                        [](const Entry &e) { return e.isCountable() && e.marked; });
    const bool wasCounting = isCounting();
    for (Entry &e : m_entries) {
        if (!e.isCountable() || (onlyMarked && !e.marked))
            continue;
        // Asked again meanwhile: only what has no size yet.
        if (!wasCounting || (e.count == Count::None && !e.folderSize))
            queueCount(e);
    }
    return startCounting();
}

bool DirectoryModel::countFolderSize(int row)
{
    if (row < firstEntryRow() || row >= rowCount() || !entryAt(row).isCountable())
        return false;
    Entry &e = m_entries[size_t(row - firstEntryRow())];
    if (e.count == Count::None)
        queueCount(e);
    return startCounting();
}

void DirectoryModel::queueCount(Entry &e)
{
    e.folderSize.reset();
    e.folderSizeIsPartial = false;
    e.count = Count::Waiting;
    ++m_countTotal;
}

bool DirectoryModel::startCounting()
{
    if (!isCounting())
        return false;
    m_countNext = 0;
    countNext();
    emit dataChanged(index(0, SizeColumn), index(rowCount() - 1, SizeColumn));
    emit countingChanged();
    return true;
}

void DirectoryModel::countNext()
{
    for (; m_countNext < m_entries.size() && m_countCalls.size() < MaxCountCalls; ++m_countNext) {
        Entry &e = m_entries[m_countNext];
        if (e.count != Count::Waiting)
            continue;
        e.count = Count::Running;
        ipc::MeasureRequest measure;
        measure.setConnectionId(m_connection);
        measure.setDir(m_path);
        measure.setNames({e.name});
        ipc::Request request;
        request.setMeasure(measure);
        CoreCall *call = m_core->call(request);
        m_countCalls.append(call);
        // Sorting moves the entry; the index goes with it.
        const QPersistentModelIndex at(index(int(m_countNext) + firstEntryRow(), SizeColumn));
        connect(call, &CoreCall::finished, this,
                [this, call, at](const ipc::Response &response) { onCounted(call, at, response); });
    }
}

void DirectoryModel::onCounted(CoreCall *call, const QPersistentModelIndex &index,
                               const ipc::Response &response)
{
    m_countCalls.removeOne(call);
    if (response.hasError()) {
        const QString code = response.error().code();
        const bool connectionLost =
            code == QLatin1String("connection_lost") || code == QLatin1String("not_connected");
        if (connectionLost || code == CoreClient::CodeCoreLost ||
            code == CoreClient::CodeNotReady) {
            // The other folders would fail too.
            const QString message = errorText(response.error());
            stopCounting();
            if (connectionLost && m_connections)
                m_connections->markLost(m_connection);
            emit countingFailed(message);
            return;
        }
    }
    if (index.isValid()) {
        Entry &e = m_entries[size_t(index.row() - firstEntryRow())];
        e.count = Count::None;
        if (!response.hasMeasure()) {
            e.folderSize = 0;
            e.folderSizeIsPartial = true;
        } else if (response.measure().folders() > 0) { // else it is gone
            e.folderSize = quint64(response.measure().bytes());
            e.folderSizeIsPartial = response.measure().unreadable() > 0;
        }
        emit dataChanged(index, index);
    }
    ++m_countDone;
    countNext();
    if (m_countCalls.isEmpty())
        stopCounting(); // all done
    else
        emit countingChanged();
}

void DirectoryModel::cancelCounting()
{
    for (CoreCall *call : std::exchange(m_countCalls, {}))
        call->cancel();
    for (Entry &e : m_entries)
        e.count = Count::None;
    m_countDone = m_countTotal = 0;
}

void DirectoryModel::stopCounting()
{
    if (!isCounting())
        return;
    cancelCounting();
    emit dataChanged(index(0, SizeColumn), index(rowCount() - 1, SizeColumn));
    // Only now: rows that move while the user reads them are a nuisance.
    if (m_sortKey == SortKey::Size)
        sortEntries();
    emit countingChanged();
}

QString DirectoryModel::folderSizeText(const Entry &e)
{
    if (e.count != Count::None)
        return QStringLiteral("…");
    if (!e.folderSize)
        return {};
    if (e.folderSizeIsPartial && *e.folderSize == 0)
        return QStringLiteral("?");
    const QString size = QLocale().formattedDataSize(qint64(*e.folderSize));
    return e.folderSizeIsPartial ? QStringLiteral("≥ ") + size : size;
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
            return e.isDirectory ? folderSizeText(e) : QLocale().formattedDataSize(qint64(e.size));
        case ModifiedColumn:
            return QLocale().toString(QDateTime::fromMSecsSinceEpoch(e.modifiedMs),
                                      QLocale::ShortFormat);
        }
        return {};
    case Qt::DecorationRole:
        if (index.column() == NameColumn)
            return icon(e.isDirectory);
        return {};
    case Qt::ToolTipRole:
        if (index.column() == SizeColumn && e.folderSizeIsPartial)
            return tr("Not everything in this folder could be read.");
        return {};
    case Qt::FontRole:
        if (e.isSymlink || e.marked) {
            QFont font;
            font.setItalic(e.isSymlink);
            font.setBold(e.marked);
            return font;
        }
        return {};
    case MarkedRole:
        return e.marked;
    case SizeRole:
        return e.isDirectory ? quint64(0) : e.size;
    case ModifiedRole:
        return e.modifiedMs;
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
