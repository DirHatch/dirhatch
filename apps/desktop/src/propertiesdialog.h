// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "copyjob.h"

#include <QDialog>
#include <QPointer>

#include <array>

class QCheckBox;
class QDialogButtonBox;
class QFormLayout;
class QGroupBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace dirhatch::ipc {
class MeasureProgress;
class PropertiesResponse;
class Request;
} // namespace dirhatch::ipc

namespace dirhatch {

class ConnectionManager;
class CoreCall;
class CoreClient;

// The new permissions as chmod writes them, for example "g+w,o-rwx": the bits
// in mask change to those in mode. With executeIfAny, added execute bits are
// an X.
QString symbolicMode(quint32 mask, quint32 mode, bool executeIfAny);

// Shows the size, owner, and permissions of entries of one folder, and lets
// the user change what the core says can be changed. The size of folders is
// counted while the dialog is open. With several entries, a permission that
// only some of them have is partly checked, and stays as it is unless the
// user clicks it.
//
// Local files on Windows have no owner or permissions here.
class PropertiesDialog : public QDialog
{
    Q_OBJECT

public:
    struct Target
    {
        QString destination; // "" for the local disk
        quint64 connection = 0;
        QString dir;
        QStringList names; // empty: dir itself
    };

    PropertiesDialog(CoreClient *core, ConnectionManager *connections, const Target &target,
                     QWidget *parent = nullptr);
    ~PropertiesDialog() override;

    // What Apply changes now.
    AttributeChanges changes() const;

signals:
    // The user chose Apply; the dialog closes.
    void changeRequested(const dirhatch::CopyJob::Spec &spec);

protected:
    // Enter in an unfinished octal number does not apply it.
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    static constexpr int ModeBits = 12;

    void showProperties(const ipc::PropertiesResponse &p);
    void showPermissions(const ipc::PropertiesResponse &p);
    void showOwner(const ipc::PropertiesResponse &p);
    void showHint(const ipc::PropertiesResponse &p);
    void measure();
    void showMeasured(const ipc::MeasureProgress &m, bool done);
    void failed(const QString &code, const QString &message);
    void onOctalEdited(const QString &text);
    void updateOctal();
    // The octal number has too few digits, so it does not say what the boxes
    // say.
    bool octalUnfinished() const;
    // The Apply button and the text that says what it does.
    void updateChanges();
    void apply();
    // Makes the dialog high enough for its text, which changes and wraps.
    void fit();
    QLabel *plainLabel(const QString &text = {});

    CoreClient *m_core;
    QPointer<ConnectionManager> m_connections;
    Target m_target;
    QPointer<CoreCall> m_properties;
    QPointer<CoreCall> m_measure;

    // As read: which permissions all entries have, and which any has.
    quint32 m_modeAll = 0;
    quint32 m_modeAny = 0;
    // Bits that the user set, also to what they were: that matters for the
    // entries inside folders.
    quint32 m_touched = 0;
    // As first shown; empty if the entries differ.
    QString m_oldUser;
    QString m_oldGroup;
    bool m_canChange = false;
    // Not only folders and links.
    bool m_hasFiles = false;

    QLabel *m_title;
    QFormLayout *m_general;
    QLabel *m_size = nullptr;
    QGroupBox *m_permissions;
    std::array<QCheckBox *, ModeBits> m_bits{}; // m_bits[n]: the bit 1 << n
    QLineEdit *m_octal;
    QGroupBox *m_owner;
    QLineEdit *m_user;
    QLabel *m_uid;
    QLineEdit *m_group;
    QLabel *m_gid;
    QCheckBox *m_recursive;
    QCheckBox *m_executeIfAny;
    QLabel *m_hint;
    QLabel *m_summary;
    QDialogButtonBox *m_buttons;
    QPushButton *m_apply;
};

} // namespace dirhatch
