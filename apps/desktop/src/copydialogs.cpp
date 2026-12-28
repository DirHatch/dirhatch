// SPDX-License-Identifier: MPL-2.0

#include "copydialogs.h"

#include "copyjob.h"
#include "coreclient.h"

#include <QCheckBox>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QTimer>
#include <QVBoxLayout>

namespace dirhatch {

namespace {

QString dataSize(qint64 bytes)
{
    return QLocale().formattedDataSize(bytes);
}

QString when(qint64 ms)
{
    return QLocale().toString(QDateTime::fromMSecsSinceEpoch(ms), QLocale::ShortFormat);
}

QString duration(qint64 seconds)
{
    if (seconds < 60)
        return QCoreApplication::translate("dirhatch::CopyProgressDialog", "%n s", nullptr,
                                           int(seconds));
    if (seconds < 3600)
        return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QChar(u'0'));
    return QStringLiteral("%1:%2:%3")
        .arg(seconds / 3600)
        .arg(seconds / 60 % 60, 2, 10, QChar(u'0'))
        .arg(seconds % 60, 2, 10, QChar(u'0'));
}

QString fileName(const QString &path)
{
    const qsizetype cut = std::max(path.lastIndexOf(u'/'), path.lastIndexOf(u'\\'));
    return path.mid(cut + 1);
}

// What a job does, for window titles and the status bar.
QString activity(const CopyJob *job)
{
    switch (job->spec().kind) {
    case CopyJob::Kind::Copy:
        break;
    case CopyJob::Kind::Move:
        return CopyProgressDialog::tr("Moving");
    case CopyJob::Kind::Delete:
        return CopyProgressDialog::tr("Deleting");
    case CopyJob::Kind::Attributes:
        return CopyProgressDialog::tr("Changing");
    }
    return CopyProgressDialog::tr("Copying");
}

} // namespace

bool askCopyDestination(QWidget *parent, bool move, const QStringList &names, QString *dest,
                        bool *direct, const std::function<bool(const QString &)> &canDirect)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(move ? QDialog::tr("Move") : QDialog::tr("Copy"));
    const QString what = names.size() == 1 ? QStringLiteral("“%1”").arg(names.first())
                                           : QDialog::tr("%n item(s)", nullptr, int(names.size()));
    auto *label = new QLabel(move ? QDialog::tr("Move %1 to:").arg(what)
                                  : QDialog::tr("Copy %1 to:").arg(what),
                             &dialog);
    label->setTextFormat(Qt::PlainText);
    auto *edit = new QLineEdit(*dest, &dialog);
    edit->setMinimumWidth(480);
    edit->selectAll();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)
        ->setText(move ? QDialog::tr("Move") : QDialog::tr("Copy"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(label);
    layout->addWidget(edit);
    layout->addWidget(new QLabel(QDialog::tr("A folder, user@host:/path, or a new name for "
                                             "one item."),
                                 &dialog));
    auto *directBox = new QCheckBox(QDialog::tr("Copy directly between the servers"), &dialog);
    directBox->setToolTip(QDialog::tr(
        "The source server sends the files straight to the destination with rsync or scp, "
        "instead of through this computer. For this copy, the source server can use your SSH "
        "agent to log in to the destination. Pausing is not possible."));
    QSettings settings;
    directBox->setChecked(settings.value(QStringLiteral("copy/direct"), false).toBool());
    const auto updateDirect = [&] {
        directBox->setVisible(direct && canDirect && canDirect(edit->text().trimmed()));
    };
    QObject::connect(edit, &QLineEdit::textChanged, &dialog, updateDirect);
    updateDirect();
    layout->addWidget(directBox);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted || edit->text().trimmed().isEmpty())
        return false;
    *dest = edit->text().trimmed();
    if (direct) {
        // The dialog is closed now, so its boxes are not visible: ask
        // whether it was offered, not whether it is shown.
        const bool offered = !directBox->isHidden();
        *direct = offered && directBox->isChecked();
        if (offered)
            settings.setValue(QStringLiteral("copy/direct"), directBox->isChecked());
    }
    return true;
}

bool askNewName(QWidget *parent, bool move, bool folder, const QString &name, QString *newName)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(move ? QDialog::tr("Rename") : QDialog::tr("Copy"));
    auto *label = new QLabel(move ? QDialog::tr("Rename “%1” to:").arg(name)
                                  : QDialog::tr("Copy “%1” in this folder as:").arg(name),
                             &dialog);
    label->setTextFormat(Qt::PlainText);
    auto *edit = new QLineEdit(*newName, &dialog);
    edit->setMinimumWidth(480);
    // Select the name without its extension, so typing keeps ".txt".
    const qsizetype dot = folder ? -1 : newName->lastIndexOf(u'.');
    edit->setSelection(0, int(dot > 0 ? dot : newName->size()));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)
        ->setText(move ? QDialog::tr("Rename") : QDialog::tr("Copy"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(label);
    layout->addWidget(edit);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted || edit->text().trimmed().isEmpty())
        return false;
    *newName = edit->text().trimmed();
    return true;
}

QString suggestedCopyName(const QString &name)
{
    const qsizetype dot = name.lastIndexOf(u'.');
    if (dot > 0)
        return name.left(dot) + QStringLiteral(" (2)") + name.mid(dot);
    return name + QStringLiteral(" (2)");
}

void askCopyQuestion(QWidget *parent, CopyJob *job, const ipc::CopyQuestion &question)
{
    QPointer<QWidget> owner(parent);
    QPointer<CopyJob> target(job);
    QTimer::singleShot(0, job, [owner, target, question] {
        if (!target || target->isDone())
            return;
        const quint32 id = question.questionId();
        const bool exists = question.kind() == ipc::CopyQuestion::Kind::KIND_EXISTS;
        const bool unsafe = question.kind() == ipc::CopyQuestion::Kind::KIND_UNSAFE;
        const CopyJob::Kind kind = target->spec().kind;

        QDialog dialog(owner);
        dialog.setWindowTitle(exists   ? QDialog::tr("File Exists")
                              : unsafe ? QDialog::tr("Folder Others Can Change")
                              : kind == CopyJob::Kind::Move       ? QDialog::tr("Move Error")
                              : kind == CopyJob::Kind::Delete     ? QDialog::tr("Delete Error")
                              : kind == CopyJob::Kind::Attributes ? QDialog::tr("Properties Error")
                                                                  : QDialog::tr("Copy Error"));
        auto *layout = new QVBoxLayout(&dialog);
        // Names and errors come from the disk or a server: not rich text.
        const auto plain = [&dialog](const QString &text) {
            auto *label = new QLabel(text, &dialog);
            label->setTextFormat(Qt::PlainText);
            return label;
        };
        if (exists && question.direct()) {
            auto *text =
                plain(QDialog::tr("Some items already exist at the destination, for example “%1”.\n"
                                  "A direct copy answers once for all of them.")
                          .arg(fileName(question.dst())));
            text->setWordWrap(true);
            layout->addWidget(text);
        } else if (exists) {
            layout->addWidget(
                plain(QDialog::tr("“%1” already exists.").arg(fileName(question.dst()))));
            auto *details = new QFormLayout;
            details->addRow(QDialog::tr("New:"), new QLabel(QStringLiteral("%1, %2").arg(
                                                                dataSize(question.srcSize()),
                                                                when(question.srcModifiedUnixMs())),
                                                            &dialog));
            details->addRow(
                QDialog::tr("Existing:"),
                new QLabel(QStringLiteral("%1, %2").arg(dataSize(question.dstSize()),
                                                        when(question.dstModifiedUnixMs())),
                           &dialog));
            layout->addLayout(details);
            auto *path = plain(question.dst());
            path->setTextInteractionFlags(Qt::TextSelectableByMouse);
            layout->addWidget(path);
        } else if (unsafe) {
            auto *text =
                plain(QDialog::tr("This panel works as root, and %1. They could swap an item there "
                                  "for a link, and DirHatch would change other files as root.\n\n"
                                  "Continue only if you trust them.\n\nFolder: %2")
                          .arg(question.error(), question.src()));
            text->setWordWrap(true);
            text->setTextInteractionFlags(Qt::TextSelectableByMouse);
            layout->addWidget(text);
        } else {
            const QString failed =
                kind == CopyJob::Kind::Move         ? QDialog::tr("Could not move “%1”:\n%2")
                : kind == CopyJob::Kind::Delete     ? QDialog::tr("Could not delete “%1”:\n%2")
                : kind == CopyJob::Kind::Attributes ? QDialog::tr("Could not change “%1”:\n%2")
                                                    : QDialog::tr("Could not copy “%1”:\n%2");
            auto *text = plain(failed.arg(fileName(question.src()), question.error()));
            text->setWordWrap(true);
            text->setTextInteractionFlags(Qt::TextSelectableByMouse);
            layout->addWidget(text);
        }
        auto *all = new QCheckBox(exists   ? QDialog::tr("Do this for all remaining files")
                                  : unsafe ? QDialog::tr("Do this for all such folders")
                                           : QDialog::tr("Skip all remaining errors"),
                                  &dialog);
        layout->addWidget(all);
        all->setVisible(!question.direct());

        auto *buttons = new QDialogButtonBox(&dialog);
        CopyJob::Action chosen = CopyJob::Action::Cancel;
        const auto add = [&](const QString &text, CopyJob::Action action) {
            QPushButton *button = buttons->addButton(text, QDialogButtonBox::AcceptRole);
            QObject::connect(button, &QPushButton::clicked, &dialog, [&, action] {
                chosen = action;
                dialog.accept();
            });
            return button;
        };
        if (exists && question.direct()) {
            add(QDialog::tr("Overwrite"), CopyJob::Action::Overwrite)->setDefault(true);
            if (!question.overwriteOnly()) {
                add(QDialog::tr("Overwrite if Newer"), CopyJob::Action::OverwriteIfNewer);
                add(QDialog::tr("Skip Existing"), CopyJob::Action::Skip);
            }
        } else if (exists) {
            add(QDialog::tr("Overwrite"), CopyJob::Action::Overwrite)->setDefault(true);
            add(QDialog::tr("Overwrite if Newer"), CopyJob::Action::OverwriteIfNewer);
            add(QDialog::tr("Skip"), CopyJob::Action::Skip);
            add(QDialog::tr("Rename…"), CopyJob::Action::Rename);
        } else if (unsafe) {
            add(QDialog::tr("Skip"), CopyJob::Action::Skip)->setDefault(true);
            add(QDialog::tr("Continue"), CopyJob::Action::Continue);
        } else {
            add(QDialog::tr("Retry"), CopyJob::Action::Retry)->setDefault(true);
            add(QDialog::tr("Skip"), CopyJob::Action::Skip);
        }
        QPushButton *cancel = buttons->addButton(QDialogButtonBox::Cancel);
        QObject::connect(cancel, &QPushButton::clicked, &dialog, &QDialog::reject);
        layout->addWidget(buttons);

        dialog.exec();
        if (!target || target->isDone())
            return;
        QString newName;
        // A rename for all uses free names; otherwise ask for one.
        if (chosen == CopyJob::Action::Rename && !all->isChecked()) {
            bool ok = false;
            newName = QInputDialog::getText(owner, QDialog::tr("Rename"), QDialog::tr("New name:"),
                                            QLineEdit::Normal,
                                            suggestedCopyName(fileName(question.dst())), &ok);
            if (!target || target->isDone())
                return;
            if (!ok || newName.trimmed().isEmpty())
                chosen = CopyJob::Action::Skip;
        }
        target->answer(id, chosen, newName.trimmed(),
                       question.direct() || (all->isChecked() && chosen != CopyJob::Action::Retry));
    });
}

CopyProgressDialog::CopyProgressDialog(CopyJob *job, QWidget *parent)
    : QDialog(parent)
    , m_job(job)
    , m_title(new QLabel(this))
    , m_current(new QLabel(this))
    , m_bar(new QProgressBar(this))
    , m_counts(new QLabel(this))
    , m_speed(new QLabel(this))
    , m_pause(new QPushButton(this))
{
    setWindowTitle(activity(job));
    m_baseTitle = windowTitle();
    setMinimumWidth(520);
    m_title->setTextFormat(Qt::PlainText);
    m_current->setTextFormat(Qt::PlainText);
    m_bar->setRange(0, 1000);

    auto *background = new QPushButton(tr("Background"), this);
    background->setToolTip(tr("Hide this window; the work goes on. Click its button in the "
                              "status bar to show it again."));
    auto *cancel = new QPushButton(tr("Cancel"), this);
    connect(background, &QPushButton::clicked, this, &QDialog::hide);
    connect(cancel, &QPushButton::clicked, job, &CopyJob::cancel);
    connect(m_pause, &QPushButton::clicked, job, [job] { job->setPaused(!job->isPaused()); });

    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    buttons->addWidget(m_pause);
    buttons->addWidget(background);
    buttons->addWidget(cancel);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_title);
    layout->addWidget(m_current);
    layout->addWidget(m_bar);
    layout->addWidget(m_counts);
    layout->addWidget(m_speed);
    layout->addLayout(buttons);

    connect(job, &CopyJob::progressChanged, this, &CopyProgressDialog::update);
    connect(job, &CopyJob::pausedChanged, this, &CopyProgressDialog::update);
    update();
}

QString CopyProgressDialog::method(const CopyJob *job)
{
    const CopyJob::Spec &spec = job->spec();
    if (spec.inPlace())
        return {};
    if (!job->progress().method.isEmpty())
        return job->progress().method;
    if (job->progress().onServer)
        return tr("on the server");
    if (spec.direct)
        return tr("direct"); // until the server has picked rsync or scp
    if (!spec.srcDestination.isEmpty() || !spec.dstDestination.isEmpty())
        return QStringLiteral("SFTP");
    return {};
}

QString CopyProgressDialog::summary(const CopyJob *job)
{
    const CopyJob::Progress &p = job->progress();
    const QString verb = activity(job);
    const int percent = p.bytesTotal > 0   ? int(p.bytesDone * 100 / p.bytesTotal)
                        : p.filesTotal > 0 ? int(p.filesDone * 100 / p.filesTotal)
                                           : 0;
    const QString text = job->state() == CopyJob::State::Connecting
                             ? tr("%1: connecting…").arg(verb)
                         : p.scanning      ? tr("%1: counting…").arg(verb)
                         : job->isPaused() ? tr("%1 %2% (paused)").arg(verb).arg(percent)
                                           : tr("%1 %2%").arg(verb).arg(percent);
    const QString how = method(job);
    return how.isEmpty() ? text : QStringLiteral("%1 (%2)").arg(text, how);
}

void CopyProgressDialog::update()
{
    const CopyJob::Spec &spec = m_job->spec();
    const CopyJob::Progress &p = m_job->progress();
    const QString what = spec.names.size() == 1 ? QStringLiteral("“%1”").arg(spec.names.first())
                                                : tr("%n item(s)", nullptr, int(spec.names.size()));
    const bool move = spec.kind == CopyJob::Kind::Move;
    if (spec.inPlace())
        m_title->setText(
            (spec.kind == CopyJob::Kind::Delete ? tr("Deleting %1 in %2") : tr("Changing %1 in %2"))
                .arg(what, spec.srcDestination.isEmpty()
                               ? spec.srcDir
                               : spec.srcDestination + u':' + spec.srcDir));
    else if (spec.direct)
        m_title->setText((move ? tr("Moving %1 directly from %2 to %3 with %4")
                               : tr("Copying %1 directly from %2 to %3 with %4"))
                             .arg(what, spec.srcDestination, spec.dstDestination + u':' + spec.dest,
                                  method(m_job)));
    else if (p.onServer)
        m_title->setText(
            (move ? tr("Moving %1 to %2 on the server") : tr("Copying %1 to %2 on the server"))
                .arg(what, spec.dstDestination + u':' + spec.dest));
    else if (!spec.srcDestination.isEmpty() && !spec.dstDestination.isEmpty() &&
             spec.srcDestination != spec.dstDestination)
        m_title->setText(
            (move ? tr("Moving %1 from %2 to %3 through this computer (SFTP)")
                  : tr("Copying %1 from %2 to %3 through this computer (SFTP)"))
                .arg(what, spec.srcDestination, spec.dstDestination + u':' + spec.dest));
    else
        m_title->setText((move ? tr("Moving %1 to %2") : tr("Copying %1 to %2"))
                             .arg(what, spec.dstDestination.isEmpty()
                                            ? spec.dest
                                            : spec.dstDestination + u':' + spec.dest));
    const QString how = method(m_job);
    setWindowTitle(how.isEmpty() ? m_baseTitle : QStringLiteral("%1 — %2").arg(m_baseTitle, how));
    m_current->setText(fontMetrics().elidedText(p.current, Qt::ElideMiddle, 500));

    if (m_job->state() == CopyJob::State::Connecting || p.scanning) {
        m_bar->setRange(0, 0); // busy
        m_counts->setText(m_job->state() == CopyJob::State::Connecting ? tr("Connecting…")
                          : spec.inPlace()
                              ? tr("Counting… %n item(s)", nullptr, int(p.filesTotal))
                              : tr("Counting… %n file(s), %1", nullptr, int(p.filesTotal))
                                    .arg(dataSize(p.bytesTotal)));
        m_speed->clear();
    } else {
        m_bar->setRange(0, 1000);
        const double part = p.bytesTotal > 0   ? double(p.bytesDone) / double(p.bytesTotal)
                            : p.filesTotal > 0 ? double(p.filesDone) / double(p.filesTotal)
                                               : 0.0;
        m_bar->setValue(int(part * 1000));
        if (spec.inPlace())
            m_counts->setText(tr("%1 of %n item(s)", nullptr, int(p.filesTotal)).arg(p.filesDone));
        else
            m_counts->setText(tr("%1 of %n file(s), %2 of %3", nullptr, int(p.filesTotal))
                                  .arg(p.filesDone)
                                  .arg(dataSize(p.bytesDone), dataSize(p.bytesTotal)));
        const double speed = m_job->speed();
        const qint64 left = m_job->secondsLeft();
        if (m_job->isPaused())
            m_speed->setText(tr("Paused"));
        else if (speed >= 0 && left >= 0)
            m_speed->setText(tr("%1/s, %2 left").arg(dataSize(qint64(speed)), duration(left)));
        else
            m_speed->clear();
    }
    m_pause->setText(m_job->isPaused() ? tr("Resume") : tr("Pause"));
    m_pause->setEnabled(!spec.direct);
    m_pause->setToolTip(spec.direct ? tr("A direct copy cannot be paused.") : QString());
}

} // namespace dirhatch
