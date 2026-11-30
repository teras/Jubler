/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "core/media/SubtitleStreams.h"

#include "core/options/Prefs.h"

QString SubtitleStreamInfo::getField(const QString &field) const {
    if (field == QLatin1String("id")) return QString::number(id);
    if (field == QLatin1String("language")) return language;
    return QString::number(index);
}

QString SubtitleStreamInfo::label() const {
    QString s = QStringLiteral("#%1").arg(index + 1);
    if (!language.isEmpty()) s += QStringLiteral(" — ") + language;
    if (!title.isEmpty()) s += QStringLiteral(" — ") + title;
    return s + QStringLiteral(" (") + codecDescription + QLatin1Char(')');
}

namespace SubtitleStreamChoice {

namespace {
const QString LANGUAGE_TAG = QStringLiteral("embedded.language");
const QString TITLE_TAG = QStringLiteral("embedded.title");
}  // namespace

int preselect(const QList<SubtitleStreamInfo> &streams, const QString &lastLanguage, const QString &lastTitle) {
    if (streams.isEmpty()) return -1;
    if (!lastLanguage.isEmpty()) {
        int first = -1;
        for (const SubtitleStreamInfo &s : streams) {
            if (s.language.compare(lastLanguage, Qt::CaseInsensitive) != 0) continue;
            if (!lastTitle.isEmpty() && s.title == lastTitle) return s.id;
            if (first < 0) first = s.id;
        }
        if (first >= 0) return first;
    }
    for (const SubtitleStreamInfo &s : streams)
        if (s.isDefault) return s.id;
    return streams.first().id;
}

int preselect(const QList<SubtitleStreamInfo> &streams) {
    return preselect(streams, Prefs::getString(LANGUAGE_TAG, QString()), Prefs::getString(TITLE_TAG, QString()));
}

void remember(const SubtitleStreamInfo &stream) {
    Prefs::set(LANGUAGE_TAG, stream.language);
    Prefs::set(TITLE_TAG, stream.title);
}

}  // namespace SubtitleStreamChoice
