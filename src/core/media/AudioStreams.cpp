/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "core/media/AudioStreams.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>

#include "core/media/MediaCache.h"
#include "core/os/SystemDependent.h"

QString AudioStreamInfo::label() const {
    QString s = QStringLiteral("#%1").arg(index + 1);
    if (!language.isEmpty()) s += QStringLiteral(" — ") + language;
    if (!title.isEmpty()) s += QStringLiteral(" — ") + title;
    QStringList details;
    if (!codecDescription.isEmpty()) details.append(codecDescription);
    if (!channels.isEmpty()) details.append(channels);
    if (!details.isEmpty()) s += QStringLiteral(" (") + details.join(QStringLiteral(", ")) + QLatin1Char(')');
    return s;
}

namespace AudioStreamChoice {

namespace {

constexpr int MAX_FILES = 500;   // the oldest-used choices go beyond this

QString g_storeFile;

QString storeFile() {
    return g_storeFile.isEmpty() ? SystemDependent::getAppSupportDirPath() + QStringLiteral("/audiostreams.json") : g_storeFile;
}

QJsonObject load() {
    QFile f(storeFile());
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(f.readAll()).object();
}

void store(const QJsonObject &root) {
    QDir().mkpath(QFileInfo(storeFile()).path());
    QSaveFile f(storeFile());
    if (!f.open(QIODevice::WriteOnly)) return;
    f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
    f.commit();
}

}  // namespace

int preselect(const QList<AudioStreamInfo> &streams, const QString &lastLanguage, const QString &lastTitle) {
    if (streams.isEmpty()) return -1;
    if (!lastLanguage.isEmpty()) {
        int first = -1;
        for (const AudioStreamInfo &s : streams) {
            if (s.language.compare(lastLanguage, Qt::CaseInsensitive) != 0) continue;
            if (!lastTitle.isEmpty() && s.title == lastTitle) return s.id;
            if (first < 0) first = s.id;
        }
        if (first >= 0) return first;
    }
    for (const AudioStreamInfo &s : streams)
        if (s.isDefault) return s.id;
    return streams.first().id;
}

int preselect(const QList<AudioStreamInfo> &streams) {
    const QJsonObject root = load();
    return preselect(streams, root.value(QStringLiteral("language")).toString(), root.value(QStringLiteral("title")).toString());
}

std::optional<int> recall(const QString &path, const QList<AudioStreamInfo> &streams) {
    const QJsonObject entry = load().value(QStringLiteral("files")).toObject().value(QFileInfo(path).absoluteFilePath()).toObject();
    if (entry.isEmpty() || entry.value(QStringLiteral("identity")).toString() != MediaCache::identity(path)) return std::nullopt;
    const int stream = entry.value(QStringLiteral("stream")).toInt(-1);
    for (const AudioStreamInfo &s : streams)
        if (s.id == stream) return stream;
    return std::nullopt;
}

void remember(const QString &path, const AudioStreamInfo &stream) {
    QJsonObject root = load();
    QJsonObject files = root.value(QStringLiteral("files")).toObject();
    QJsonObject entry;
    entry.insert(QStringLiteral("identity"), MediaCache::identity(path));
    entry.insert(QStringLiteral("stream"), stream.id);
    entry.insert(QStringLiteral("language"), stream.language);
    entry.insert(QStringLiteral("title"), stream.title);
    entry.insert(QStringLiteral("used"), QDateTime::currentMSecsSinceEpoch());
    files.insert(QFileInfo(path).absoluteFilePath(), entry);
    while (files.size() > MAX_FILES) {
        auto oldest = files.begin();
        for (auto it = files.begin(); it != files.end(); ++it)
            if (it.value().toObject().value(QStringLiteral("used")).toDouble() < oldest.value().toObject().value(QStringLiteral("used")).toDouble()) oldest = it;
        files.erase(oldest);
    }
    root.insert(QStringLiteral("files"), files);
    root.insert(QStringLiteral("language"), stream.language);
    root.insert(QStringLiteral("title"), stream.title);
    store(root);
}

void setStoreFile(const QString &file) { g_storeFile = file; }

}  // namespace AudioStreamChoice
