/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/media/WavePreview.h"

#include <QFontInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>

#include "app/media/AppMediaFile.h"
#include "app/media/Timeline.h"
#include "core/i18n/I18N.h"
#include "core/subs/Subtitles.h"

namespace {
// java.awt.Color darker()/brighter() (factor 0.7, alpha kept).
QColor javaDarker(const QColor &c) {
    return QColor(std::max(int(c.red() * 0.7), 0), std::max(int(c.green() * 0.7), 0), std::max(int(c.blue() * 0.7), 0), c.alpha());
}
QColor javaBrighter(const QColor &c) {
    int r = c.red(), g = c.green(), b = c.blue();
    const int i = int(1.0 / (1.0 - 0.7));
    if (r == 0 && g == 0 && b == 0) return QColor(i, i, i, c.alpha());
    if (r > 0 && r < i) r = i;
    if (g > 0 && g < i) g = i;
    if (b > 0 && b < i) b = i;
    return QColor(std::min(int(r / 0.7), 255), std::min(int(g / 0.7), 255), std::min(int(b / 0.7), 255), c.alpha());
}
// Graphics.fill3DRect(x, y, w, h, raised = false): a sunken box; its border is
// one device pixel (`px`) inside the box.
void fill3DRect(QPainter &p, const QRectF &r, const QColor &c, double px) {
    const QColor dark = javaDarker(c), bright = javaBrighter(c);
    const double x = r.x(), y = r.y(), w = r.width(), h = r.height();
    auto rect = [&p](double rx, double ry, double rw, double rh, const QColor &col) {
        if (rw > 0 && rh > 0) p.fillRect(QRectF(rx, ry, rw, rh), col);   // AWT draws nothing for empty sizes
    };
    rect(x + px, y + px, w - 2 * px, h - 2 * px, dark);
    rect(x, y, px, h, dark);
    rect(x + px, y, w - 2 * px, px, dark);
    rect(x + px, y + h - px, w - px, px, bright);
    rect(x + w - px, y, px, h - px, bright);
}

const QColor BackEven(0, 20, 0), BackOdd(0, 20, 20);
const QColor WaveColor(150, 220, 150);
constexpr double GAIN_TIME = 0.15;   // seconds: the time constant of a height change
constexpr int GAIN_STEP_MS = 16;
}  // namespace

// One channel strip.
class WavePreview::Channel : public QWidget {
public:
    Channel(WavePreview *owner, int index) : QWidget(owner), owner_(owner), index_(index) {
        setMouseTracking(true);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        const int w = width(), h = height();
        p.fillRect(0, 0, w - 1, h - 1, index_ % 2 == 0 ? BackEven : BackOdd);
        // Selected subtitles first (behind the peaks), placed as on the timeline.
        const PixelMap map(this);
        for (const auto &s : owner_->timeline_->getSelectedList()) {
            double a = s->startPercent, b = s->endPercent;
            if (a > b) std::swap(a, b);
            fill3DRect(p, map.span(a, b, h), Timeline::SelectColor, map.onePixel());
        }
        p.setPen(Qt::white);
        p.drawRect(0, 0, w - 1, h - 1);
        const bool silent = !owner_->noAudio_->isHidden();   // no audio: no signal line to draw
        if (const AudioPreviewData *d = owner_->data_.get(); d && !silent) {
            if (index_ < d->channels) {
                const double gain = owner_->gains_.value(index_, 1);
                auto level = [gain](double v) { return std::clamp(0.5 + (v - 0.5) * gain, 0.0, 1.0); };
                for (int i = 0; i < d->length; ++i) {
                    const double x1 = map.x(double(i) / d->length), x2 = map.x(double(i + 1) / d->length);
                    // Positive samples upward: 1 → top, 0 → bottom.
                    int y1 = int(h * (1 - level(d->maxOf(index_, i)))), y2 = int(h * (1 - level(d->minOf(index_, i))));
                    if (y1 > y2) std::swap(y1, y2);
                    p.fillRect(QRectF(x1, y1, std::max(map.onePixel(), x2 - x1), std::max(1, y2 - y1)), WaveColor);
                }
            }
        }
        if (!silent) {
            p.setPen(Qt::lightGray);
            p.drawLine(1, h / 2, w - 1, h / 2);
        }
        const double start = owner_->start_, span = owner_->end_ - owner_->start_, head = owner_->timeline_->playhead();
        if (head >= 0 && span > 0)
            p.fillRect(QRectF(map.x((head - start) / span), 0, map.onePixel(), h), Timeline::PlayheadColor);
    }
    void mousePressEvent(QMouseEvent *e) override { owner_->timeline_->forwardMousePress(e); }
    void mouseMoveEvent(QMouseEvent *e) override { owner_->timeline_->forwardMouseMove(e); }
    void mouseReleaseEvent(QMouseEvent *e) override { owner_->timeline_->forwardMouseRelease(e); }
    void wheelEvent(QWheelEvent *e) override { owner_->timeline_->forwardWheel(e); }

private:
    WavePreview *owner_;
    int index_;
};

WavePreview::WavePreview(Timeline *timeline, QWidget *parent) : QWidget(parent), timeline_(timeline) {
    layout_ = new QVBoxLayout(this);
    layout_->setContentsMargins(0, 0, 0, 0);
    layout_->setSpacing(0);
    loaderRow_ = new QWidget(this);
    auto *lr = new QHBoxLayout(loaderRow_);
    lr->setContentsMargins(4, 2, 4, 2);
    progress_ = new QProgressBar(loaderRow_);
    progress_->setRange(0, 100);
    progress_->setTextVisible(true);
    auto *cancel = new QPushButton(__("Cancel"), loaderRow_);
    cancel->setCursor(Qt::ArrowCursor);   // not the one the timeline gives this widget
    connect(cancel, &QPushButton::clicked, this, [this]() { if (mfile_) mfile_->cancelPeaks(); });
    lr->addWidget(progress_, 1);
    lr->addWidget(cancel);
    loaderRow_->hide();
    layout_->addWidget(loaderRow_);
    // Over the strips, in their middle.
    analyseB_ = new QPushButton(__("Analyse audio (waveform and key frames)"), this);
    analyseB_->setFocusPolicy(Qt::NoFocus);
    analyseB_->setCursor(Qt::ArrowCursor);
    // Drawn over the always-dark waveform: an explicit chip, so that no platform
    // style (macOS draws a flat, transparent button with dark text) leaves the
    // text dark on dark or lets the zero line run through it.
    analyseB_->setStyleSheet(QStringLiteral(
        "QPushButton { color: #ffffff; background: rgba(28, 92, 160, 235); border: 1px solid rgba(255, 255, 255, 110);"
        " border-radius: 6px; padding: 7px 16px; font-weight: bold; }"
        "QPushButton:hover { background: rgba(40, 116, 196, 245); border-color: rgba(255, 255, 255, 170); }"
        "QPushButton:pressed { background: rgba(20, 70, 125, 245); }"));
    connect(analyseB_, &QPushButton::clicked, this, [this]() { analyse(); });
    analyseB_->hide();
    noAudio_ = new QLabel(__("No audio"), this);
    noAudio_->setStyleSheet(QStringLiteral("QLabel { color: #f2f2f2; background: rgba(0, 0, 0, 200); border: 1px solid rgba(255, 255, 255, 90);"
                                           " border-radius: 6px; padding: 6px 16px; font-weight: bold; font-size: %1pt; }")
                                .arg(QFontInfo(noAudio_->font()).pointSizeF() * 1.25, 0, 'f', 1));
    noAudio_->setAttribute(Qt::WA_TransparentForMouseEvents);
    noAudio_->hide();
    gainTimer_ = new QTimer(this);
    gainTimer_->setInterval(GAIN_STEP_MS);
    connect(gainTimer_, &QTimer::timeout, this, &WavePreview::gainStep);
    timeline_->setWavePreview(this);
    updateWave(false);
}

void WavePreview::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    updateWave(false);
    for (QWidget *w : {static_cast<QWidget *>(analyseB_), static_cast<QWidget *>(noAudio_)}) {
        w->adjustSize();
        w->move((width() - w->width()) / 2, (height() - w->height()) / 2);
    }
}

bool WavePreview::canAnalyse() const {
    return enabled_ && mfile_ && mfile_->peaksState() == AppMediaFile::PeaksState::MISSING;
}

bool WavePreview::analyse() {
    if (!canAnalyse()) return false;
    mfile_->startPeaks(this, true);
    updatePrompt();
    return true;
}

void WavePreview::updatePrompt() {
    const AppMediaFile::PeaksState state = enabled_ && mfile_ ? mfile_->peaksState() : AppMediaFile::PeaksState::NONE;
    analyseB_->setVisible(state == AppMediaFile::PeaksState::MISSING);
    noAudio_->setVisible(state == AppMediaFile::PeaksState::NO_AUDIO);
    for (QWidget *w : {static_cast<QWidget *>(analyseB_), static_cast<QWidget *>(noAudio_)}) {
        if (!w->isVisible()) continue;
        w->adjustSize();
        w->move((width() - w->width()) / 2, (height() - w->height()) / 2);
        w->raise();
    }
    for (Channel *c : channels_) c->update();
    if (stateChanged_) stateChanged_();
}

QSize WavePreview::sizeHint() const { return QSize(50, 50); }
QSize WavePreview::minimumSizeHint() const { return QSize(10, 20); }

void WavePreview::updateMediaFile(AppMediaFile *mfile) {
    mfile_ = mfile;
    gains_.clear();   // another media: its heights at once
    updatePrompt();
}

void WavePreview::setTime(double start, double end) {
    if (start == start_ && end == end_) {
        for (Channel *c : channels_) c->update();
        return;
    }
    const bool scrolled = std::abs(start - start_) < (end - start) / 2;   // not a jump
    start_ = start;
    end_ = end;
    updateWave(scrolled);
}

void WavePreview::setWaveEnabled(bool enabled) {
    enabled_ = enabled;
    updateWave(false);
    updatePrompt();
}

void WavePreview::setMaximized(bool maximized) {
    maximized_ = maximized;
    updateWave(false);
}

void WavePreview::updateWave(bool smooth) {
    data_.reset();
    if (grid_.update(start_, end_, int(std::lround(width() * devicePixelRatioF())))) smooth = false;   // zoom, resize
    if (enabled_ && mfile_) data_ = mfile_->getAudioPreview(grid_);
    if (!data_) data_ = std::make_unique<AudioPreviewData>(AudioPreviewData::demo());
    updateGains(smooth);
    if (channels_.size() == data_->channels) {   // same panels: repaint only
        for (Channel *c : channels_) c->update();
        return;
    }
    for (Channel *c : channels_) {
        layout_->removeWidget(c);
        c->deleteLater();
    }
    channels_.clear();
    for (int i = 0; i < data_->channels; ++i) {
        auto *c = new Channel(this, i);
        channels_.append(c);
        layout_->insertWidget(layout_->count() - 1, c, 1);   // before the loader row
    }
}

void WavePreview::updateGains(bool smooth) {
    if (!smooth || gains_.size() != data_->channels) {
        gainTimer_->stop();
        gains_.resize(data_->channels);
        for (int c = 0; c < gains_.size(); ++c) gains_[c] = maximized_ ? data_->maximizeFactor(c) : 1;
        return;
    }
    if (gainTimer_->isActive() || !easeGains(0)) return;
    gainClock_.start();
    gainTimer_->start();
}

bool WavePreview::easeGains(double seconds) {
    const double part = 1 - std::exp(-seconds / GAIN_TIME);
    bool moving = false;
    for (int c = 0; c < gains_.size(); ++c) {
        const float target = maximized_ ? data_->maximizeFactor(c) : 1;
        gains_[c] += float((target - gains_[c]) * part);
        if (std::abs(target - gains_[c]) <= 0.002f * target || (target == 0 && gains_[c] < 0.01f))
            gains_[c] = target;
        else
            moving = true;
    }
    return moving;
}

void WavePreview::gainStep() {
    if (!easeGains(gainClock_.restart() / 1000.0)) gainTimer_->stop();
    for (Channel *c : channels_) c->update();
}

void WavePreview::startPeaks() {
    progress_->setRange(0, 100);
    progress_->setValue(0);
    loaderRow_->show();
    updatePrompt();
}

// The peaks decoded so far are drawn while the analysis goes on.
void WavePreview::updatePeaks(float position) {
    if (position < 0)
        progress_->setRange(0, 0);   // busy indicator
    else
        progress_->setValue(int(position * 100));
    updateWave(true);
    timeline_->update();   // key frames arrive with the peaks
}

void WavePreview::stopPeaks() {
    loaderRow_->hide();
    updateWave(false);
    timeline_->update();
    updatePrompt();
}
