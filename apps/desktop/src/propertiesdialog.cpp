// SPDX-License-Identifier: MPL-2.0

#include "propertiesdialog.h"

#include "connectionmanager.h"
#include "coreclient.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QVBoxLayout>

#include <algorithm>

namespace dirhatch {

namespace {

constexpr quint32 SetUid = 04000;
constexpr quint32 SetGid = 02000;
constexpr quint32 Sticky = 01000;
constexpr quint32 Permissions = 0777;

QString typeName(ipc::DirEntry::Type type)
{
    switch (type) {
    case ipc::DirEntry::Type::TYPE_FILE:
        return PropertiesDialog::tr("File");
    case ipc::DirEntry::Type::TYPE_DIRECTORY:
        return PropertiesDialog::tr("Folder");
    case ipc::DirEntry::Type::TYPE_SYMLINK:
        return PropertiesDialog::tr("Link");
    default:
        return PropertiesDialog::tr("Special file");
    }
}

// Links and what they lead to.
QString linkTypeName(ipc::DirEntry::Type target)
{
    switch (target) {
    case ipc::DirEntry::Type::TYPE_FILE:
        return PropertiesDialog::tr("Link to a file");
    case ipc::DirEntry::Type::TYPE_DIRECTORY:
        return PropertiesDialog::tr("Link to a folder");
    case ipc::DirEntry::Type::TYPE_UNSPECIFIED:
        return PropertiesDialog::tr("Broken link");
    default:
        return PropertiesDialog::tr("Link");
    }
}

// Why the core could not read something.
QString readErrorText(const QString &code, const QString &message)
{
    if (code == QLatin1String("not_found"))
        return PropertiesDialog::tr("This does not exist any more.");
    if (code == QLatin1String("permission_denied"))
        return PropertiesDialog::tr("You do not have permission to read this.");
    if (code == CoreClient::CodeCoreLost)
        return PropertiesDialog::tr("Reading was interrupted.");
    if (code == QLatin1String("connection_lost") || code == QLatin1String("not_connected") ||
        code == CoreClient::CodeNotReady)
        return ConnectionManager::errorText(code, message);
    return message;
}

QString sizeText(quint64 bytes)
{
    const QLocale locale;
    const QString exact = PropertiesDialog::tr("%1 bytes").arg(locale.toString(bytes));
    if (bytes < 1024)
        return exact;
    return QStringLiteral("%1 (%2)").arg(locale.formattedDataSize(qint64(bytes)), exact);
}

} // namespace

QString symbolicMode(quint32 mask, quint32 mode, bool executeIfAny)
{
    struct Who
    {
        QChar name;
        int shift;
        quint32 special;
    };
    static constexpr Who all[] = {{u'u', 6, SetUid}, {u'g', 3, SetGid}, {u'o', 0, 0}};
    QStringList changes;
    QStringList who;
    for (const Who &w : all) {
        QString added;
        QString removed;
        const quint32 bits = mask >> w.shift & 07;
        const quint32 values = mode >> w.shift & 07;
        for (const auto &[bit, letter] : {std::pair{4u, u'r'}, {2u, u'w'}, {1u, u'x'}}) {
            if (!(bits & bit))
                continue;
            if (values & bit)
                added += letter == u'x' && executeIfAny ? u'X' : letter;
            else
                removed += letter;
        }
        if (mask & w.special)
            (mode & w.special ? added : removed) += u's';
        QString change;
        if (!added.isEmpty())
            change += u'+' + added;
        if (!removed.isEmpty())
            change += u'-' + removed;
        if (change.isEmpty())
            continue;
        // "go-w" rather than "g-w,o-w".
        if (!changes.isEmpty() && changes.last() == change) {
            who.last() += w.name;
            continue;
        }
        changes.append(change);
        who.append(QString(w.name));
    }
    for (qsizetype i = 0; i < changes.size(); ++i)
        changes[i].prepend(who[i]);
    if (mask & Sticky)
        changes.append(mode & Sticky ? QStringLiteral("+t") : QStringLiteral("-t"));
    return changes.join(u',');
}

PropertiesDialog::PropertiesDialog(CoreClient *core, ConnectionManager *connections,
                                   const Target &target, QWidget *parent)
    : QDialog(parent)
    , m_core(core)
    , m_connections(connections)
    , m_target(target)
    , m_title(plainLabel(tr("Reading…")))
    , m_general(new QFormLayout)
    , m_permissions(new QGroupBox(tr("Permissions"), this))
    , m_octal(new QLineEdit(m_permissions))
    , m_owner(new QGroupBox(tr("Owner"), this))
    , m_user(new QLineEdit(m_owner))
    , m_uid(new QLabel(m_owner))
    , m_group(new QLineEdit(m_owner))
    , m_gid(new QLabel(m_owner))
    , m_recursive(new QCheckBox(tr("Apply to everything inside the folders"), this))
    , m_executeIfAny(new QCheckBox(tr("Execute only for folders and programs"), this))
    , m_hint(plainLabel())
    , m_summary(plainLabel())
    , m_buttons(new QDialogButtonBox(QDialogButtonBox::Close, this))
    , m_apply(m_buttons->addButton(tr("Apply"), QDialogButtonBox::AcceptRole))
{
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Properties"));
    // The panel may go elsewhere while the dialog is open. Lends belong to
    // their root shell.
    if (m_target.connection && m_connections)
        m_connections->retain(m_target.connection);

    QFont bold = m_title->font();
    bold.setBold(true);
    m_title->setFont(bold);
    m_general->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

    auto *grid = new QGridLayout;
    const auto addBit = [this](quint32 bit, const QString &text, const QString &name) {
        int n = 0;
        while (1u << n != bit)
            ++n;
        auto *box = new QCheckBox(text, m_permissions);
        box->setObjectName(QStringLiteral("mode%1").arg(bit, 4, 8, QChar(u'0')));
        box->setAccessibleName(name);
        connect(box, &QCheckBox::clicked, this, [this, bit] {
            m_touched |= bit;
            updateOctal();
            updateChanges();
        });
        m_bits[size_t(n)] = box;
        return box;
    };
    const QString rights[] = {tr("Read"), tr("Write"), tr("Execute")};
    const QString people[] = {tr("Owner"), tr("Group"), tr("Others")};
    for (int row = 0; row < 3; ++row) {
        grid->addWidget(new QLabel(people[row], m_permissions), row, 0);
        for (int column = 0; column < 3; ++column)
            grid->addWidget(addBit(0400u >> (row * 3 + column), rights[column],
                                   people[row] + QStringLiteral(": ") + rights[column]),
                            row, column + 1);
    }
    grid->addWidget(new QLabel(tr("Special"), m_permissions), 3, 0);
    grid->addWidget(addBit(SetUid, tr("Set user ID"), tr("Set user ID")), 3, 1);
    grid->addWidget(addBit(SetGid, tr("Set group ID"), tr("Set group ID")), 3, 2);
    grid->addWidget(addBit(Sticky, tr("Sticky"), tr("Sticky")), 3, 3);
    auto *octalLabel = new QLabel(tr("Octal"), m_permissions);
    octalLabel->setBuddy(m_octal);
    m_octal->setObjectName(QStringLiteral("octal"));
    m_octal->setValidator(
        new QRegularExpressionValidator(QRegularExpression(QStringLiteral("[0-7]{0,4}")), m_octal));
    m_octal->setToolTip(tr("Three digits keep the special permissions; four digits set them too."));
    m_octal->setMaximumWidth(m_octal->fontMetrics().averageCharWidth() * 14);
    connect(m_octal, &QLineEdit::textEdited, this, &PropertiesDialog::onOctalEdited);
    connect(m_octal, &QLineEdit::editingFinished, this, &PropertiesDialog::updateOctal);
    m_octal->installEventFilter(this);
    grid->addWidget(octalLabel, 4, 0);
    grid->addWidget(m_octal, 4, 1);
    grid->setColumnStretch(4, 1);
    m_permissions->setLayout(grid);

    auto *owner = new QGridLayout;
    const auto addOwner = [this, owner](int row, const QString &text, QLineEdit *edit,
                                        QLabel *number) {
        auto *label = new QLabel(text, m_owner);
        label->setBuddy(edit);
        edit->setToolTip(tr("A name or a number"));
        connect(edit, &QLineEdit::textEdited, this, &PropertiesDialog::updateChanges);
        owner->addWidget(label, row, 0);
        owner->addWidget(edit, row, 1);
        owner->addWidget(number, row, 2);
    };
    m_user->setObjectName(QStringLiteral("user"));
    m_group->setObjectName(QStringLiteral("group"));
    addOwner(0, tr("User"), m_user, m_uid);
    addOwner(1, tr("Group"), m_group, m_gid);
    m_owner->setLayout(owner);

    m_recursive->setObjectName(QStringLiteral("recursive"));
    m_executeIfAny->setObjectName(QStringLiteral("executeIfAny"));
    m_executeIfAny->setChecked(true);
    m_executeIfAny->setToolTip(tr("Files that nobody can execute stay that way, like X in chmod."));
    connect(m_recursive, &QCheckBox::toggled, this, &PropertiesDialog::updateChanges);
    connect(m_executeIfAny, &QCheckBox::toggled, this, &PropertiesDialog::updateChanges);
    auto *execute = new QHBoxLayout;
    execute->addSpacing(24);
    execute->addWidget(m_executeIfAny);

    m_hint->setObjectName(QStringLiteral("hint"));
    m_summary->setObjectName(QStringLiteral("summary"));
    m_apply->setObjectName(QStringLiteral("apply"));
    connect(m_apply, &QPushButton::clicked, this, &PropertiesDialog::apply);
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_title);
    layout->addLayout(m_general);
    layout->addWidget(m_permissions);
    layout->addWidget(m_owner);
    layout->addWidget(m_recursive);
    layout->addLayout(execute);
    layout->addWidget(m_hint);
    layout->addWidget(m_summary);
    layout->addStretch();
    layout->addWidget(m_buttons);
    setMinimumWidth(460);
    for (QWidget *widget : std::initializer_list<QWidget *>{
             m_permissions, m_owner, m_recursive, m_executeIfAny, m_hint, m_summary, m_apply})
        widget->hide();

    ipc::PropertiesRequest properties;
    properties.setConnectionId(m_target.connection);
    properties.setDir(m_target.dir);
    properties.setNames(m_target.names);
    ipc::Request request;
    request.setProperties(properties);
    m_properties = m_core->call(request);
    connect(m_properties, &CoreCall::finished, this, [this](const ipc::Response &response) {
        if (response.hasProperties())
            showProperties(response.properties());
        else
            failed(response.error().code(), response.error().message());
    });
}

PropertiesDialog::~PropertiesDialog()
{
    for (const QPointer<CoreCall> &running : {m_properties, m_measure}) {
        if (running)
            running->cancel();
    }
    if (m_target.connection && m_connections)
        m_connections->release(m_target.connection);
}

// Names and link targets come from the disk or a server: not rich text.
QLabel *PropertiesDialog::plainLabel(const QString &text)
{
    auto *label = new QLabel(text, this);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return label;
}

void PropertiesDialog::fit()
{
    layout()->invalidate();
    layout()->activate();
    const int width = std::max(this->width(), layout()->totalMinimumSize().width());
    const int wanted = layout()->hasHeightForWidth() ? layout()->totalHeightForWidth(width)
                                                     : layout()->totalSizeHint().height();
    resize(width, std::max(height(), wanted));
}

void PropertiesDialog::failed(const QString &code, const QString &message)
{
    if (code == QLatin1String("connection_lost") && m_connections)
        m_connections->markLost(m_target.connection);
    m_title->setText(tr("Could not read the properties"));
    m_hint->setText(readErrorText(code, message));
    m_hint->show();
    fit();
}

void PropertiesDialog::showProperties(const ipc::PropertiesResponse &p)
{
    // The folder itself was asked for: now its name is known.
    const bool single = p.count() == 1;
    if (m_target.names.isEmpty()) {
        m_target.dir = p.location();
        m_target.names = {p.name()};
    }
    m_title->setText(single ? p.name() : tr("%n item(s)", nullptr, int(p.count())));
    const auto add = [this](const QString &label, const QString &text) {
        QLabel *value = plainLabel(text);
        m_general->addRow(label, value);
        // Now, not later from the event loop: fit() needs it.
        value->show();
        m_general->labelForField(value)->show();
        return value;
    };
    const bool link = p.type() == ipc::DirEntry::Type::TYPE_SYMLINK;
    if (single)
        add(tr("Type:"), link ? linkTypeName(p.targetType()) : typeName(p.type()));
    if (single && link)
        add(tr("Leads to:"), p.linkTarget());
    add(tr("Location:"),
        m_target.destination.isEmpty() ? p.location() : m_target.destination + u':' + p.location());
    if (!(single && link)) {
        m_size = add(tr("Size:"), sizeText(p.size()));
        m_size->setObjectName(QStringLiteral("size"));
    }
    if (single && p.modifiedUnixMs() != 0)
        add(tr("Modified:"), QLocale().toString(QDateTime::fromMSecsSinceEpoch(p.modifiedUnixMs()),
                                                QLocale::LongFormat));

    m_canChange = p.canChangeMode() || p.canChangeUser() || p.canChangeGroup();
    m_hasFiles = p.count() > p.folders() + p.links();
    if (p.hasMode())
        showPermissions(p);
    if (p.hasOwner())
        showOwner(p);
    showHint(p);
    m_recursive->setVisible(m_canChange && p.folders() > 0);
    m_executeIfAny->setVisible(m_canChange && p.canChangeMode() && p.folders() > 0);
    m_summary->setVisible(m_canChange);
    m_apply->setVisible(m_canChange);
    if (m_canChange) {
        m_buttons->button(QDialogButtonBox::Close)->setText(tr("Cancel"));
        m_apply->setDefault(true);
    }
    updateChanges();
    if (p.folders() > 0)
        measure();
    fit();
}

void PropertiesDialog::showPermissions(const ipc::PropertiesResponse &p)
{
    m_modeAll = p.modeAll();
    m_modeAny = p.modeAny();
    for (int n = 0; n < ModeBits; ++n) {
        const quint32 bit = 1u << n;
        QCheckBox *box = m_bits[size_t(n)];
        const bool differs = (m_modeAny & bit) && !(m_modeAll & bit);
        box->setTristate(differs);
        box->setCheckState(differs             ? Qt::PartiallyChecked
                           : (m_modeAll & bit) ? Qt::Checked
                                               : Qt::Unchecked);
        box->setEnabled(p.canChangeMode());
    }
    m_octal->setReadOnly(!p.canChangeMode());
    updateOctal();
    m_permissions->show();
}

void PropertiesDialog::showOwner(const ipc::PropertiesResponse &p)
{
    const auto show = [](QLineEdit *edit, QLabel *number, bool same, quint32 id,
                         const QString &name, bool canChange) {
        const QString text = !same ? QString() : name.isEmpty() ? QString::number(id) : name;
        edit->setText(text);
        edit->setPlaceholderText(same ? QString() : tr("Different"));
        edit->setReadOnly(!canChange);
        edit->setFrame(canChange);
        if (!canChange) {
            // Like plain text, not like a field.
            QPalette palette = edit->palette();
            palette.setBrush(QPalette::Base, Qt::transparent);
            edit->setPalette(palette);
        }
        number->setText(same && !name.isEmpty() ? QString::number(id) : QString());
        return text;
    };
    m_oldUser = show(m_user, m_uid, p.sameUser(), p.uid(), p.user(), p.canChangeUser());
    m_oldGroup = show(m_group, m_gid, p.sameGroup(), p.gid(), p.group(), p.canChangeGroup());
    m_owner->show();
}

// Why something cannot be changed.
void PropertiesDialog::showHint(const ipc::PropertiesResponse &p)
{
    QString text;
    if (!p.hasOwner())
        return;
    if (p.count() == 1 && p.name() == p.location())
        text = tr("The root folder cannot be changed here.");
    else if (p.hasMode() && !p.canChangeMode())
        text = tr("Only the owner and root can change this. To work as root, run “sudo -s” in "
                  "the terminal.");
    else if (p.hasMode() && !p.canChangeUser())
        text = tr("Only root can change the user. To work as root, run “sudo -s” in the "
                  "terminal.");
    else if (!p.hasMode())
        text = tr("A link has no permissions of its own.");
    m_hint->setText(text);
    m_hint->setVisible(!text.isEmpty());
}

void PropertiesDialog::measure()
{
    m_size->setText(tr("Counting…"));
    ipc::MeasureRequest measure;
    measure.setConnectionId(m_target.connection);
    measure.setDir(m_target.dir);
    // The root folder is its own location: it has no name there.
    if (m_target.names != QStringList{m_target.dir})
        measure.setNames(m_target.names);
    ipc::Request request;
    request.setMeasure(measure);
    m_measure = m_core->call(request);
    connect(m_measure, &CoreCall::eventReceived, this, [this](const ipc::Event &event) {
        if (event.hasMeasureProgress())
            showMeasured(event.measureProgress(), false);
    });
    connect(m_measure, &CoreCall::finished, this, [this](const ipc::Response &response) {
        if (response.hasMeasure())
            showMeasured(response.measure(), true);
        else
            m_size->setText(
                tr("Unknown: %1")
                    .arg(readErrorText(response.error().code(), response.error().message())));
    });
}

void PropertiesDialog::showMeasured(const ipc::MeasureProgress &m, bool done)
{
    QString text = sizeText(m.bytes()) + u'\n' + tr("%n file(s)", nullptr, int(m.files())) +
                   QStringLiteral(", ") + tr("%n folder(s)", nullptr, int(m.folders()));
    if (m.unreadable() > 0)
        text += QStringLiteral(", ") + tr("%n not readable", nullptr, int(m.unreadable()));
    if (!done)
        text += u'\n' + tr("Counting…");
    m_size->setText(text);
    fit();
}

void PropertiesDialog::onOctalEdited(const QString &text)
{
    if (text.size() >= 3) {
        const quint32 mode = text.toUInt(nullptr, 8);
        const quint32 typed =
            text.size() == 4 ? SetUid | SetGid | Sticky | Permissions : Permissions;
        for (int n = 0; n < ModeBits; ++n) {
            if (typed & 1u << n)
                m_bits[size_t(n)]->setCheckState(mode & 1u << n ? Qt::Checked : Qt::Unchecked);
        }
        m_touched |= typed;
    }
    updateChanges();
}

void PropertiesDialog::updateOctal()
{
    quint32 mode = 0;
    bool differs = false;
    for (int n = 0; n < ModeBits; ++n) {
        differs = differs || m_bits[size_t(n)]->checkState() == Qt::PartiallyChecked;
        if (m_bits[size_t(n)]->checkState() == Qt::Checked)
            mode |= 1u << n;
    }
    m_octal->setText(
        differs ? QString()
                : QStringLiteral("%1").arg(mode, mode > Permissions ? 4 : 3, 8, QChar(u'0')));
    m_octal->setPlaceholderText(differs ? tr("Different") : QString());
    updateChanges();
}

bool PropertiesDialog::octalUnfinished() const
{
    if (m_permissions->isHidden() || m_octal->text().size() >= 3)
        return false;
    // Empty is right while the entries differ.
    return !m_octal->text().isEmpty() ||
           std::none_of(m_bits.begin(), m_bits.end(), [](const QCheckBox *box) {
               return box->checkState() == Qt::PartiallyChecked;
           });
}

bool PropertiesDialog::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_octal && event->type() == QEvent::KeyPress && octalUnfinished()) {
        const int key = static_cast<QKeyEvent *>(event)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter) {
            // Show what the boxes say, and let the user look at it: this key
            // must not also press Apply.
            updateOctal();
            m_octal->selectAll();
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

AttributeChanges PropertiesDialog::changes() const
{
    AttributeChanges a;
    const auto owner = [&a](const QLineEdit *edit, const QString &old) {
        const QString text = edit->text().trimmed();
        // Typing the same name again counts for what is inside, too.
        return text != old || (a.recursive && edit->isModified()) ? text : QString();
    };
    a.recursive = m_recursive->isChecked() && !m_recursive->isHidden();
    a.user = owner(m_user, m_oldUser);
    a.group = owner(m_group, m_oldGroup);
    const bool newOwner = !a.user.isEmpty() || !a.group.isEmpty();
    a.executeIfAny = a.recursive && m_executeIfAny->isChecked();
    for (int n = 0; n < ModeBits; ++n) {
        const quint32 bit = 1u << n;
        const Qt::CheckState state = m_bits[size_t(n)]->checkState();
        if (state == Qt::PartiallyChecked)
            continue;
        const quint32 value = state == Qt::Checked ? bit : 0;
        const bool changed = value ? !(m_modeAll & bit) : (m_modeAny & bit) != 0;
        // Inside the folders, a permission may differ from what is shown. A
        // new owner takes setuid and setgid away: set again, they come back.
        const bool again = a.recursive || (newOwner && (bit & (SetUid | SetGid)));
        if (changed || (again && (m_touched & bit))) {
            a.modeMask |= bit;
            a.mode |= value;
        }
    }
    return a;
}

void PropertiesDialog::updateChanges()
{
    const AttributeChanges a = changes();
    m_executeIfAny->setEnabled(a.recursive);
    QStringList parts;
    if (a.modeMask)
        parts.append(tr("permissions %1").arg(symbolicMode(a.modeMask, a.mode, a.executeIfAny)));
    if (!a.user.isEmpty())
        parts.append(tr("user %1").arg(a.user));
    if (!a.group.isEmpty())
        parts.append(tr("group %1").arg(a.group));
    QString summary =
        parts.isEmpty() ? tr("Nothing to change")
        : a.recursive
            ? tr("Changes, also inside the folders: %1").arg(parts.join(QStringLiteral(", ")))
            : tr("Changes: %1").arg(parts.join(QStringLiteral(", ")));
    const bool newOwner = !a.user.isEmpty() || !a.group.isEmpty();
    if (m_hasFiles && newOwner && (m_modeAny & (SetUid | SetGid) & ~a.modeMask)) {
        summary += u'\n' + tr("The new owner takes “Set user ID” and “Set group ID” away from "
                              "programs.");
        // Inside folders, that would set them for every file.
        if (!a.recursive)
            summary += u' ' + tr("To keep them, uncheck them and check them again.");
    }
    m_summary->setText(summary);
    m_apply->setEnabled(m_canChange && !parts.isEmpty() && !octalUnfinished());
    fit();
}

void PropertiesDialog::apply()
{
    CopyJob::Spec spec;
    spec.srcDestination = m_target.destination;
    spec.srcDir = m_target.dir;
    spec.names = m_target.names;
    spec.kind = CopyJob::Kind::Attributes;
    spec.attributes = changes();
    accept();
    emit changeRequested(spec);
}

} // namespace dirhatch
