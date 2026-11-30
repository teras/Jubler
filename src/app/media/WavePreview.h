/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QElapsedTimer>
#include <QVector>
#include <QWidget>
#include <functional>
#include <memory>

#include "app/media/AudioPeaks.h"

class AppMediaFile;
class Timeline;
class QLabel;
class QProgressBar;
class QPushButton;
class QTimer;
class QVBoxLayout;

// The waveform area: one panel per audio channel drawing the min/max peaks of
// the visible window with the selected subtitles highlighted, a progress row
// while the audio is analysed (the waveform fills in meanwhile), "maximize" normalisation and the "play
// current subtitle" trigger. An audio never analysed shows a button that
// starts the analysis (the Java analysed every media at once); a source
// without audio says so. Port of `JWavePreview` + `JAudioLoader`.
class WavePreview : public QWidget, public AudioPeaksListener {
    Q_OBJECT
public:
    explicit WavePreview(Timeline *timeline, QWidget *parent = nullptr);

    void updateMediaFile(AppMediaFile *mfile);
    void setTime(double start, double end);
    void setWaveEnabled(bool enabled);
    void setMaximized(bool maximized);
    // Decode the audio now (the button, the menu); false when there is nothing to analyse.
    bool analyse();
    bool canAnalyse() const;
    // Called when canAnalyse may have changed.
    void setStateListener(std::function<void()> fn) { stateChanged_ = std::move(fn); }

    // AudioPeaksListener (GUI thread)
    void startPeaks() override;
    void stopPeaks() override;
    void updatePeaks(float position) override;
    QObject *peaksContext() override { return this; }

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

protected:
    void resizeEvent(QResizeEvent *e) override;

private:
    class Channel;
    // The columns of the window as it is now; the heights of "maximize" reach
    // theirs gradually when `smooth` (scrolling), else at once.
    void updateWave(bool smooth);
    void updateGains(bool smooth);
    void gainStep();
    bool easeGains(double seconds);   // false: all there
    void updatePrompt();

    Timeline *timeline_;
    AppMediaFile *mfile_ = nullptr;
    std::unique_ptr<AudioPreviewData> data_;
    WaveGrid grid_;
    double start_ = -1, end_ = -1;
    QVector<float> gains_;   // per channel, as drawn
    QTimer *gainTimer_;
    QElapsedTimer gainClock_;
    bool enabled_ = false, maximized_ = false;
    QVBoxLayout *layout_;
    QWidget *loaderRow_;
    QProgressBar *progress_;
    QPushButton *analyseB_;
    QLabel *noAudio_;
    QList<Channel *> channels_;
    std::function<void()> stateChanged_;
};
