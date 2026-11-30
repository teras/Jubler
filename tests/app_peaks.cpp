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
#include <algorithm>
#include <atomic>
#include <cmath>
#include <vector>

#include "app/media/AudioPeaks.h"
#include "core/media/MediaCache.h"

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
    return QDir(MediaCache::dir(QStringLiteral("peaks"))).entryList({QStringLiteral("*.jacache")}, QDir::Files);
}

static WaveGrid grid(double from, double to, int columns) {
    WaveGrid g;
    g.update(from, to, columns);
    return g;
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
    const QString cache = MediaCache::dir(QStringLiteral("peaks")) + QLatin1Char('/') + cacheFiles().value(0);
    {
        QFile f(cache);
        CHECK(f.open(QIODevice::WriteOnly | QIODevice::Truncate), "the cache can be spoilt");
        f.write("not a cache");
    }
    auto p = AudioPeaks::forFile(g_media, -1);
    p->start(false);
    CHECK(settle(p), "the cache check ends");
    CHECK(!p->isReady(), "a broken cache is not peaks");
    {   // closed again: Windows replaces no open file
        QFile f(cache);
        CHECK(f.open(QIODevice::ReadOnly) && f.readAll() == "not a cache", "a broken cache starts no analysis by itself");
    }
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
        if (!raw->getAudioPreview(grid(0, 1, 100))) return;
        hadPeaks = true;
        raw->cancel();
    }, Qt::DirectConnection);
    p->start(true);
    CHECK(settle(p), "a cancelled analysis ends");
    CHECK(hadPeaks, "peaks were there when it was cancelled");
    CHECK(!p->isReady(), "cancelled: not ready");
    CHECK(!p->getAudioPreview(grid(0, 1, 100)), "no half waveform is left");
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

// Ten minutes of 8 kHz mono PCM noise.
static std::vector<qint16> g_noise;
static void writeNoiseWav(const QString &path) {
    const quint32 samples = 8000 * 600;
    QByteArray pcm(int(samples * 2), 0);
    quint32 seed = 1;
    for (quint32 i = 0; i < samples; ++i) {
        seed = seed * 1664525u + 1013904223u;
        // Quiet, with rare peaks of every height: wide columns differ too.
        const bool peak = (seed >> 8) % 1500 == 0;
        const qint16 v = qint16((int(seed >> 16) - 32768) / (peak ? 1 : 100));
        g_noise.push_back(v);
        pcm[int(i * 2)] = char(v & 0xff);
        pcm[int(i * 2 + 1)] = char((v >> 8) & 0xff);
    }
    QFile f(path);
    CHECK(f.open(QIODevice::WriteOnly), "the noise file can be written");
    QDataStream out(&f);
    out.setByteOrder(QDataStream::LittleEndian);
    out.writeRawData("RIFF", 4);
    out << quint32(36 + pcm.size());
    out.writeRawData("WAVEfmt ", 8);
    out << quint32(16) << quint16(1) << quint16(1) << quint32(8000) << quint32(16000) << quint16(2) << quint16(16);
    out.writeRawData("data", 4);
    out << quint32(pcm.size());
    f.write(pcm);
}

static const int WIDTHS[] = {600, 1000, 2000};
// From a pixel finer than a peak to columns well above the coarse bins.
static const double SPANS[] = {2, 5, 10.7, 60, 300, 480};

// Scrolled, every column stays what it was: the waveform moves, it does not flicker.
static void testScrollKeepsColumns(const AudioPeaks &p) {
    for (int width : WIDTHS)
        for (double span : SPANS) {
            WaveGrid g = grid(20, 20 + span, width);
            auto before = p.getAudioPreview(g);
            qint64 first = g.first;
            int changed = 0, regridded = 0, compared = 0;
            double start = 20, end = 20 + span;
            for (int frame = 0; frame < 200; ++frame) {
                start += 0.0167;   // as the preview does: from the middle, the duration by subtraction
                end = start + span;
                const double half = (end - start) / 2, mid = start + half;
                regridded += g.update(mid - half, mid + half, width);
                auto now = p.getAudioPreview(g);
                const int shift = int(g.first - first);
                for (int i = 0; i + shift < width; ++i, ++compared)
                    changed += now->maxOf(0, i) != before->maxOf(0, i + shift) || now->minOf(0, i) != before->minOf(0, i + shift);
                before = std::move(now);
                first = g.first;
            }
            CHECK_EQ(regridded, 0, "scrolling keeps the grid");
            CHECK_EQ(changed, 0, "scrolling changes no column");
            CHECK(compared > 1000, "columns were compared");
        }
}

// Every column is the peaks of its own time and of nothing around it.
static void testColumnsAreExact(const AudioPeaks &p) {
    // Read from the samples themselves: 16 of them (2 ms) in a peak.
    for (int width : WIDTHS)
        for (double span : SPANS) {
            WaveGrid g = grid(7.3, 7.3 + span, width);
            auto d = p.getAudioPreview(g);
            int wrong = 0;
            for (int i = 0; i < width; ++i) {
                const double per = g.step * 8000 / 16;   // the peaks' own arithmetic
                const qint64 f0 = qint64(std::floor(double(g.first + i) * per));
                const qint64 f1 = std::max(qint64(std::floor(double(g.first + i + 1) * per)), f0 + 1);
                int mx = -32768, mn = 32767;
                for (qint64 k = f0 * 16; k < f1 * 16; ++k) {
                    mx = std::max<int>(mx, g_noise[size_t(k)]);
                    mn = std::min<int>(mn, g_noise[size_t(k)]);
                }
                wrong += float(mx + 32768) / 65535.0f != d->maxOf(0, i) || float(mn + 32768) / 65535.0f != d->minOf(0, i);
            }
            CHECK_EQ(wrong, 0, "a column holds exactly its own peaks");
        }
}

// The zoom and the width do change the columns, and back they are the same.
static void testZoomFollows(const AudioPeaks &p) {
    WaveGrid g = grid(20, 30, 1000);
    const auto before = p.getAudioPreview(g);
    CHECK(g.update(20, 30.04, 1000), "the smallest zoom is followed");
    CHECK(g.update(20, 32, 1000), "a zoom is followed");
    CHECK(std::abs(g.step - 0.012) < 1e-12, "with its step");
    CHECK(g.update(20, 32, 600), "a width is followed");
    CHECK_EQ(g.count, 600, "with its columns");
    CHECK(g.update(20, 30, 1000), "back");
    CHECK(p.getAudioPreview(g)->data == before->data, "zoomed in and out again: the same picture");
    CHECK(g.update(0, 0, 1000), "an empty window");
    CHECK(!p.getAudioPreview(g), "has no columns");
    CHECK(g.update(590, 620, 1000) && p.getAudioPreview(g)->maxOf(0, 999) == 0.5f, "past the end: silence");
}

static void testMaximizeFactor() {
    AudioPreviewData d = AudioPreviewData::demo();
    CHECK_EQ(int(d.maximizeFactor(0)), 0, "silence stays flat");
    d.data = {0.625f, 0.5f};
    CHECK_EQ(int(d.maximizeFactor(0)), 4, "the loudest peak touches the edge");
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
    testMaximizeFactor();
    const QString noise = tmp.path() + QStringLiteral("/noise.wav");
    writeNoiseWav(noise);
    const auto peaks = AudioPeaks::forFile(noise, -1);
    peaks->start(true);
    CHECK(settle(peaks) && peaks->isReady(), "the noise is analysed");
    if (peaks->isReady()) {
        testScrollKeepsColumns(*peaks);
        testColumnsAreExact(*peaks);
        testZoomFollows(*peaks);
    }
    return testFinish("test_peaks");
}
