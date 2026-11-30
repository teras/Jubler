/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QList>
#include <QWidget>
#include <functional>

#include "core/media/AudioStreams.h"

class MpvPlayer;
class QSlider;
class QLabel;
class QToolButton;
class QToolBar;
class QMenu;
class QShortcut;

// The transport bar under the video: seek slider with time label, play/pause,
// ±10 s / ±30 s, volume and speed popup sliders and the synchronisation
// "pipette". Port of `JEmbeddedPreviewControls`.
class PreviewControls : public QWidget {
    Q_OBJECT
public:
    enum class PipetteState { IDLE, SEARCHING, CAPTURED };

    explicit PreviewControls(MpvPlayer *player, QWidget *parent = nullptr);

    void setPipetteState(PipetteState s);
    void setPipetteListener(std::function<void()> fn) { pipette_ = std::move(fn); }
    void setPipetteVisible(bool visible);
    // Space plays and pauses, Left/Right go by 10 s, Down/Up by 30 s.
    void setKeysEnabled(bool enabled);
    // The audio streams of the media (the button shows only with more than
    // one), `current` the container index used; `pick` gets the user's choice.
    void setAudioStreams(const QList<AudioStreamInfo> &streams, int current, std::function<void(const AudioStreamInfo &)> pick);
    // A drag of the playhead elsewhere than on the seek bar, as one on it: a
    // fast seek to every place, an exact one to the last. A video that plays
    // stands still meanwhile, and (with `resume`) plays on from there.
    void dragTo(qint64 ms);
    void endDrag(qint64 ms, bool resume);
    // (timeMs, playing) on every time tick.
    void setPlaybackObserver(std::function<void(qint64, bool)> fn) { observer_ = std::move(fn); }

signals:
    // The user moved the video (seek bar, skip or play buttons): the preview
    // follows it again.
    void userNavigated();

protected:
    bool eventFilter(QObject *obj, QEvent *e) override;

private:
    void onPlayingStateChanged(bool playing);
    void onTimeChanged(qint64 ms);
    void onDurationAvailable(qint64 ms);
    void onMediaLoaded();
    void onMediaLoading(qint64 startMs);
    void setControlsEnabled(bool enabled);
    void hidePopups();
    void showSliderPopup(QToolButton *button, QMenu *popup);
    void setTimeLabel(qint64 ms);
    static QString formatTime(qint64 ms);
    static QString speedLabel(double v);

    MpvPlayer *player_;
    QSlider *seek_;
    QLabel *timeLabel_;
    QToolBar *bar_;
    QToolButton *playPause_, *volumeB_, *speedB_, *pipetteB_, *streamB_;
    QAction *streamAction_, *pipetteSeparator_;
    int streamNumber_ = 0;   // shown on the stream button
    QList<QWidget *> transport_;
    QList<QShortcut *> keys_;
    QMenu *volumePopup_, *speedPopup_;
    QSlider *volumeS_, *speedS_;
    QLabel *volumeL_, *speedL_;
    bool ignoringSlider_ = false;
    bool scrubbing_ = false;
    bool playedBeforeDrag_ = false;
    bool moved_ = false;    // the handle was dragged since it was pressed
    qint64 scrubMs_ = -1;   // the latest drag target (mpv's other reports are skipped)
    qint64 durationMs_ = 0;
    std::function<void()> pipette_;
    std::function<void(qint64, bool)> observer_;
};
