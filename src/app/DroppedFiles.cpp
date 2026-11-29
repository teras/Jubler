/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/DroppedFiles.h"

#include <QMimeData>
#include <QUrl>

#include "core/os/Debug.h"
#include "core/os/SystemDependent.h"

#ifdef JUBLER_HAS_DBUS
#include <QDBusInterface>
#include <QDBusReply>
#include <QVariantMap>
#endif

namespace DroppedFiles {

namespace {

#ifdef JUBLER_HAS_DBUS
// org.freedesktop.portal.FileTransfer, served by the document portal. The
// key is the drag data of the format (GTK 3 named it vnd.portal.files).
QStringList fromPortal(const QMimeData *data) {
    for (const QString &format : {QStringLiteral("application/vnd.portal.filetransfer"), QStringLiteral("application/vnd.portal.files")}) {
        QByteArray key = data->data(format);
        while (key.endsWith('\0')) key.chop(1);
        if (key.isEmpty()) continue;
        QDBusInterface transfer(QStringLiteral("org.freedesktop.portal.Documents"), QStringLiteral("/org/freedesktop/portal/documents"),
                                QStringLiteral("org.freedesktop.portal.FileTransfer"));
        const QDBusReply<QStringList> files = transfer.call(QStringLiteral("RetrieveFiles"), QString::fromUtf8(key), QVariantMap());
        if (files.isValid()) {
            Debug::debug(QStringLiteral("Drop: from the file transfer portal: ") + files.value().join(QStringLiteral(", ")));
            return files.value();
        }
        Debug::debug(QStringLiteral("Drop: the file transfer portal failed: ") + files.error().message());
    }
    return {};
}
#endif

}  // namespace

QStringList paths(const QMimeData *data) {
    if (!data) return {};
#ifdef JUBLER_HAS_DBUS
    if (SystemDependent::isFlatpak()) {
        const QStringList portal = fromPortal(data);
        if (!portal.isEmpty()) return portal;
    }
#endif
    QStringList out;
    for (const QUrl &u : data->urls())
        if (u.isLocalFile()) out.append(u.toLocalFile());
    if (SystemDependent::isFlatpak()) Debug::debug(QStringLiteral("Drop: no file transfer key, paths: ") + out.join(QStringLiteral(", ")));
    return out;
}

}  // namespace DroppedFiles
