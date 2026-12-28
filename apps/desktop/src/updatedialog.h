// SPDX-License-Identifier: MPL-2.0

#pragma once

#include "updatechecker.h"

#include <QDialog>

namespace dirhatch {

// Tells about a newer version, with its release notes. Download Update opens
// the release's page in the browser: DirHatch cannot install updates itself
// while its packages are not signed.
class UpdateDialog : public QDialog
{
    Q_OBJECT

public:
    // Shows the dialog over parent, or the one already open. When the user
    // did not ask for it, it does not take the keyboard: the next keys belong
    // to the panel or the terminal.
    static UpdateDialog *present(const Update &update, QWidget *parent, bool userAsked);

private:
    UpdateDialog(const Update &update, QWidget *parent);
    void download();

    Update m_update;
};

} // namespace dirhatch
