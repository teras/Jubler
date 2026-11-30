/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

// The recent-file records of media (packed SubFile) and the cache of data
// derived from a media file (waveform peaks, embedded subtitles).
#include "core/media/AudioStreams.h"
#include "core/media/SubtitleStreams.h"
#include "TestSupport.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QCryptographicHash>
#include <QTemporaryDir>

#include "core/media/MediaCache.h"
#include "core/subs/SubFile.h"

static void testPackPlainFile() {
    SubFile sf(QStringLiteral("/tmp/a b.srt"), SubFile::EXTENSION_GIVEN);
    sf.setEncoding(QStringLiteral("UTF-8"));
    sf.setFPS(25);
    CHECK_EQ(sf.getPacked(), QStringLiteral(";UTF-8;25.0;/tmp/a b.srt"), "the Java's packed form is unchanged");
    SubFile back;
    CHECK(SubFile::unpack(sf.getPacked(), back), "a packed file parses");
    CHECK_EQ(back.getSaveFile(), sf.getSaveFile(), "same path");
    CHECK_EQ(back.getEncoding(), QStringLiteral("UTF-8"), "same encoding");
    CHECK_EQ(back.getEmbeddedStream(), -1, "an ordinary file has no stream");
}

static void testPackJavaAndBareForms() {
    SubFile sf;
    CHECK(SubFile::unpack(QStringLiteral(";UTF-8;25.0;/home/a/film.srt"), sf), "a Java entry parses");
    CHECK_EQ(sf.getSaveFile(), QStringLiteral("/home/a/film.srt"), "Java entry: path");
    CHECK_EQ(sf.getEmbeddedStream(), -1, "Java entry: no stream");
    CHECK(SubFile::unpack(QStringLiteral("/home/a/film.srt"), sf), "a bare path parses");
    CHECK_EQ(sf.getSaveFile(), QStringLiteral("/home/a/film.srt"), "bare path");
    CHECK(!SubFile::unpack(QString(), sf), "empty: no entry");
    CHECK(!SubFile::unpack(QStringLiteral(";UTF-8;/home/a/film.srt"), sf), "a missing field: no entry");
    CHECK(!SubFile::unpack(QStringLiteral("E;UTF-8;25;ell;/film.mkv"), sf), "an embedded entry without a stream: no entry");
    CHECK(!SubFile::unpack(QStringLiteral("E;UTF-8;25;x;ell;/film.mkv"), sf), "a stream that is not a number: no entry");
}

static void testPackEmbedded() {
    SubFile sf(QStringLiteral("/home/a/film;2.mkv"), SubFile::EXTENSION_GIVEN);   // a path may hold semicolons
    sf.setEncoding(QStringLiteral("UTF-8"));
    sf.setFPS(25);
    sf.setEmbedded(3, QStringLiteral("ell"));
    CHECK_EQ(sf.getPacked(), QStringLiteral("E;UTF-8;25.0;3;ell;/home/a/film;2.mkv"), "the embedded form is marked");
    SubFile back;
    CHECK(SubFile::unpack(sf.getPacked(), back), "an embedded entry parses");
    CHECK_EQ(back.getSaveFile(), sf.getSaveFile(), "the path is the rest of the line");
    CHECK_EQ(back.getEmbeddedStream(), 3, "same stream");
    CHECK_EQ(back.getEmbeddedLanguage(), QStringLiteral("ell"), "same language");
    CHECK(sf == back, "an entry equals its own round trip");

    SubFile other = sf;
    other.setEmbedded(4, QStringLiteral("eng"));
    CHECK(!(sf == other), "two streams of one file are two entries");

    SubFile noLanguage(QStringLiteral("/film.mkv"), SubFile::EXTENSION_GIVEN);
    noLanguage.setEmbedded(0, QString());
    CHECK(SubFile::unpack(noLanguage.getPacked(), back), "a stream without a language parses");
    CHECK_EQ(back.getEmbeddedStream(), 0, "stream 0 is a stream");
    CHECK(back.getEmbeddedLanguage().isEmpty(), "no language");

    SubFile odd(QStringLiteral("/film.mkv"), SubFile::EXTENSION_GIVEN);
    odd.setEmbedded(1, QStringLiteral("gr;ec"));   // a container writes what it likes
    CHECK(SubFile::unpack(odd.getPacked(), back), "a language with a semicolon parses");
    CHECK_EQ(back.getSaveFile(), QStringLiteral("/film.mkv"), "the path survives it");
}

static void testMediaCache() {
    QTemporaryDir tmp;
    CHECK(tmp.isValid(), "temporary directory");
    const QString media = tmp.path() + QStringLiteral("/film.mkv");
    QFile f(media);
    CHECK(f.open(QIODevice::WriteOnly), "media file");
    f.write(QByteArray(1000, 'x'));
    f.close();

    const QString id = MediaCache::identity(media);
    CHECK_EQ(id, MediaCache::identity(media), "the same media: the same identity");
    const QString a = MediaCache::file(QStringLiteral("subs"), media, QStringLiteral("3"), 1, QStringLiteral(".jsub"));
    // The entries written before the identity was factored out keep their names.
    CHECK_EQ(a, MediaCache::dir(QStringLiteral("subs")) + QLatin1Char('/')
                    + QString::fromLatin1(QCryptographicHash::hash((id + QStringLiteral("|3|1")).toUtf8(), QCryptographicHash::Sha1).toHex())
                    + QStringLiteral(".jsub"),
             "the entry name is the hash of identity|extra|version");
    CHECK_EQ(a, MediaCache::file(QStringLiteral("subs"), media, QStringLiteral("3"), 1, QStringLiteral(".jsub")), "the same media: the same entry");
    CHECK(a.startsWith(MediaCache::dir(QStringLiteral("subs"))), "inside the folder of its kind");
    CHECK(a.endsWith(QStringLiteral(".jsub")), "keeps the suffix");
    CHECK(a != MediaCache::file(QStringLiteral("subs"), media, QStringLiteral("4"), 1, QStringLiteral(".jsub")), "another stream: another entry");
    CHECK(a != MediaCache::file(QStringLiteral("subs"), media, QStringLiteral("3"), 2, QStringLiteral(".jsub")), "another version: another entry");
    CHECK(a != MediaCache::file(QStringLiteral("peaks"), media, QStringLiteral("3"), 1, QStringLiteral(".jsub")), "another kind: another entry");

    CHECK(f.open(QIODevice::WriteOnly | QIODevice::Append), "media file grows");
    f.write(QByteArray(10, 'x'));
    f.close();
    CHECK(a != MediaCache::file(QStringLiteral("subs"), media, QStringLiteral("3"), 1, QStringLiteral(".jsub")), "a changed media: another entry");
    CHECK(id != MediaCache::identity(media), "a changed media: another identity");

    // Rewritten with the same size: only the modification time tells.
    const QString grown = MediaCache::identity(media);
    CHECK(f.open(QIODevice::ReadWrite), "media file rewritten");
    f.write(QByteArray(10, 'y'));
    f.flush();   // the write would stamp the time again on close
    f.setFileTime(f.fileTime(QFileDevice::FileModificationTime).addSecs(60), QFileDevice::FileModificationTime);
    f.close();
    CHECK(grown != MediaCache::identity(media), "same size, another time: another identity");
}

static void testMediaCachePrune() {
    // The cache folder of this test run (the prefs store is a throw-away one,
    // but the cache directory is the user's: an own kind, removed afterwards).
    const QString kind = QStringLiteral("test-prune-%1").arg(QCoreApplication::applicationPid());
    const QString dir = MediaCache::dir(kind);
    CHECK(QDir().mkpath(dir), "cache folder");
    const QString suffix = QStringLiteral(".bin");
    QStringList names;
    for (int i = 0; i < 4; ++i) {
        const QString name = dir + QStringLiteral("/entry%1").arg(i) + suffix;
        QFile e(name);
        CHECK(e.open(QIODevice::WriteOnly), "cache entry");
        e.write(QByteArray(1000, 'x'));
        e.close();
        // The time is set on a second, empty open: writing sets it again when
        // the file is closed. entry0 is then the least recently used.
        QFile t(name);
        CHECK(t.open(QIODevice::ReadWrite), "cache entry again");
        CHECK(t.setFileTime(QDateTime::currentDateTime().addSecs(i - 10), QFileDevice::FileModificationTime), "entry time");
        t.close();
        names.append(name);
    }
    MediaCache::touch(names.first());   // reading it makes it the newest
    MediaCache::prune(kind, suffix, 2500);
    CHECK(QFile::exists(names.at(0)), "the touched entry stays");
    CHECK(!QFile::exists(names.at(1)), "the oldest used entry goes");
    CHECK(QFile::exists(names.at(3)), "the newest entry stays");
    MediaCache::prune(kind, suffix, 0);
    CHECK(!QFile::exists(names.at(3)), "nothing survives a zero limit");

    // What a killed QSaveFile leaves behind: the abandoned one goes, a recent
    // one may be the temporary of a write going on right now.
    const QString abandoned = dir + QStringLiteral("/entry8") + suffix + QStringLiteral(".AbCdEf");
    const QString writing = dir + QStringLiteral("/entry9") + suffix + QStringLiteral(".GhIjKl");
    for (const QString &name : {abandoned, writing}) {
        QFile e(name);
        CHECK(e.open(QIODevice::WriteOnly), "leftover temporary");
        e.write(QByteArray(1000, 'x'));
        e.close();
    }
    QFile old(abandoned);
    CHECK(old.open(QIODevice::ReadWrite), "leftover temporary again");
    CHECK(old.setFileTime(QDateTime::currentDateTime().addSecs(-7200), QFileDevice::FileModificationTime), "leftover time");
    old.close();
    MediaCache::prune(kind, suffix, 0);
    CHECK(!QFile::exists(abandoned), "an abandoned temporary goes");
    CHECK(QFile::exists(writing), "a temporary being written stays");
    QDir(dir).removeRecursively();
}

static AudioStreamInfo stream(int index, int id, const QString &lang, const QString &title = QString(), bool def = false) {
    AudioStreamInfo s;
    s.index = index;
    s.id = id;
    s.language = lang;
    s.title = title;
    s.isDefault = def;
    return s;
}

static void testAudioStreamPreselect() {
    const QList<AudioStreamInfo> streams{stream(0, 1, QStringLiteral("eng"), QStringLiteral("Atmos"), true),
                                         stream(1, 2, QStringLiteral("gre")),
                                         stream(2, 3, QStringLiteral("eng"), QStringLiteral("Commentary"))};
    CHECK_EQ(AudioStreamChoice::preselect(streams, QStringLiteral("gre"), QString()), 2, "the last language");
    CHECK_EQ(AudioStreamChoice::preselect(streams, QStringLiteral("GRE"), QString()), 2, "language case does not matter");
    CHECK_EQ(AudioStreamChoice::preselect(streams, QStringLiteral("eng"), QStringLiteral("Commentary")), 3, "the last title among the language");
    CHECK_EQ(AudioStreamChoice::preselect(streams, QStringLiteral("eng"), QStringLiteral("Stereo")), 1, "the first of the language without the title");
    CHECK_EQ(AudioStreamChoice::preselect(streams, QStringLiteral("fre"), QString()), 1, "the default without the language");
    const QList<AudioStreamInfo> noDefault{stream(0, 4, QStringLiteral("ita")), stream(1, 5, QStringLiteral("spa"))};
    CHECK_EQ(AudioStreamChoice::preselect(noDefault, QString(), QString()), 4, "the first without language or default");
    CHECK_EQ(AudioStreamChoice::preselect(QList<AudioStreamInfo>(), QStringLiteral("eng"), QString()), -1, "no streams");
    CHECK_EQ(stream(1, 2, QStringLiteral("gre"), QStringLiteral("Dub")).label(), QStringLiteral("#2 — gre — Dub"), "label");
}

static void testAudioStreamMemory() {
    QTemporaryDir tmp;
    AudioStreamChoice::setStoreFile(tmp.filePath(QStringLiteral("audiostreams.json")));
    const QString media = tmp.filePath(QStringLiteral("movie.mkv"));
    QFile f(media);
    CHECK(f.open(QIODevice::WriteOnly), "media file");
    f.write(QByteArray(100, 'x'));
    f.close();
    const QList<AudioStreamInfo> streams{stream(0, 1, QStringLiteral("eng"), QString(), true), stream(1, 2, QStringLiteral("gre"))};
    CHECK(!AudioStreamChoice::recall(media, streams).has_value(), "nothing chosen yet");
    AudioStreamChoice::remember(media, streams.at(1));
    CHECK_EQ(AudioStreamChoice::recall(media, streams).value_or(-1), 2, "the same file: its choice");
    CHECK_EQ(AudioStreamChoice::preselect(streams), 2, "the language of the last choice");
    const QList<AudioStreamInfo> other{stream(0, 1, QStringLiteral("eng"))};
    CHECK(!AudioStreamChoice::recall(media, other).has_value(), "a choice that is no longer in the file");
    // The same name, another file: asked again.
    CHECK(f.open(QIODevice::WriteOnly), "media file rewritten");
    f.write(QByteArray(200, 'y'));
    f.close();
    CHECK(!AudioStreamChoice::recall(media, streams).has_value(), "a changed file is a new one");
    CHECK_EQ(AudioStreamChoice::preselect(streams), 2, "but the language is still preselected");
    AudioStreamChoice::setStoreFile(QString());
}

static SubtitleStreamInfo subStream(int index, int id, const QString &lang, const QString &title = QString(), bool def = false) {
    SubtitleStreamInfo s;
    s.index = index;
    s.id = id;
    s.language = lang;
    s.title = title;
    s.isDefault = def;
    s.extractable = true;
    s.codecDescription = QStringLiteral("SubRip subtitle");
    return s;
}

// The subtitle stream offered first on the bar: its own memory, apart from the audio's.
static void testSubtitleStreamPreselect() {
    const QList<SubtitleStreamInfo> streams{subStream(0, 2, QStringLiteral("eng"), QString(), true), subStream(1, 3, QStringLiteral("gre")),
                                            subStream(2, 4, QStringLiteral("gre"), QStringLiteral("Forced"))};
    CHECK_EQ(SubtitleStreamChoice::preselect(streams, QStringLiteral("gre"), QString()), 3, "the last language");
    CHECK_EQ(SubtitleStreamChoice::preselect(streams, QStringLiteral("gre"), QStringLiteral("Forced")), 4, "the last title among the language");
    CHECK_EQ(SubtitleStreamChoice::preselect(streams, QStringLiteral("fre"), QString()), 2, "the default without the language");
    const QList<SubtitleStreamInfo> noDefault{subStream(0, 5, QStringLiteral("ita")), subStream(1, 6, QStringLiteral("spa"))};
    CHECK_EQ(SubtitleStreamChoice::preselect(noDefault, QString(), QString()), 5, "the first without language or default");
    CHECK_EQ(SubtitleStreamChoice::preselect(QList<SubtitleStreamInfo>(), QStringLiteral("eng"), QString()), -1, "no streams");
    SubtitleStreamChoice::remember(streams.at(2));
    CHECK_EQ(SubtitleStreamChoice::preselect(streams), 4, "the remembered language and title");
    QTemporaryDir tmp;
    AudioStreamChoice::setStoreFile(tmp.filePath(QStringLiteral("audiostreams.json")));
    const QString media = tmp.filePath(QStringLiteral("movie.mkv"));
    QFile f(media);
    CHECK(f.open(QIODevice::WriteOnly), "media file");
    f.write("x");
    f.close();
    AudioStreamChoice::remember(media, stream(0, 1, QStringLiteral("eng")));
    CHECK_EQ(SubtitleStreamChoice::preselect(streams), 4, "the audio's language is another memory");
    AudioStreamChoice::setStoreFile(QString());
    CHECK_EQ(subStream(1, 3, QStringLiteral("gre"), QStringLiteral("Forced")).label(), QStringLiteral("#2 — gre — Forced (SubRip subtitle)"), "label");
}

// One recent entry per video: the bare video until a stream is imported,
// then the video with the stream in its place.
static void testRecentVideoEntries() {
    QList<SubFile> recents;
    const SubFile bare(QStringLiteral("/m/film.mkv"), SubFile::EXTENSION_GIVEN);
    recents.append(bare);
    SubFile imported(QStringLiteral("/m/film.mkv"), SubFile::EXTENSION_GIVEN);
    imported.setEmbedded(3, QStringLiteral("gre"));
    CHECK(!(bare == imported), "the bare video and its stream are different entries");
    recents.removeAll(SubFile(QStringLiteral("/m/film.mkv"), SubFile::EXTENSION_GIVEN));
    recents.removeAll(imported);
    recents.append(imported);
    CHECK_EQ(int(recents.size()), 1, "one entry after the import");
    CHECK(recents.first().getPacked().startsWith(QLatin1String("E;")), "the entry names the stream");
    SubFile back;
    CHECK(SubFile::unpack(recents.first().getPacked(), back) && back == imported, "read back as the same entry");
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    testInitPrefs();
    testPackPlainFile();
    testPackJavaAndBareForms();
    testPackEmbedded();
    testMediaCache();
    testMediaCachePrune();
    testAudioStreamPreselect();
    testAudioStreamMemory();
    testSubtitleStreamPreselect();
    testRecentVideoEntries();
    return testFinish("test_media");
}
