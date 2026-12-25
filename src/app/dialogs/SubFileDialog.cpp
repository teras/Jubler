/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/dialogs/SubFileDialog.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>

#include "app/media/AppMediaFile.h"
#include "core/formats/SubFormat.h"
#include "core/i18n/I18N.h"
#include "core/os/FileCommunicator.h"
#include "core/options/Prefs.h"
#include "core/os/SystemDependent.h"
#include "core/subs/Subtitles.h"

namespace {

// The folder of a file as the user's system names it. Under Flatpak a file
// the user gave comes through the document portal, as
// /run/user/<uid>/doc/<id>/<name>; the portal records the real path, and a
// document named after such a file (its subtitles, not written yet) lies in
// the same portal folder as the file it came from.
QString hostFolder(const QString &path) {
    if (!SystemDependent::isFlatpak()) {
        const QString dir = QFileInfo(path).path();
        return QFileInfo(dir).isDir() ? dir : QString();
    }
    QString host = SystemDependent::hostPath(path);
    if (host.isNull()) {
        const QDir dir = QFileInfo(path).dir();
        for (const QString &f : dir.entryList(QDir::Files)) {
            host = SystemDependent::hostPath(dir.filePath(f));
            if (!host.isNull()) break;
        }
    }
    return host.isNull() ? QString() : QFileInfo(host).path();
}

QString startDir() {
    const QString d = FileCommunicator::getDefaultDirPath();
    // Under Flatpak the remembered folder is the user's, outside the sandbox:
    // only the portal's dialog sees it.
    if (SystemDependent::isFlatpak()) return d;
    const QFileInfo fi(d);
    return fi.isDir() && fi.isReadable() ? d : QDir::homePath();
}

void rememberDir(const QString &file) {
    const QFileInfo fi(file);
    if (SystemDependent::isFlatpak()) {
        const QString host = hostFolder(file);
        if (!host.isEmpty()) Prefs::set(QStringLiteral("system.lastdirpath"), host + QLatin1Char('/'));
        return;
    }
    FileCommunicator::setDefaultDir(fi.isDir() ? fi.filePath() : fi.path());
}

// The native save panels of macOS and Windows add the extension of the chosen
// filter to a name that ends with another one ("name.vtt" with the SubRip
// filter comes back as "name.vtt.srt") before Jubler sees it: the extension
// the user typed is the one that counts, so the added one goes.
QString withoutAppendedFilterExtension(const QString &file, const SubFormatPtr &selected) {
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    if (!selected || selected->getExtension().isEmpty()) return file;
    const QString added = QLatin1Char('.') + selected->getExtension();
    if (!file.endsWith(added, Qt::CaseInsensitive)) return file;
    const QString typed = file.left(file.size() - added.size());
    const QString typedExt = QFileInfo(typed).suffix();
    if (typedExt.isEmpty() || typedExt.compare(selected->getExtension(), Qt::CaseInsensitive) == 0) return file;
    return Availabilities::formats().findFromExtension(typedExt) ? typed : file;
#else
    Q_UNUSED(selected)
    return file;
#endif
}

}  // namespace

namespace SubFileDialog {

std::optional<SubFile> getLoadFile(QWidget *parent, AppMediaFile *) {
    QStringList filters;
    QStringList all;
    for (const SubFormatPtr &f : Availabilities::formats().getFormats()) {
        filters.append(f->getName() + QStringLiteral(" (*.") + f->getExtension() + QLatin1Char(')'));
        all.append(QStringLiteral("*.") + f->getExtension());
    }
    filters.prepend(__("All subtitle files") + QStringLiteral(" (") + all.join(QLatin1Char(' ')) + QLatin1Char(')'));
    // A video or an audio file opens as its own document (a video's subtitles are offered then).
    for (const QString &e : MediaFilters::videoExtensions() + MediaFilters::audioExtensions()) all.append(QLatin1Char('*') + e);
    filters.prepend(__("All supported files") + QStringLiteral(" (") + all.join(QLatin1Char(' ')) + QLatin1Char(')'));
    filters.append(MediaFilters::videoFilter());
    filters.append(MediaFilters::audioFilter());
    filters.append(__("All files") + QStringLiteral(" (*)"));
    QFileDialog dlg(parent, __("Open"));
    dlg.setDirectory(startDir());   // apart, as in getSaveFile
    dlg.setAcceptMode(QFileDialog::AcceptOpen);
    dlg.setFileMode(QFileDialog::ExistingFile);
    dlg.setNameFilters(filters);
    dlg.setLabelText(QFileDialog::Accept, __("Open"));
    if (dlg.exec() != QDialog::Accepted || dlg.selectedFiles().isEmpty()) return std::nullopt;
    const QString file = dlg.selectedFiles().first();
    rememberDir(file);
    return SubFile(file, SubFile::EXTENSION_GIVEN);
}

std::optional<SubFile> getSaveFile(QWidget *parent, Subtitles *subs, AppMediaFile *media) {
    if (!subs) return std::nullopt;
    const SubFile &current = subs->getSubFile();
    const SubFormatPtr fmt = current.getFormat();
    const QString ext = fmt ? fmt->getExtension() : QStringLiteral("srt");
    // Every format, the document's own first and chosen; the extension typed
    // decides the format, the chosen one only serves a name without a known
    // extension.
    QStringList filters;
    QList<SubFormatPtr> filterFormats;
    const auto addFilter = [&](const SubFormatPtr &f) {
        if (!f || f->getExtension().isEmpty()) return;
        for (const SubFormatPtr &known : std::as_const(filterFormats))
            if (known->getName() == f->getName()) return;
        filters.append(f->getName() + QStringLiteral(" (*.") + f->getExtension() + QLatin1Char(')'));
        filterFormats.append(f);
    };
    addFilter(fmt);
    for (const SubFormatPtr &f : Availabilities::formats().getFormats()) addFilter(f);
    // Where the document belongs: its own folder and name (a file it was read
    // from or saved to, or the video it was made from); a new document takes
    // the folder and name of the video it was given, if any; only with neither
    // the last dialog folder (the Java's choice for every document).
    QString folder;
    QString name = QFileInfo(current.getStrippedFile()).fileName();
    if (current.hasLocation()) folder = hostFolder(current.getSaveFile());
    const VideoFile *video = media ? media->getVideoFile() : nullptr;
    if (folder.isEmpty() && !current.hasLocation() && video && video->exists()) {
        folder = hostFolder(video->getPath());
        if (!folder.isEmpty()) name = QFileInfo(video->getPath()).completeBaseName();
    }
    if (folder.isEmpty()) folder = startDir();
    if (folder.endsWith(QLatin1Char('/'))) folder.chop(1);
    QString suggested = folder + QLatin1Char('/') + name + QLatin1Char('.') + ext;
    QString chosenFilter = filters.value(0);
    while (true) {
        // Folder and name are given apart: from a single path Qt keeps the folder
        // only if this process sees it, and under Flatpak the user's folders are
        // outside the sandbox (only the portal's dialog sees them).
        QFileDialog dlg(parent, __("Save Subtitles"), QString());
        dlg.setNameFilters(filters);
        dlg.selectNameFilter(chosenFilter);
        dlg.setDirectory(QFileInfo(suggested).path());
        dlg.selectFile(QFileInfo(suggested).fileName());
        dlg.setAcceptMode(QFileDialog::AcceptSave);
        dlg.setFileMode(QFileDialog::AnyFile);
        dlg.setLabelText(QFileDialog::Accept, __("Save Subtitles"));
        // The overwrite check is ours (the extension may be added first) except
        // under the portal, which already confirmed it.
        if (!SystemDependent::isFlatpak()) dlg.setOption(QFileDialog::DontConfirmOverwrite);
        if (dlg.exec() != QDialog::Accepted || dlg.selectedFiles().isEmpty()) return std::nullopt;
        chosenFilter = dlg.selectedNameFilter();
        const SubFormatPtr selected = filterFormats.value(std::max(0, int(filters.indexOf(chosenFilter))), fmt);
        const QString file = SystemDependent::isFlatpak() ? dlg.selectedFiles().first() : withoutAppendedFilterExtension(dlg.selectedFiles().first(), selected);
        bool appendExtension = false;
        const SubFormatPtr target = FileCommunicator::formatForSaving(file, selected, appendExtension);
        SubFile out(current);
        if (target && (!fmt || target->getName() != fmt->getName())) out.setFormat(target->newInstance());
        out.setFile(file);
        if (SystemDependent::isFlatpak()) {
            // The portal granted exactly this path: it is never renamed.
            rememberDir(file);
            return out;
        }
        if (appendExtension) out.setFile(file + QLatin1Char('.') + out.getFormat()->getExtension());
        if (QFileInfo::exists(out.getSaveFile())) {
            const auto r = QMessageBox::warning(parent, __("Confirm Overwrite"), __("File already exists. Do you want to overwrite it?"), QMessageBox::Yes | QMessageBox::No);
            if (r != QMessageBox::Yes) {
                suggested = out.getSaveFile();
                continue;
            }
        }
        rememberDir(file);
        return out;
    }
}

}  // namespace SubFileDialog
