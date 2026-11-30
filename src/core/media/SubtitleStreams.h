/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QList>
#include <QString>

// One embedded subtitle stream of a media file, port of `SubtitleStreamInfo`
// (consumed by the external-tool recipes).
struct SubtitleStreamInfo {
    int index = 0;        // position among the subtitle streams (ffmpeg 0:s:N)
    int id = 0;           // container track id (mkvextract)
    QString language, codecName, codecDescription, title;
    bool extractable = false;   // text based, convertible to SRT
    bool isDefault = false;     // the container's default flag
    QString getField(const QString &field) const;
    // "#2 — eng — Forced (SubRip subtitle)"
    QString label() const;
};

// Which embedded subtitle stream is offered first: the language (and title)
// imported last, apart from the language of the audio.
namespace SubtitleStreamChoice {

// The last imported language (with the last title when several streams have
// it), else the container's default, else the first. -1 without streams.
int preselect(const QList<SubtitleStreamInfo> &streams, const QString &lastLanguage, const QString &lastTitle);
int preselect(const QList<SubtitleStreamInfo> &streams);   // with the remembered language and title
// `stream` was imported: its language and title are the last choice.
void remember(const SubtitleStreamInfo &stream);

}  // namespace SubtitleStreamChoice
