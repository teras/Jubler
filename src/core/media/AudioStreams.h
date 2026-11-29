/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QList>
#include <QString>
#include <optional>

// One audio stream of a media file, as the container describes it.
struct AudioStreamInfo {
    int index = 0;      // position among the audio streams (ffmpeg 0:a:N)
    int id = 0;         // stream index in the container (ffmpeg 0:N, mpv ff-index)
    QString language, title, codecDescription, channels;
    bool isDefault = false;   // the container's default flag
    // "#2 — Ελληνικά — Commentary (AAC, stereo)"
    QString label() const;
};

// Which audio stream of a file the user chose, remembered per file version
// (path, size, modification time), and the language of the last choice, which
// is preselected when another file asks.
namespace AudioStreamChoice {

// The stream to preselect: the last chosen language (with the last title
// when several streams have it), else the container's default, else the first.
// -1 when there are no streams.
int preselect(const QList<AudioStreamInfo> &streams, const QString &lastLanguage, const QString &lastTitle);
int preselect(const QList<AudioStreamInfo> &streams);   // with the remembered language and title

// The stream (container index) chosen for this very version of `path`, if it
// still exists among `streams`.
std::optional<int> recall(const QString &path, const QList<AudioStreamInfo> &streams);
// Remember `stream` (container index) for this version of `path`, and its
// language and title as the last choice.
void remember(const QString &path, const AudioStreamInfo &stream);

// The store's file (tests point it elsewhere).
void setStoreFile(const QString &file);

}  // namespace AudioStreamChoice
