/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QObject>
#include <QString>
#include <QVector>
#include <atomic>
#include <mutex>
#include <memory>
#include <thread>
#include <vector>

// The columns of the waveform, one per device pixel, on a grid fixed in the
// media's time: column k is always [k·step, (k+1)·step) seconds, so scrolling
// moves the columns and changes none of them (a grid starting at the edge of
// the window regroups the samples on every move, and the picture flickers).
struct WaveGrid {
    double step = 0;     // seconds per column
    qint64 first = 0;    // the column at the left edge, the nearest one
    int count = 0;
    // For the window [start, end] drawn in `columns` pixels. The step changes
    // with the zoom and the width only: a window merely moved has the same
    // duration but for the rounding of its edges. True when it changed.
    bool update(double start, double end, int columns);
};

// The waveform window data: per channel `length` columns, each with the
// maximum and minimum sample mapped to 0..1 (0.5 = silence). Port of
// `AudioPreviewData`.
struct AudioPreviewData {
    int channels = 0, length = 0;
    // bucket-major: data[(bucket * channels + channel) * 2 + {0: max, 1: min}]
    QVector<float> data;

    static AudioPreviewData demo();   // one silent channel
    float maxOf(int channel, int bucket) const { return data[(bucket * channels + channel) * 2]; }
    float minOf(int channel, int bucket) const { return data[(bucket * channels + channel) * 2 + 1]; }
    // "Maximize waveform": the scale around 0.5 with which the loudest peak of
    // the channel touches 0 or 1; 0 for a flat window, which stays flat.
    float maximizeFactor(int channel) const;
};

// Progress callbacks of the waveform analysis (the waveform panel), port of
// `AudioPreview.AudioStateCallback`.
class AudioPeaksListener {
public:
    virtual ~AudioPeaksListener() = default;
    virtual void startPeaks() = 0;
    virtual void stopPeaks() = 0;
    virtual void updatePeaks(float position) = 0;   // 0..1, or -1 when unknown
    // The object whose destruction drops pending notifications.
    virtual QObject *peaksContext() = 0;
};

// The waveform of one audio source: its audio stream decoded (in the
// background, libav) to 16-bit min/max peaks per 2 ms held in memory, shared
// by every window showing the same file, together with the video key frames
// met on the way. The peaks decoded so far can be drawn while the analysis
// runs. Complete peaks are kept in the user cache folder (about 12 MB per hour
// of stereo, 512 MB in total, least recently used dropped first). Decoding
// costs minutes of CPU on a long film, so it happens only when the user asks
// for it; the cache of an earlier analysis is read without asking.
class AudioPeaks : public QObject {
    Q_OBJECT
public:
    // The instance of audio stream `stream` (container index, -1: the file's
    // only one) of `path` as it is now on disk, shared while anyone holds it: a
    // file changed under the same name, or another stream, is another
    // instance, analysed again.
    static std::shared_ptr<AudioPeaks> forFile(const QString &path, int stream);
    // The identity forFile gives these peaks: the file's version and the stream.
    static QString identityOf(const QString &path, int stream);
    ~AudioPeaks() override;

    QString path() const { return path_; }
    // The version of the file, and the stream, these peaks are of.
    QString identity() const { return identity_; }
    // Reads the cached peaks in the background and, with `analyse`, decodes
    // the audio when there are none (also when asked while the cache is still
    // being read). Nothing is started when ready or running; true when ready.
    // `finished` tells the outcome: false without a cache and without an
    // analysis, or when the analysis failed or was cancelled.
    bool start(bool analyse);
    bool isReady() const { return ready_; }
    bool isRunning() const { return running_; }
    // Decoding the audio (not only reading the cache).
    bool isAnalysing() const { return analysing_; }
    void cancel() { cancel_ = true; }
    // Peaks of the grid's columns (the part decoded so far while running), or
    // null before the first samples.
    std::unique_ptr<AudioPreviewData> getAudioPreview(const WaveGrid &grid) const;
    // The video key frames (seconds) within [from,to], sorted.
    QVector<double> keyframes(double from, double to) const;

signals:
    void started();
    void progress(float position);   // 0..1, or -1 when unknown; new peaks are available
    void finished(bool success);

private:
    AudioPeaks(const QString &path, int stream, const QString &identity);
    // The deleter of the shared instances: never waits for a worker stuck in
    // I/O (a stale network mount) on the GUI thread — a running worker is
    // cancelled and deletes the object itself when it ends.
    static void release(AudioPeaks *p);
    void run();
    bool analyse();
    bool loadCache();
    void saveCache() const;
    void rebuildCoarse();

    static constexpr int COARSE = 64;   // fine bins per coarse bin
    QString path_, identity_;
    int stream_ = -1;
    QString cacheFile_;   // named after the version analysed, not the one on disk later
    std::atomic<bool> running_{false}, ready_{false}, cancel_{false}, analysing_{false};
    std::mutex lifeMutex_;   // running_ ↔ orphaned_ hand-over, analyse_
    bool orphaned_ = false;
    bool analyse_ = false;   // decoding was asked for: done if the cache misses
    std::thread worker_;
    mutable std::mutex mutex_;   // guards the fields below while the worker writes them
    int rate_ = 0, channels_ = 0;
    qint64 binFrames_ = 1, bins_ = 0;
    std::vector<qint16> fine_, coarse_;   // [bin][channel][max, min]
    QVector<double> keyframes_;           // sorted once the analysis is complete
};
