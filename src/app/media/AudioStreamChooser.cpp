/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/media/AudioStreamChooser.h"

#include <QFileInfo>
#include <QInputDialog>
#include <QPointer>

#include "app/media/AppMediaFile.h"
#include "core/i18n/I18N.h"
#include "core/media/AudioStreams.h"

namespace AudioStreamChooser {

void resolve(AppMediaFile *media, QWidget *parent) {
    static bool asking = false;   // the dialog's event loop may bring the window here again
    if (asking || !media) return;
    const AudioFile *audio = media->getAudioFile();
    if (!audio || audio->isStreamResolved()) return;
    const QString path = audio->getPath();
    if (!QFileInfo::exists(path)) return;   // looked at once it is there
    const QPointer<QWidget> guard(parent);
    const QList<AudioStreamInfo> streams = AppMediaFile::audioStreamsOf(path);
    if (parent && !guard) return;
    if (media->getAudioFile() != audio) return;   // replaced while probing: the new one is resolved on its own
    if (streams.size() <= 1) {
        media->setAudioStream(-1);
        return;
    }
    if (const std::optional<int> known = AudioStreamChoice::recall(path, streams)) {
        media->setAudioStream(*known);
        return;
    }
    const int preselected = AudioStreamChoice::preselect(streams);
    QStringList items;
    int current = 0;
    for (int i = 0; i < streams.size(); ++i) {
        items.append(streams.at(i).label());
        if (streams.at(i).id == preselected) current = i;
    }
    asking = true;
    bool ok = false;
    const QString item = QInputDialog::getItem(parent, __("Audio stream"),
                                               __("{0} has several audio streams. Which one is heard and shown as the waveform?", QFileInfo(path).fileName()),
                                               items, current, false, &ok);
    asking = false;
    if (parent && !guard) return;
    if (media->getAudioFile() != audio) return;
    // Cancelled: the preselected one for now, asked again next time.
    const AudioStreamInfo &chosen = streams.at(ok ? std::max(0, int(items.indexOf(item))) : current);
    if (ok) AudioStreamChoice::remember(path, chosen);
    media->setAudioStream(chosen.id);
}

void choose(AppMediaFile *media, const AudioStreamInfo &stream) {
    if (!media || !media->getAudioFile()) return;
    AudioStreamChoice::remember(media->getAudioFile()->getPath(), stream);
    media->setAudioStream(stream.id);
}

}  // namespace AudioStreamChooser
