/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QStringList>

class QMimeData;

// The local files of a drop. Under Flatpak a file from outside the sandbox is
// not visible at the path the file manager sends: it comes through the
// FileTransfer portal, whose key is in the drag data, and the portal hands
// over paths the sandbox can read.
namespace DroppedFiles {
QStringList paths(const QMimeData *data);
}
