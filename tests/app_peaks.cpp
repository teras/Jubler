/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

// The waveform analysis runs only when asked: a start without the request
// reads the cache and nothing more, whatever is (or is not) in it.
#include "TestSupport.h"

#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QThread>
#include <atomic>

#include "app/media/AudioPeaks.h"

static QString g_media, g_noAudio, g_long;

// Until the worker is done (the queued notifications delivered too).
static bool settle(const std::shared_ptr<AudioPeaks> &p) {
    QElapsedTimer t;
    t.start();
    while (p->isRunning() && t.elapsed() < 20000) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    QCoreApplication::processEvents();
    return !p->isRunning();
}

static QStringList cacheFiles() {
    return QDir(qEnvironmentVariable("XDG_CACHE_HOME") + QStringLiteral("/jubler/peaks")).entryList({QStringLiteral("*.jacache")}, QDir::Files);
}

static void testNoAnalysisUnlessAsked() {
    auto p = AudioPeaks::forFile(g_media, -1);
    CHECK(!p->start(false), "nothing cached: not ready");
    CHECK(settle(p), "the cache check ends");
    CHECK(!p->isReady(), "not analysed without a request");
    CHECK(cacheFiles().isEmpty(), "nothing written without a request");
    CHECK(!p->start(true), "the request starts the analysis");
    CHECK(settle(p), "the analysis ends");
    CHECK(p->isReady(), "analysed on request");
    CHECK(!p->keyframes(0, 10).isEmpty(), "the key frames come with it");
    CHECK_EQ(int(cacheFiles().size()), 1, "the peaks are cached");
}

static void testCacheWithoutRequest() {
    auto p = AudioPeaks::forFile(g_media, -1);   // the first instance is gone: read from the cache
    CHECK(!p->isReady(), "a new instance");
    p->start(false);
    CHECK(settle(p), "the cache check ends");
    CHECK(p->isReady(), "the cache is shown without a request");
    CHECK(!p->keyframes(0, 10).isEmpty(), "with its key frames");
}

static void testBrokenCache() {
    const QString cache = qEnvironmentVariable("XDG_CACHE_HOME") + QStringLiteral("/jubler/peaks/") + cacheFiles().value(0);
    {
        QFile f(cache);
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "the cache can be spoilt");
        f.write("not a cache");
    }
    auto p = AudioPeaks::forFile(g_media, -1);
    p->start(false);
    CHECK(settle(p), "the cache check ends");
    CHECK(!p->isReady(), "a broken cache is not peaks");
    QFile f(cache);
    CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == "not a cache", "a broken cache starts no analysis by itself");
    // Asked for while the cache is still being read: not lost.
    p.reset();
    auto q = AudioPeaks::forFile(g_media, -1);
    q->start(false);
    q->start(true);
    CHECK(settle(q), "the analysis ends");
    CHECK(q->isReady(), "the request during the cache check is carried out");
}

static void testNoAudio() {
    auto p = AudioPeaks::forFile(g_noAudio, -1);
    p->start(true);
    CHECK(settle(p), "ends");
    CHECK(!p->isReady(), "a video without audio has no peaks");
}

// Cancelled half way: what was decoded so far does not stay behind.
static void testCancelDropsPartialPeaks() {
    auto p = AudioPeaks::forFile(g_long, -1);
    std::atomic<bool> hadPeaks{false};
    QObject::connect(p.get(), &AudioPeaks::progress, p.get(), [&hadPeaks, raw = p.get()](float) {
        if (!raw->getAudioPreview(0, 1)) return;
        hadPeaks = true;
        raw->cancel();
    }, Qt::DirectConnection);
    p->start(true);
    CHECK(settle(p), "a cancelled analysis ends");
    CHECK(hadPeaks, "peaks were there when it was cancelled");
    CHECK(!p->isReady(), "cancelled: not ready");
    CHECK(!p->getAudioPreview(0, 1), "no half waveform is left");
    CHECK(p->keyframes(0, 1e9).isEmpty(), "no half key frames are left");
}

// Ten minutes of 8 kHz mono PCM: long enough to be cancelled half way.
static void writeLongWav(const QString &path) {
    const quint32 bytes = 8000 * 2 * 600;
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly), "the long file can be written");
    QDataStream out(&f);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(36 + bytes);
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(8000) << quint32(16000) << quint16(2) << quint16(16);
    out.writeRawData("data", 4);
    out << bytes;
    f.write(QByteArray(int(bytes), 0x11));
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    testInitPrefs();
    QTemporaryDir tmp;
    // The cache and the media copied into a throw-away folder.
    qputenv("XDG_CACHE_HOME", (tmp.path() + QStringLiteral("/cache")).toUtf8());
    qputenv("LOCALAPPDATA", (tmp.path() + QStringLiteral("/cache")).toUtf8());
    qputenv("HOME", tmp.path().toUtf8());
    const QString fixtures = argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral("tests/fixtures");
    g_media = tmp.path() + QStringLiteral("/peaks.mkv");
    g_noAudio = tmp.path() + QStringLiteral("/noaudio.mkv");
    QFile::copy(fixtures + QStringLiteral("/media/peaks.mkv"), g_media);
    QFile::copy(fixtures + QStringLiteral("/media/noaudio.mkv"), g_noAudio);
    testNoAnalysisUnlessAsked();
    testCacheWithoutRequest();
    testBrokenCache();
    testNoAudio();
    g_long = tmp.path() + QStringLiteral("/long.wav");
    writeLongWav(g_long);
    testCancelDropsPartialPeaks();
    return testFinish("test_peaks");
}
