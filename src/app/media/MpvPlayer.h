/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QImage>
#include <QElapsedTimer>
#include <QTimer>
#include <QWidget>
#include <QPoint>
#include <QString>

struct mpv_handle;
struct mpv_render_context;
class QOpenGLWidget;

// The video preview widget: libmpv decodes and renders (render API on a GL
// context; works on Wayland/X11/macOS/Windows alike; without OpenGL its
// software renderer draws into an image instead), subtitles are drawn by
// libass from a file the preview exports. Port of the user-visible behaviour
// of `VLCPreview` without the paused-seek "nudge": mpv seeks frame-exactly
// (hr-seek) and redraws the paused frame when the subtitle file is reloaded.
class MpvPlayer : public QWidget {
    Q_OBJECT
public:
    explicit MpvPlayer(QWidget *parent = nullptr);
    ~MpvPlayer() override;

    // Whether libmpv could be created at all (false → the preview shows a label).
    bool isValid() const { return mpv_ != nullptr; }
    // Whether an OpenGL context can be made current here. Without one no
    // QOpenGLWidget may exist: it moves its whole window onto OpenGL, and a
    // window that cannot get it is never painted.
    static bool openGLAvailable();

    // Load a media file; playback starts paused at `startMs`.
    // `audioFile`: a separate audio file played instead of the video's own
    // sound (empty: none); `audioTrack`: mpv's audio track ("auto" or the number).
    void loadMedia(const QString &path, qint64 startMs, const QString &audioFile = QString(), const QString &audioTrack = QStringLiteral("auto"));
    // Another audio track of the file that is open (no reload).
    void setAudioTrack(const QString &audioTrack);
    bool hasMedia() const { return !path_.isEmpty(); }
    QString mediaPath() const { return path_; }
    // `path` is open, being opened or waiting for the render context — not a
    // file whose load failed (that one is only remembered).
    bool holds(const QString &path) const { return path_ == path && (loaded_ || loading_ || loadDeferred_); }

    void play();
    // Play from `startMs` to `endMs` ("play current subtitle"), then stand at
    // `startMs` again: mpv ends the file at `endMs` itself, frame exactly.
    // Any other navigation (a seek, a skip, play, pause, a new media) drops it.
    void playRange(qint64 startMs, qint64 endMs);
    void pause();
    void togglePlayPause();
    bool isPlaying() const { return playing_; }
    bool isAtEnd() const { return atEof_; }
    // Absolute, frame-exact seek (ms). Reported back through timeChanged.
    void seek(qint64 ms);
    // A step of a drag: a key-frame seek, fast, unless `exact`. One is on its
    // way at a time; the newest step waits for it to land, older ones are
    // dropped.
    void scrubTo(qint64 ms, bool exact);
    // One frame forwards or back; a video that plays is paused.
    void stepFrame(bool forward);
    // Forwards or back from where the player is (mpv counts it, and stops at
    // the ends of the media).
    void skip(qint64 deltaMs);
    // Where the player stands, as it last reported — or, while a seek of ours
    // is still on its way, where it was asked to go. `timeChanged` carries the
    // reported positions only.
    double time() const { return timeMs_ / 1000.0; }
    qint64 timeMs() const { return timeMs_; }
    qint64 durationMs() const { return durationMs_; }
    void setSpeed(double rate);
    void setVolume(int percent);

    // Show the subtitles of `path` (ASS); reloading the same path re-reads it.
    void setSubtitleFile(const QString &path);
    void release();

signals:
    void playingStateChanged(bool playing);
    void timeChanged(qint64 ms);
    void durationAvailable(qint64 ms);
    void renderUnavailable();   // no render context: no video frames
    void mediaLoading(qint64 startMs);   // another file: nothing of the old one holds
    void mediaLoaded();         // the file is open: it can be played and sought
    void rangeEnded(qint64 startMs);   // a played subtitle is over, standing at its start
    void doubleClicked();       // on the picture, with a media open

public:
    QSize sizeHint() const override { return QSize(400, 256); }

protected:
    void paintEvent(QPaintEvent *e) override;   // the software renderer's frames
    // A click on the picture plays or pauses, as in media players.
    void mousePressEvent(QMouseEvent *e) override;
    // A drag on the picture moves the whole window.
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;

private:
    class GLView;
    // The render context: OpenGL in `glView_` (from its initializeGL) or, without
    // OpenGL, the software renderer (from the constructor).
    void createRenderContext(bool gl);
    void renderGL();
    void handleEvents();
    void handleEvent(void *event);
    // `serial` comes back with MPV_EVENT_COMMAND_REPLY; 0 for the answers we
    // have no use for.
    void command(const QStringList &args, quint64 serial = 0);
    void setOption(const char *name, const QString &value);
    // The seek itself; unlike seek() it does not end a played range. mpv keeps
    // only the newest of the seeks it has not performed yet, so each one goes
    // out at once; its serial tells its reply from those of the ones before.
    void applySeek(qint64 ms, bool exact = true);
    // The seek command, wherever the target came from (absolute or relative).
    void sendSeek(const QString &target, const QString &flags);
    // The player already shows the frame `ms` falls in (so seeking there would
    // only step the picture back to the frame before it).
    bool standsAt(qint64 ms) const;
    // The furthest an exact seek may go: the start of the last frame (the
    // probe's, else the one within the duration). Past it hr-seek finds no
    // frame to stop on and ends at EOF.
    qint64 lastFrameMs() const;
    // The end of the media as the probe of `path` read it.
    void setVideoEnd(const QString &path, double lastFrameS, double lastKeyFrameS);
    // Within the last group of pictures a demuxer seek that falls a little
    // after the last key frame finds no other one before the end: hr-seek
    // then shows nothing (the old picture stays, black after a load, and mpv
    // makes up a position). The offset takes it back to that key frame.
    void reachLastKeyFrame(qint64 ms);
    // Forget a played range (any navigation of the user's own does).
    void dropRange();
    // A landing of an exact seek that overshot its target means the demuxer
    // went to the key frame after the point hr-seek gave it (MPEG-TS and other
    // files without an index): the seek goes again from further back. So does
    // a landing well before its target: the demuxer went past the last key
    // frame and hit the end. True when it does, so the landing is not reported.
    bool retryOvershoot(qint64 landedMs);
    // mpv's frame-back-step fails where the demuxer cannot reach the key frame
    // before the one shown (MPEG-TS at a key frame: "Backstep failed.") and the
    // picture stays. Such a step, and every step back in MPEG-TS, is an exact
    // seek one frame back, whose landing must be before `fromMs`. False when
    // there is no frame before it.
    bool stepBackBySeek(qint64 fromMs);
    // Set the end of a played range on mpv (playRange, after its play()).
    void armRange(qint64 startMs, qint64 endMs);
    static void onUpdate(void *ctx);
    static void onWakeup(void *ctx);
    // Playback whose position stands still while the audio output is open
    // (an output that opened but never consumes, as on a Mac without any
    // output device) goes on without sound: the null output gives the clock.
    void checkStall();
    void useNullAudio(const char *why);
    // `playing_` from the state it depends on, emitting playingStateChanged
    // when it changes. Called after any of them changes, so that the button
    // follows mpv whatever order the reports come in.
    void updatePlaying();

    mpv_handle *mpv_ = nullptr;
    mpv_render_context *renderCtx_ = nullptr;
    QOpenGLWidget *glView_ = nullptr;   // the picture with OpenGL; without it this widget paints `frame_`
    QImage frame_;
    QString path_, subPath_;
    QString audioFile_, audioTrack_ = QStringLiteral("auto");
    bool playing_ = false;      // what updatePlaying() last derived
    // The pause flag we last set: our intention only. mpv's reports of the flag
    // go to `mpvPaused_`, never here: a report of an older setting arriving
    // after a newer one would otherwise undo it.
    bool pauseRequested_ = true;
    // The pause flag mpv last reported. mpv reports a property only when it
    // differs from the last report, so this is always where it ends up, even
    // when the changes in between are never reported.
    bool mpvPaused_ = true;
    bool atEof_ = false;        // paused on the last frame (keep-open)
    bool released_ = false;
    bool loaded_ = false;
    QPoint pressPos_;           // where the left button went down on the picture (screen)
    bool leftPressed_ = false;  // ... and has not come up yet
    struct Playback { bool playing = false; qint64 ms = 0; bool range = false; qint64 rangeStartMs = 0, rangeEndMs = 0; };
    Playback beforeClick_;      // at that press
    bool loading_ = false;
    bool loadDeferred_ = false;   // until the render context exists
    bool renderImpossible_ = false;   // the context failed: nothing to wait for
    qint64 pendingSeekMs_ = -1;   // asked for while the file was still loading
    qint64 loadStartMs_ = 0;      // where the load on its way will open the file
    // A seek of ours is on its way: until it lands, mpv reports the position we
    // are leaving. `seekAccepted_` says mpv has taken the newest one, so the
    // next restart of playback is its landing, not a file that just started.
    bool seeking_ = false;
    bool seekAccepted_ = false;
    bool coarseSeek_ = false;   // the newest one goes to a key frame, not to its target
    qint64 dragMs_ = -1;        // the newest step of a drag, waiting for the seek on its way
    bool dragExact_ = false;
    quint64 seekSerial_ = 0;
    // The target of the newest exact seek (or of the file's opening position),
    // compared with where it lands; -1 when there is nothing to compare.
    qint64 exactTargetMs_ = -1;
    bool checkingLanding_ = false;   // its position is asked for: the reply decides
    bool retryingSeek_ = false;      // the seek being sent repeats one that overshot
    int overshootRetries_ = 0;
    // A landing at or after this is a miss of the newest exact seek, whatever
    // its target (a step back must leave the frame it starts from); -1 when the
    // target with some slack decides.
    qint64 landingLimitMs_ = -1;
    qint64 backStepFromMs_ = -1;   // a frame-back-step on its way, from this position
    // MPEG-TS has no index: mpv's frame-back-step fails at its key frames and,
    // in a file opened with "start" in its last group of pictures, crashes
    // mpv 0.42 (segfault in the core thread). There a step back is always an
    // exact seek.
    bool seekBackStep_ = false;
    // hr-seek-demuxer-offset learned for the open file: how far before the
    // target the demuxer is sent so that it lands on a key frame at or before it.
    double demuxerOffsetS_ = 0;
    // The last frame and the last key frame of the open file, read by the
    // media probe (MPEG-TS only); -1 while unknown.
    qint64 lastFrameMs_ = -1, lastKeyFrameMs_ = -1;
    bool rangeActive_ = false;    // an A-B loop of ours is set on mpv
    qint64 rangeStartMs_ = 0;     // where it stands again once the range is over
    qint64 rangeEndMs_ = 0;
    double frameMs_ = 0;          // one frame of the media, 0 while unknown
    qint64 timeMs_ = 0, durationMs_ = 0;
    int volume_ = 100;
    double speed_ = 1.0;
    QTimer *stallTimer_ = nullptr;
    QElapsedTimer sinceAdvance_;   // since the position last moved while playing
    bool nullAudio_ = false;
};
