/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/media/AppMediaFile.h"
#include "app/media/Timeline.h"

#include <QApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <utility>

#include "app/Theme.h"
#include "app/media/SubPreview.h"
#include "app/media/WavePreview.h"
#include "app/ui/MainWindow.h"
#include "core/i18n/I18N.h"
#include "core/subs/Subtitles.h"
#include "core/undo/UndoList.h"

// ---- Timeline --------------------------------------------------------------------------------

const QColor Timeline::BackColor = Qt::black;
const QColor Timeline::SubColor(76, 175, 80);   // Material Green 500: clear on the black strip, not glaring
const QColor Timeline::SelectColor(20, 140, 255);
const QColor Timeline::OverlapColor(230, 50, 20);
const QColor Timeline::PlayheadColor(255, 60, 60);

namespace {
bool numbersEqual(double a, double b) {
    return std::abs(a - b) <= 1e-7 * std::max(1.0, std::max(std::abs(a), std::abs(b)));
}
// Sunken/raised 3D rectangle in the Swing sense, its one-pixel border inside
// the box (`px` = one device pixel).
void fill3D(QPainter &p, const QRectF &r, const QColor &c, bool raised, double px) {
    if (r.width() <= 0 || r.height() <= 0) return;
    p.fillRect(r, c);
    const QColor light = c.lighter(140), dark = c.darker(140);
    const QColor topLeft = raised ? light : dark, bottomRight = raised ? dark : light;
    p.fillRect(QRectF(r.left(), r.top(), r.width(), px), topLeft);
    p.fillRect(QRectF(r.left(), r.top(), px, r.height()), topLeft);
    p.fillRect(QRectF(r.left(), r.bottom() - px, r.width(), px), bottomRight);
    p.fillRect(QRectF(r.right() - px, r.top(), px, r.height()), bottomRight);
}
}  // namespace

Timeline::Timeline(MainWindow *parent, ViewWindow *view, SubPreview *preview, QWidget *widget)
    : QWidget(widget), parent_(parent), view_(view), preview_(preview) {
    setMouseTracking(true);
    setMinimumSize(20, 20);
}

void Timeline::setPlayhead(double seconds) {
    playhead_ = seconds;
    update();
    if (ruler_) ruler_->setPlayhead(seconds);
}

void Timeline::repaintAll() {
    update();
    if (wave_) wave_->update();
}

QList<Timeline::SubInfoPtr> Timeline::others(const SubInfoPtr &self) const {
    QList<SubInfoPtr> out;
    for (const auto &s : selected_) if (s != self) out.append(s);
    for (const auto &s : remaining_) if (s != self) out.append(s);
    return out;
}

Timeline::Hit Timeline::findAction(const QList<SubInfoPtr> &list, bool selected, int x) {
    const double w = width();
    for (const SubInfoPtr &info : list) {
        const double sp = info->startPercent * w, ep = info->endPercent * w;
        if (std::abs(ep - x) <= MARGIN) {
            // A zero-length subtitle butted against a following one can only
            // be expanded to the left.
            if (numbersEqual(info->startPercent, info->endPercent))
                for (const SubInfoPtr &o : others(info))
                    if (numbersEqual(o->startPercent, info->endPercent)) return {MouseLocation::LEFT, selected, info};
            return {MouseLocation::RIGHT, selected, info};
        }
        if (std::abs(sp - x) <= MARGIN) return {MouseLocation::LEFT, selected, info};
        const double f = x / w;
        if (f >= info->startPercent && f <= info->endPercent) return {MouseLocation::IN, selected, info};
    }
    return {};
}

void Timeline::updateCursor(const Hit &h, bool mouseDown) {
    Qt::CursorShape c = Qt::ArrowCursor;
    switch (h.location) {
        case MouseLocation::OUT: c = !ruler_ ? Qt::ArrowCursor : mouseDown ? Qt::ClosedHandCursor : Qt::OpenHandCursor; break;
        case MouseLocation::IN: c = mouseDown ? Qt::SizeAllCursor : Qt::PointingHandCursor; break;
        case MouseLocation::LEFT: c = Qt::SizeHorCursor; break;
        case MouseLocation::RIGHT: c = Qt::SizeHorCursor; break;
    }
    const QCursor cur = Theme::cursor(c);
    setCursor(cur);
    if (wave_) wave_->setCursor(cur);
}

Timeline::Hit Timeline::findAnyAction(int x, bool mouseDown) {
    Hit h = findAction(selected_, true, x);
    if (h.location == MouseLocation::OUT) h = findAction(remaining_, false, x);
    updateCursor(h, mouseDown);
    return h;
}

// A press whose release never came (it went elsewhere: seen once on macOS,
// after a click on the waveform) would turn the hover into a drag of the
// selection and the next click into its drop. It is finished where the
// button was last down; this move has none.
void Timeline::finishLostPress(QMouseEvent *e) {
    if ((!panning_ && !mouseDown_) || (e->buttons() & Qt::LeftButton)) return;
    QMouseEvent release(QEvent::MouseButtonRelease, e->position(), e->scenePosition(), e->globalPosition(), Qt::LeftButton, Qt::NoButton,
                        e->modifiers());
    mouseReleaseEvent(&release);
}

void Timeline::mouseMoveEvent(QMouseEvent *e) {
    finishLostPress(e);
    if (panning_) {
        ruler_->forwardMouseMove(e);
        return;
    }
    if (!mouseDown_) {
        findAnyAction(int(e->position().x()), false);
        return;
    }
    // Drag, from a few pixels on: the jitter of a click moves nothing.
    if (!dataHasChanged_ && std::abs(int(e->position().x()) - mouseDownPixels_) < QApplication::startDragDistance()) return;
    dataHasChanged_ = true;
    double dt = double(int(e->position().x()) - mouseDownPixels_) / width();
    const bool noSnap = e->modifiers() & Qt::AltModifier;
    if (!noSnap) dt = dt < 0 ? std::max(dt, -leftSnap_) : std::min(dt, rightSnap_);
    // Key frames are magnets (never past the neighbour limits above): a dragged
    // edge — or, for subtitles dragged by their middle, the first start —
    // is caught when it comes within a few pixels of one or jumps across it,
    // and stays there until the pointer is well past.
    if (snap_ && !noSnap && current_.info && current_.location != MouseLocation::OUT) {
        QList<double> edges;   // where the moving edges were when the drag began
        if (current_.location == MouseLocation::LEFT) edges = {current_.info->initialStart};
        else if (current_.location == MouseLocation::RIGHT) edges = {current_.info->initialEnd};
        else if (!selected_.isEmpty()) {
            // Only the start: a subtitle's end follows its text, not the picture.
            double first = 1e300;
            for (const SubInfoPtr &s : selected_) first = std::min(first, std::min(s->initialStart, s->initialEnd));
            edges = {first};
        }
        const double px = 1.0 / width();   // logical pixels, as the rest of the UI
        const auto allowed = [&](double f, double edge) { return f - edge >= -leftSnap_ && f - edge <= rightSnap_; };
        if (!std::isnan(stuckKeyframe_) &&
            (std::abs(stuckEdge_ + dt - stuckKeyframe_) > KEYFRAME_RELEASE * px || !allowed(stuckKeyframe_, stuckEdge_)))
            stuckKeyframe_ = std::nan("");
        if (std::isnan(stuckKeyframe_)) {
            double best = 1e300;
            const QList<double> keyframes = keyframeFractions();
            for (const double edge : edges) {
                const double raw = edge + dt;
                for (const double f : keyframes) {
                    const bool near = std::abs(raw - f) <= KEYFRAME_CATCH * px;
                    const bool crossed = !std::isnan(lastRawDelta_) && (edge + lastRawDelta_ - f) * (raw - f) < 0;
                    if ((near || crossed) && allowed(f, edge) && std::abs(raw - f) < best) {
                        best = std::abs(raw - f);
                        stuckKeyframe_ = f;
                        stuckEdge_ = edge;
                    }
                }
            }
            // Jumped so far across it that it would let go at once: pass.
            if (!std::isnan(stuckKeyframe_) && best > KEYFRAME_RELEASE * px) stuckKeyframe_ = std::nan("");
        }
        lastRawDelta_ = dt;
        if (!std::isnan(stuckKeyframe_)) dt = stuckKeyframe_ - stuckEdge_;
    }
    if (current_.location == MouseLocation::IN) {
        for (const SubInfoPtr &inf : selected_) {
            inf->setDeltaStart(dt);
            inf->setDeltaEnd(dt);
        }
    } else if (current_.location == MouseLocation::LEFT && current_.info) {
        // The start never crosses the end, even without snapping.
        dt = std::min(dt, current_.info->initialEnd - current_.info->initialStart);
        current_.info->setDeltaStart(dt);
    } else if (current_.location == MouseLocation::RIGHT && current_.info) {
        dt = std::max(dt, current_.info->initialStart - current_.info->initialEnd);
        current_.info->setDeltaEnd(dt);
    }
    calcOverlaps();
    repaintAll();
    preview_->updateSelectedTime();
}

void Timeline::mousePressEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton) return;
    if (panning_ || mouseDown_) {
        QMouseEvent lost(QEvent::MouseMove, e->position(), e->scenePosition(), e->globalPosition(), Qt::NoButton, Qt::NoButton, e->modifiers());
        finishLostPress(&lost);
    }
    dataHasChanged_ = false;
    current_ = findAnyAction(int(e->position().x()), true);
    if (current_.location == MouseLocation::OUT && ruler_) {
        panning_ = true;
        panPressX_ = int(e->position().x());
        ruler_->forwardMousePress(e);
        return;
    }
    mouseDownPixels_ = int(e->position().x());
    mouseDown_ = true;
    view_->setHeld(true);   // the drag is measured on this window
    const bool keepSelection = e->modifiers() & Qt::ControlModifier;
    const bool extend = e->modifiers() & Qt::ShiftModifier;
    if (current_.location == MouseLocation::OUT) {
        if (!keepSelection && !extend && !selected_.isEmpty()) {
            remaining_.append(selected_);
            selected_.clear();
        } else
            return;   // nothing to do
    } else if (extend) {
        // Select every subtitle between the selection and the clicked one.
        Subtitles *subs = parent_->getSubtitles();
        int lo = current_.info->pos, hi = current_.info->pos;
        for (const SubInfoPtr &s : selected_) {
            lo = std::min(lo, s->pos);
            hi = std::max(hi, s->pos);
        }
        for (int row = lo; row <= hi && subs && row < subs->size(); ++row) {
            bool present = false;
            for (const SubInfoPtr &s : selected_) if (s->pos == row) { present = true; break; }
            if (present) continue;
            SubInfoPtr found;
            for (const SubInfoPtr &s : remaining_) if (s->pos == row) { found = s; break; }
            if (found) {
                remaining_.removeOne(found);
                selected_.append(found);
            } else {
                const SubEntryPtr entry = subs->get(row);
                const double vs = view_->getStart(), vd = view_->getDuration();
                selected_.append(std::make_shared<SubInfo>(row, (entry->getStartTime().toSeconds() - vs) / vd, (entry->getFinishTime().toSeconds() - vs) / vd));
            }
        }
        current_.isSelected = true;
    } else if (keepSelection) {
        if (current_.isSelected) {
            if (current_.location == MouseLocation::IN) {
                selected_.removeOne(current_.info);
                remaining_.append(current_.info);
            }
        } else {
            selected_.append(current_.info);
            remaining_.removeOne(current_.info);
        }
    } else if (!current_.isSelected) {
        remaining_.append(selected_);
        remaining_.removeOne(current_.info);
        selected_.clear();
        selected_.append(current_.info);
    }

    leftSnap_ = 1;
    rightSnap_ = 1;
    stuckKeyframe_ = stuckEdge_ = lastRawDelta_ = std::nan("");
    if (snap_ && current_.info) {
        const SubInfoPtr &cur = current_.info;
        if (current_.location == MouseLocation::LEFT) {
            rightSnap_ = cur->endPercent - cur->startPercent;
            leftSnap_ = std::min(leftSnap_, cur->startPercent);
            for (const SubInfoPtr &o : others(cur)) {
                const double d = cur->startPercent - o->endPercent;
                if (d >= 0 && d < leftSnap_) leftSnap_ = d;
            }
        } else if (current_.location == MouseLocation::RIGHT) {
            leftSnap_ = cur->endPercent - cur->startPercent;
            rightSnap_ = std::min(rightSnap_, 1 - cur->endPercent);
            for (const SubInfoPtr &o : others(cur)) {
                const double d = o->startPercent - cur->endPercent;
                if (d >= 0 && d < rightSnap_) rightSnap_ = d;
            }
        } else if (current_.location == MouseLocation::IN) {
            for (const SubInfoPtr &sel : selected_) {
                leftSnap_ = std::min(leftSnap_, sel->startPercent);
                rightSnap_ = std::min(rightSnap_, 1 - sel->endPercent);
                for (const SubInfoPtr &o : remaining_) {
                    const double l = sel->startPercent - o->endPercent;
                    if (l >= 0 && l < leftSnap_) leftSnap_ = l;
                    const double r = o->startPercent - sel->endPercent;
                    if (r >= 0 && r < rightSnap_) rightSnap_ = r;
                }
            }
        }
    }
    calcOverlaps();
    repaintAll();
}

void Timeline::mouseReleaseEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton) return;
    if (panning_) {
        panning_ = false;
        ruler_->forwardMouseRelease(e);
        findAnyAction(int(e->position().x()), false);
        const bool click = std::abs(int(e->position().x()) - panPressX_) < QApplication::startDragDistance();
        if (click && !(e->modifiers() & (Qt::ControlModifier | Qt::ShiftModifier)) && !selected_.isEmpty()) {
            remaining_.append(selected_);
            selected_.clear();
            calcOverlaps();
            repaintAll();
            parent_->setSelectedSub(QList<int>{}, true);   // {} alone picks the int overload: row 0
            preview_->updateSelectedTime();   // no row shows it: the window shows nothing selected
        }
        return;
    }
    findAnyAction(int(e->position().x()), false);
    mouseDownPixels_ = -1;
    leftSnap_ = rightSnap_ = -1;
    mouseDown_ = false;
    view_->setHeld(false);   // the reselection below places the view
    QList<int> sel;
    for (const SubInfoPtr &s : selected_) sel.append(s->pos);
    if (dataHasChanged_ && !selected_.isEmpty() && current_.location != MouseLocation::OUT) {
        Subtitles *subs = parent_->getSubtitles();
        const double offset = getOffsetTime();
        parent_->getUndoList()->addUndo(*subs, __("Subtitle time changes"));
        for (const SubInfoPtr &info : selected_) {
            const SubEntryPtr entry = subs->get(info->pos);
            entry->setStartTime(Time(view_->getStart() + view_->getDuration() * info->startPercent + offset));
            entry->setFinishTime(Time(view_->getStart() + view_->getDuration() * info->endPercent + offset));
        }
        for (int pos : sel) parent_->rowHasChanged(pos, false);
        // The player must know the new times before the reselection seeks.
        preview_->reloadSubtitlesNow();
    }
    dataHasChanged_ = false;
    parent_->setSelectedSub(sel, true);
    if (sel.isEmpty()) preview_->updateSelectedTime();   // no row shows it: the window shows nothing selected
}

void Timeline::wheelEvent(QWheelEvent *e) {
    // Not under a drag: its fractions would be applied to the zoomed window.
    if (mouseDown_) {
        e->accept();
        return;
    }
    const int notches = -e->angleDelta().y() / 120;
    if (notches != 0) preview_->zoomBy(notches);
    e->accept();
}

double Timeline::getOffsetTime() const {
    double min = 1e300;
    for (const SubInfoPtr &s : selected_) min = std::min(min, s->startPercent);
    if (selected_.isEmpty()) return 0;
    const double t = view_->getStart() + view_->getDuration() * min;
    return t < 0 ? -t : 0;
}

void Timeline::selectionHasChanged(const QList<int> *rows) {
    QList<int> ids;
    if (rows)
        ids = *rows;
    else
        for (const SubInfoPtr &s : selected_) ids.append(s->pos);
    selected_.clear();
    Subtitles *subs = parent_->getSubtitles();
    if (!subs) return;
    const double vs = view_->getStart(), vd = view_->getDuration();
    for (int row : ids) {
        if (row < 0 || row >= subs->size()) continue;
        const SubEntryPtr e = subs->get(row);
        selected_.append(std::make_shared<SubInfo>(row, (e->getStartTime().toSeconds() - vs) / vd, (e->getFinishTime().toSeconds() - vs) / vd));
        for (int i = remaining_.size() - 1; i >= 0; --i)
            if (remaining_[i]->pos == row) remaining_.removeAt(i);
    }
}

void Timeline::windowHasChanged(const QList<int> *rows) {
    if (mouseDown_) return;   // never under a drag (its SubInfos carry the deltas); the release reselects
    remaining_.clear();
    selectionHasChanged(rows);
    Subtitles *subs = parent_->getSubtitles();
    if (subs) {
        const double vs = view_->getStart(), vd = view_->getDuration(), ve = vs + vd;
        for (int i = 0; i < subs->size(); ++i) {
            const SubEntryPtr e = subs->get(i);
            const double s = e->getStartTime().toSeconds(), f = e->getFinishTime().toSeconds();
            if (s < ve && f > vs) {
                bool isSel = false;
                for (const SubInfoPtr &si : selected_) if (si->pos == i) { isSel = true; break; }
                if (!isSel) remaining_.append(std::make_shared<SubInfo>(i, (s - vs) / vd, (f - vs) / vd));
            }
        }
    }
    calcOverlaps();
    update();
}

Subtitles *Timeline::parentWindowSubtitles() const { return parent_->getSubtitles(); }

double Timeline::getSelectionStart() const {
    if (selected_.isEmpty()) return view_->getStart();
    return view_->getStart() + view_->getDuration() * selected_.first()->startPercent;
}

double Timeline::getSelectionEnd() const {
    if (selected_.isEmpty()) return view_->getStart();
    return view_->getStart() + view_->getDuration() * selected_.last()->endPercent;
}

void Timeline::calcOverlaps() {
    overlaps_.clear();
    auto check = [this](const SubInfoPtr &a, const SubInfoPtr &b) {
        if (a->startPercent < b->endPercent && a->endPercent > b->startPercent)
            overlaps_.append(std::make_shared<SubInfo>(-1, std::max(a->startPercent, b->startPercent), std::min(a->endPercent, b->endPercent)));
    };
    for (int i = 0; i < remaining_.size(); ++i) {
        for (int j = i + 1; j < remaining_.size(); ++j) check(remaining_[i], remaining_[j]);
        for (const SubInfoPtr &s : selected_) check(remaining_[i], s);
    }
    for (int i = 0; i < selected_.size(); ++i)
        for (int j = i + 1; j < selected_.size(); ++j) check(selected_[i], selected_[j]);
}

QList<double> Timeline::keyframeFractions() const {
    QList<double> out;
    const AppMediaFile *m = preview_ ? preview_->mediaFile() : nullptr;
    const double start = view_->getStart(), duration = view_->getDuration();
    if (!m || duration <= 0) return out;
    for (const double t : m->keyframes(start, start + duration)) out.append((t - start) / duration);
    return out;
}

void Timeline::paintEvent(QPaintEvent *) {
    QPainter p(this);
    const double h = height();
    const PixelMap map(this);
    p.fillRect(rect(), BackColor);
    for (const double f : keyframeFractions()) p.fillRect(QRectF(map.x(f), 0, map.onePixel(), h), QColor(255, 255, 255, 90));
    for (const SubInfoPtr &s : remaining_)
        fill3D(p, map.span(s->startPercent, s->endPercent, h), SubColor, true, map.onePixel());
    for (const SubInfoPtr &s : selected_) {
        double a = s->startPercent, b = s->endPercent;
        if (a > b) std::swap(a, b);
        fill3D(p, map.span(a, b, h), SelectColor, false, map.onePixel());
    }
    for (const SubInfoPtr &s : overlaps_)
        p.fillRect(map.span(s->startPercent, s->endPercent, h), OverlapColor);
    if (playhead_ >= 0 && view_->getDuration() > 0)
        p.fillRect(QRectF(map.x((playhead_ - view_->getStart()) / view_->getDuration()), 0, map.onePixel(), h), PlayheadColor);
}

// ---- Ruler -----------------------------------------------------------------------------------

namespace {
// The steps of the ruler, in seconds: between labels, between the middle
// ticks and between the small ones. Each divides the one before it.
struct TickStep { double label, mid, small; };
const TickStep TICK_STEPS[] = {
    {0.1, 0.05, 0.01}, {0.2, 0.1, 0.02}, {0.5, 0.1, 0.05}, {1, 0.5, 0.1}, {2, 1, 0.2}, {5, 1, 0.5},
    {10, 5, 1}, {15, 5, 1}, {30, 10, 5}, {60, 30, 10}, {120, 60, 10}, {300, 60, 30}, {600, 300, 60},
    {900, 300, 60}, {1800, 600, 300}, {3600, 1800, 600}, {7200, 3600, 600}, {21600, 3600, 1800}};

// As the time beside the seek bar: hours only in a video that has them,
// tenths only when the labels are closer than a second.
QString rulerLabel(double t, bool hours, bool tenths) {
    const qint64 d = std::llround(t * 10);   // tenths of a second
    const qint64 s = d / 10;
    QString out = hours ? QStringLiteral("%1:%2:%3").arg(s / 3600).arg(s / 60 % 60, 2, 10, QLatin1Char('0')).arg(s % 60, 2, 10, QLatin1Char('0'))
                        : QStringLiteral("%1:%2").arg(s / 60).arg(s % 60, 2, 10, QLatin1Char('0'));
    if (tenths) out += QLatin1Char('.') + QString::number(d % 10);
    return out;
}
}  // namespace

Ruler::Ruler(ViewWindow *view, QWidget *parent) : QWidget(parent), view_(view), height_(30) {
    setFixedHeight(height_);
    setCursor(Qt::OpenHandCursor);   // it can be dragged to pan the view
    setMouseTracking(true);          // the handle lights up under the pointer
    inertia_ = new QTimer(this);
    inertia_->setInterval(16);
    connect(inertia_, &QTimer::timeout, this, &Ruler::inertiaStep);
    clock_.start();
}

namespace {
constexpr qint64 VELOCITY_WINDOW_MS = 100;   // the drag's last moments give the throw speed
constexpr double FRICTION = 6.0;             // velocity × e^(−FRICTION·t): stops in well under a second
constexpr double MIN_SPEED_PX = 20;          // px/s: slower than this is a stop, not a throw
}  // namespace

void Ruler::inertiaStep() {
    const qint64 now = clock_.elapsed();
    const double dt = (now - lastStep_) / 1000.0;
    lastStep_ = now;
    velocity_ *= std::exp(-FRICTION * dt);
    const double pxPerSecond = std::abs(velocity_) * width() / view_->getDuration();
    const double before = view_->getStart();
    emit panRequested(before + velocity_ * dt);
    // Slow enough, or held by an end of the video: done.
    if (pxPerSecond < MIN_SPEED_PX || view_->getStart() == before) inertia_->stop();
}

void Ruler::setPlayhead(double seconds) {
    if (playhead_ == seconds) return;
    playhead_ = seconds;
    if (underMouse() && !held_ && pressX_ < 0) hover(mapFromGlobal(QCursor::pos()).x());   // it goes by itself while playing
    update();
}

bool Ruler::onHandle(double x) const {
    if (playhead_ < 0 || width() <= 0 || view_->getDuration() <= 0) return false;
    const double f = (playhead_ - view_->getStart()) / view_->getDuration();
    return f >= 0 && f <= 1 && std::abs(x - f * width()) <= HANDLE_GRAB;
}

void Ruler::hover(double x) {
    const bool on = onHandle(x);
    setCursor(on ? Qt::SizeHorCursor : Qt::OpenHandCursor);
    if (on == hovered_) return;
    hovered_ = on;
    update();
}

void Ruler::leaveEvent(QEvent *e) {
    if (hovered_ && !held_) hover(-1e9);
    QWidget::leaveEvent(e);
}

// No release comes to a hidden widget.
void Ruler::hideEvent(QHideEvent *e) {
    releaseHandle();
    QWidget::hideEvent(e);
}

void Ruler::releaseHandle() {
    held_ = false;
    if (std::exchange(moving_, false)) emit playheadReleased();
    update();
}

void Ruler::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton && onHandle(e->position().x())) {
        inertia_->stop();
        held_ = true;
        pressX0_ = e->position().x();
        grip_ = pressX0_ - (playhead_ - view_->getStart()) / view_->getDuration() * width();
        return;
    }
    pressPan(e, true);
}

// Grab the time and drag it: dragging right shows earlier times.
void Ruler::pressPan(QMouseEvent *e, bool own) {
    if (e->button() != Qt::LeftButton) return;
    clickPending_ = own && !inertia_->isActive();   // a touch that stops a throw is not a click
    inertia_->stop();   // a touch stops a throw
    pressX_ = e->position().x();
    pressStart_ = view_->getStart();
    samples_ = {{clock_.elapsed(), pressX_}};
    setCursor(Qt::ClosedHandCursor);
}

// Short of the end: the video stands on the next frame, still in view.
double Ruler::handleClamp(double t) const {
    const double start = view_->getStart(), duration = view_->getDuration();
    return std::clamp(t, start, start + duration - std::max(0.05, duration / std::max(1, width())));
}

void Ruler::mouseMoveEvent(QMouseEvent *e) {
    if (held_) {
        if (!moving_ && std::abs(e->position().x() - pressX0_) < 2) return;   // a click on it moves nothing
        moving_ = true;
        const double start = view_->getStart(), duration = view_->getDuration();
        const double t = start + (e->position().x() - grip_) * duration / std::max(1, width());
        handleTime_ = handleClamp(t);
        emit playheadMoved(handleTime_);
        return;
    }
    if (pressX_ < 0) hover(e->position().x());
    if (pressX_ < 0 || width() <= 0) return;
    if (std::abs(e->position().x() - pressX_) >= QApplication::startDragDistance()) clickPending_ = false;
    const qint64 now = clock_.elapsed();
    samples_.append({now, e->position().x()});
    while (samples_.size() > 2 && now - samples_.first().first > VELOCITY_WINDOW_MS) samples_.removeFirst();
    emit panRequested(pressStart_ - (e->position().x() - pressX_) * view_->getDuration() / width());
}

void Ruler::mouseReleaseEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton) return;
    if (held_) {
        releaseHandle();
        hover(e->position().x());
        return;
    }
    if (pressX_ < 0) return;
    // The throw: the pointer's speed over the drag's last moments (none when
    // the hand stopped before letting go).
    const qint64 now = clock_.elapsed();
    samples_.append({now, e->position().x()});
    while (samples_.size() > 2 && now - samples_.first().first > VELOCITY_WINDOW_MS) samples_.removeFirst();
    const double span = (samples_.last().first - samples_.first().first) / 1000.0;
    const double pxPerSecond = span > 0 ? (samples_.last().second - samples_.first().second) / span : 0;
    const bool fresh = now - samples_.first().first <= VELOCITY_WINDOW_MS * 2;
    pressX_ = -1;
    samples_.clear();
    setCursor(Qt::OpenHandCursor);
    if (std::exchange(clickPending_, false) && view_->getDuration() > 0 && width() > 0) {
        // A click: the playhead goes there, as if the handle were dragged there.
        emit playheadMoved(handleClamp(view_->getStart() + e->position().x() * view_->getDuration() / width()));
        emit playheadReleased();
        hover(e->position().x());
        return;
    }
    if (fresh && std::abs(pxPerSecond) >= MIN_SPEED_PX && width() > 0) {
        velocity_ = -pxPerSecond * view_->getDuration() / width();   // dragging right shows earlier times
        lastStep_ = now;
        inertia_->start();
    }
}

void Ruler::paintEvent(QPaintEvent *) {
    QPainter p(this);
    // Themed: a light ruler on a light palette, a dark one on a dark palette.
    const bool dark = Theme::isDark();
    const QColor back = dark ? QColor(0x4A, 0x4A, 0x4A) : QColor(Qt::lightGray);
    const QColor ink = dark ? QColor(0xD8, 0xD8, 0xD8) : QColor(64, 64, 64);
    p.fillRect(rect(), back);
    const int w = width(), h = height();
    if (w <= 0) return;
    const double perPixel = view_->getDuration() / w;
    const bool hours = std::max(view_->getVideoDuration(), view_->getStart() + view_->getDuration()) >= 3600;
    // The first step whose labels have room between them.
    const double room = (p.fontMetrics().horizontalAdvance(rulerLabel(0, hours, true)) + 16) * perPixel;
    const TickStep *step = std::begin(TICK_STEPS);
    while (step + 1 != std::end(TICK_STEPS) && step->label < room) ++step;
    const double minor = step->small >= 4 * perPixel ? step->small : step->mid;   // a tick at least 4 px apart
    const long perLabel = std::lround(step->label / minor), perMid = std::lround(step->mid / minor);
    const double first = std::floor(view_->getStart() / minor) * minor;
    const double last = std::ceil((view_->getStart() + view_->getDuration()) / minor) * minor;
    long current = std::lround(first / minor);
    const PixelMap map(this);
    // The labels sit below the ticks, a few pixels right of their tick, so
    // neither the tick nor the playhead runs through their first character.
    const QFontMetrics fm = p.fontMetrics();
    const double labelTop = h - fm.height();
    const double gap = 3;
    struct Label { double x; QString text; };
    QList<Label> labels;
    for (double t = first; t <= last + minor / 2; t += minor, ++current) {
        const double x = map.x((t - view_->getStart()) / view_->getDuration());
        const auto line = [&](double len) { p.fillRect(QRectF(x, 0, map.onePixel(), len), ink); };
        if (current % perLabel == 0) {
            line(h);
            if (t > -minor / 2) labels.append({x + map.onePixel() + gap, rulerLabel(std::max(0.0, t), hours, step->label < 1)});
        } else if (current % perMid == 0)
            line(std::min(h / 2.0, labelTop));
        else
            line(std::min(h / 4.0, labelTop));
    }
    const double f = playhead_ < 0 ? -1 : (playhead_ - view_->getStart()) / view_->getDuration();
    const bool showHead = f >= 0 && f <= 1;
    const double x = showHead ? map.x(f) : 0;
    if (showHead) p.fillRect(QRectF(x, 0, map.onePixel(), h), Timeline::PlayheadColor);
    // Each label on a patch of the ruler's colour: the playhead passes behind it.
    p.setPen(ink);
    for (const Label &l : labels) {
        const QRectF box(l.x - 1, labelTop, fm.horizontalAdvance(l.text) + 2, fm.height());
        p.fillRect(box, back);
        p.drawText(QPointF(l.x, h - fm.descent()), l.text);
    }
    if (!showHead) return;
    const double mid = x + map.onePixel() / 2, half = HANDLE_WIDTH / 2;
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Timeline::PlayheadColor.darker(170));
    p.setBrush(hovered_ || held_ ? Timeline::PlayheadColor.lighter(135) : Timeline::PlayheadColor);
    p.drawPolygon(QPolygonF{{mid - half, 0.5}, {mid + half, 0.5}, {mid + half, 5.5}, {mid, HANDLE_HEIGHT}, {mid - half, 5.5}});
}
