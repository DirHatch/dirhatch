// SPDX-License-Identifier: MPL-2.0

#include "updatedialog.h"

#include <QApplication>
#include <QCheckBox>
#include <QDesktopServices>
#include <QDir>
#include <QEvent>
#include <QFileIconProvider>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <QTextBrowser>
#include <QTextDocument>
#include <QUrl>
#include <QVBoxLayout>

namespace dirhatch {

namespace {

// Shows release notes. They come from the network: no HTML, no pictures or
// other files, and links open only in the browser.
class NotesView : public QTextBrowser
{
public:
    explicit NotesView(const QString &markdown, QWidget *parent)
        : QTextBrowser(parent)
        , m_markdown(markdown)
    {
        setOpenLinks(false);
        load();
        connect(this, &QTextBrowser::anchorClicked, this, [](const QUrl &link) {
            if (link.scheme() == QLatin1String("https"))
                QDesktopServices::openUrl(link);
        });
    }

protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }

    void changeEvent(QEvent *event) override
    {
        QTextBrowser::changeEvent(event);
        // Links keep the color they were read with: light or dark.
        if (event->type() == QEvent::PaletteChange)
            load();
    }

private:
    void load()
    {
        document()->setMarkdown(
            m_markdown, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) |
                            QTextDocument::MarkdownNoHTML);
        // Otherwise the cursor, and so the view, is at the end.
        moveCursor(QTextCursor::Start);
    }

    QString m_markdown;
};

QIcon appIcon()
{
    // Set only on Linux; macOS and Windows have it in the bundle / .exe.
    const QIcon icon = QApplication::windowIcon();
    if (!icon.isNull())
        return icon;
#ifdef Q_OS_MACOS
    const QString app =
        QDir::cleanPath(QCoreApplication::applicationDirPath() + QStringLiteral("/../.."));
#else
    const QString app = QCoreApplication::applicationFilePath();
#endif
    return QFileIconProvider().icon(QFileInfo(app));
}

QPointer<UpdateDialog> &openDialog()
{
    static QPointer<UpdateDialog> dialog;
    return dialog;
}

} // namespace

UpdateDialog *UpdateDialog::present(const Update &update, QWidget *parent, bool userAsked)
{
    QPointer<UpdateDialog> &dialog = openDialog();
    // An older one may be open since yesterday.
    if (dialog && (!dialog->isVisible() || dialog->m_update != update))
        delete dialog;
    if (!dialog) {
        dialog = new UpdateDialog(update, parent);
        dialog->setAttribute(Qt::WA_ShowWithoutActivating, !userAsked);
        dialog->show();
    }
    if (userAsked) {
        dialog->raise();
        dialog->activateWindow();
    }
    return dialog;
}

UpdateDialog::UpdateDialog(const Update &update, QWidget *parent)
    : QDialog(parent)
    , m_update(update)
{
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Software Update"));

    auto *icon = new QLabel(this);
    icon->setPixmap(appIcon().pixmap(QSize(64, 64), devicePixelRatio()));
    auto *title = new QLabel(tr("A new version of DirHatch is available!"), this);
    QFont bold = title->font();
    bold.setBold(true);
    title->setFont(bold);
    auto *text = new QLabel(tr("DirHatch %1 is now available. You have %2. Would you like to "
                               "download it now?")
                                .arg(update.version, QCoreApplication::applicationVersion()),
                            this);
    text->setObjectName(QStringLiteral("updateText"));
    text->setTextFormat(Qt::PlainText);
    text->setWordWrap(true);

    auto *notes = new NotesView(update.notes, this);
    notes->setObjectName(QStringLiteral("updateNotes"));

    auto *automatic = new QCheckBox(tr("Check for updates automatically"), this);
    automatic->setChecked(UpdateChecker::checksAutomatically());
    connect(automatic, &QCheckBox::toggled, UpdateChecker::instance(),
            &UpdateChecker::setChecksAutomatically);
    // The Help menu has the same switch.
    connect(UpdateChecker::instance(), &UpdateChecker::checksAutomaticallyChanged, automatic,
            &QCheckBox::setChecked);

    auto *skip = new QPushButton(tr("Skip This Version"), this);
    skip->setAutoDefault(false);
    connect(skip, &QPushButton::clicked, this, [this] {
        UpdateChecker::instance()->skip(m_update.version);
        close();
    });
    // Closing the dialog does the same: the status bar keeps its button, and
    // the next automatic check tells again.
    auto *later = new QPushButton(tr("Remind Me Later"), this);
    later->setAutoDefault(false);
    connect(later, &QPushButton::clicked, this, &QDialog::close);
    auto *download = new QPushButton(tr("Download Update"), this);
    download->setDefault(true);
    connect(download, &QPushButton::clicked, this, &UpdateDialog::download);

    auto *heading = new QVBoxLayout;
    heading->addWidget(title);
    heading->addWidget(text);
    heading->addStretch(1);
    auto *top = new QHBoxLayout;
    top->setSpacing(16);
    top->addWidget(icon, 0, Qt::AlignTop);
    top->addLayout(heading, 1);
    auto *buttons = new QHBoxLayout;
    buttons->addWidget(skip);
    buttons->addStretch(1);
    buttons->addWidget(later);
    buttons->addWidget(download);
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(top);
    layout->addWidget(notes, 1);
    layout->addWidget(automatic);
    layout->addLayout(buttons);
    download->setFocus();
    resize(600, 460);
}

void UpdateDialog::download()
{
    if (!QDesktopServices::openUrl(QUrl(m_update.url))) {
        auto *box = new QMessageBox(QMessageBox::Warning, windowTitle(),
                                    tr("Could not open the browser."), QMessageBox::Ok, this);
        box->setInformativeText(tr("Download the new version from %1").arg(m_update.url));
        box->setTextFormat(Qt::PlainText);
        box->setTextInteractionFlags(Qt::TextSelectableByMouse);
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
        return;
    }
    close();
}

} // namespace dirhatch
