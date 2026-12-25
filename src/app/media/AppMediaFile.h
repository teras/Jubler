/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QList>
#include <QMetaObject>
#include <QStringList>
#include <QWidget>
#include <functional>
#include <memory>

#include "app/media/AudioPeaks.h"
#include "core/media/AudioStreams.h"
#include "core/media/MediaFile.h"

class Subtitles;
class QLineEdit;
class QCheckBox;
class QPushButton;
class QComboBox;
class QLabel;
class AppMediaFile;

// Media file name filters, port of `VideoFileFilter`/`AudioFileFilter`/
// `AnyMediaFileFilter`.
namespace MediaFilters {
const QStringList &videoExtensions();   // ".avi", ".mpg", … ".m4v"
const QStringList &audioExtensions();   // ".wav", ".mp3", …
bool isVideo(const QString &path);
bool isAudio(const QString &path);
bool isMedia(const QString &path);
QString videoFilter();   // "All Video files (*.avi …)"
QString audioFilter();
QString mediaFilter();
}  // namespace MediaFilters

// The "Select media" panel (also embedded in the Information dialog): the
// video/audio file and an optional external audio stream, each with a Browse
// button. Port of `JVideofileSelector` (without the VLC-era audio cache row).
class MediaSelector : public QWidget {
    Q_OBJECT
public:
    explicit MediaSelector(QWidget *parent = nullptr);
    void setMediaFile(AppMediaFile *mfile);
    void updateFiles();
    // OK is allowed when the video exists and the audio is embedded or exists.
    bool isValidSelection() const;
    void setSelectorEnabled(bool enabled);

signals:
    void selectionChanged();

private:
    QString chooseFile(const QString &current, const QString &filter);
    void updateStreams();
    AppMediaFile *mfile_ = nullptr;
    QLineEdit *vfName_, *afName_;
    QCheckBox *externalAudio_;
    QPushButton *vBrowse_, *aBrowse_;
    QLabel *streamLabel_;
    QComboBox *streamBox_;
    QList<AudioStreamInfo> shownStreams_;
};

// The media bundle of a document with the app-side behaviour: guessing the
// video from the subtitle name, the selection dialog, the waveform peaks and
// the clip playback. Port of `MediaFile`/`VideoFile.guessFile`.
class AppMediaFile : public MediaFile {
public:
    AppMediaFile();
    AppMediaFile(const AppMediaFile &other);
    ~AppMediaFile() override;

    // A video or an audio-only file: opened as the media of a document, never as subtitles.
    static bool isMediaFile(const QString &path) { return MediaFilters::isMedia(path); }
    static QString videoFilterString() { return MediaFilters::videoFilter(); }

    // Make sure a valid video is set: true immediately when one exists (and
    // not forced), otherwise guess and ask the user. False when cancelled.
    bool validateMediaFile(const Subtitles *subs, bool forceNew, QWidget *parent);
    void guessMediaFiles(const Subtitles *subs);
    static std::shared_ptr<VideoFile> guessVideo(const Subtitles *subs);

    bool equals(const AppMediaFile &other) const;
    void setVideoPath(const QString &path);
    void setAudioPath(const QString &path);
    void setAudioFileUnused();
    // "New from video file": set the video and mark the audio embedded.
    void setNewVideoFile(const QString &path);

    MediaSelector *selector();
    void setSelectorEnabled(bool enabled);

    // The audio streams of the audio source (the video, or the separate audio
    // file), and of any file; probed once per file version.
    QList<AudioStreamInfo> audioStreams() const;
    static QList<AudioStreamInfo> audioStreamsOf(const QString &path);
    // The stream used (container index, -1: the file's only one); the waveform
    // follows it and the listener hears of it.
    void setAudioStream(int stream);
    void setAudioStreamListener(std::function<void()> fn) { audioStreamChanged_ = std::move(fn); }
    // For the player: the separate audio file (empty when the video's own audio
    // is used) and the mpv audio track ("auto" or a number).
    QString externalAudioPath() const;
    QString mpvAudioTrack() const;
    // The stream's position among the audio streams (ffmpeg 0:a:N), 0 when unknown.
    int audioStreamPosition() const;

    // Waveform: the peaks of the audio source, from the cache of an earlier
    // analysis, or (`analyse`: the user asked) decoded now; an analysis under
    // way (another window's) is joined. True when the peaks are complete.
    // `listener` follows the progress.
    bool startPeaks(AudioPeaksListener *listener, bool analyse);
    enum class PeaksState {
        NONE,        // no audio source
        NO_AUDIO,    // the source has no audio stream
        CHECKING,    // the cache is being read
        MISSING,     // never analysed (or the analysis failed or was cancelled)
        ANALYSING,
        READY
    };
    PeaksState peaksState() const;
    // Preview closed: an unfinished analysis stops, finished peaks are kept.
    void stopPeaks();
    void cancelPeaks();
    std::unique_ptr<AudioPreviewData> getAudioPreview(const WaveGrid &grid) const;
    // Video key frames (seconds) within [from,to], known once the audio source was analysed.
    QVector<double> keyframes(double from, double to) const;

private:
    void audioChanged();
    void disconnectListener();
    std::shared_ptr<AudioPeaks> peaks_;
    AudioPeaksListener *listener_ = nullptr;
    QList<QMetaObject::Connection> listenerConnections_;
    std::unique_ptr<MediaSelector> selector_;
    std::function<void()> audioStreamChanged_;
};
