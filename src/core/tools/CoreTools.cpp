/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "core/tools/CoreTools.h"

#include <QFileInfo>
#include <algorithm>
#include <cmath>

#include "core/i18n/I18N.h"
#include "core/os/Debug.h"
#include "core/os/FileCommunicator.h"
#include "core/tools/ToolHelp.h"
#include "core/util/JavaCompat.h"

// ---- ShiftTime ----------------------------------------------------------------

ShiftTime::ShiftTime() : OneByOneTool(true, ToolMenu{__("Shift time"), QStringLiteral("TSH"), ToolLocation::TIMETOOL}) {}
QString ShiftTime::getToolTitle() const { return __("Shift time by absolute value"); }
QString ShiftTime::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::shift); }

bool ShiftTime::setValues(const TimeSync &first, const TimeSync &) {
    if (std::abs(first.timediff) < 0.001)
        return false;
    shift_ = first.timediff;
    return true;
}

void ShiftTime::affect(SubEntry &sub) {
    sub.getStartTime().addTime(shift_);
    sub.getFinishTime().addTime(shift_);
}

QString ShiftTime::applyToolSpecificArguments(const QMap<QString, QString> &args) {
    const double found = parseDoubleParameter(args, QStringLiteral("delta"));
    if (std::isnan(found))
        return QStringLiteral("Delta is missing");
    shift_ = found;
    return QString();
}

// ---- RecodeTime ---------------------------------------------------------------

RecodeTime::RecodeTime() : OneByOneTool(true, ToolMenu{__("Recode"), QStringLiteral("TCO"), ToolLocation::TIMETOOL}) {}
QString RecodeTime::getToolTitle() const { return __("Recode time"); }
QString RecodeTime::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::recode); }

bool RecodeTime::setValues(const TimeSync &first, const TimeSync &second, double &centerOut, double &factorOut) {
    const TimeSync &t1 = first.smallerThan(second) ? first : second;
    const TimeSync &t2 = first.smallerThan(second) ? second : first;
    const double c = (t2.timediff * t1.timepos - t1.timediff * t2.timepos) / (t2.timediff - t1.timediff);
    if (std::isinf(c) || std::isnan(c))
        return false;
    const double f = (t1.timepos - t2.timepos + t1.timediff - t2.timediff) / (t1.timepos - t2.timepos);
    if (std::isinf(f) || std::isnan(f))
        return false;
    centerOut = c;
    factorOut = f;
    return true;
}

void RecodeTime::affect(SubEntry &sub) {
    sub.getStartTime().recodeTime(center_, factor_);
    sub.getFinishTime().recodeTime(center_, factor_);
}

QString RecodeTime::applyToolSpecificArguments(const QMap<QString, QString> &args) {
    const double fromfps = parseDoubleParameter(args, QStringLiteral("fromfps"));
    const double tofps = parseDoubleParameter(args, QStringLiteral("tofps"));
    if (std::isnan(fromfps) || std::isnan(tofps)) {
        center_ = parseDoubleParameter(args, QStringLiteral("center"));
        factor_ = parseDoubleParameter(args, QStringLiteral("factor"));
        if (std::isnan(center_) || std::isnan(factor_))
            return QStringLiteral("Invalid recode parameters");
    } else {
        if (tofps == 0)
            return QStringLiteral("Invalid recode parameters");
        center_ = 0;
        factor_ = fromfps / tofps;
    }
    return QString();
}

// ---- Synchronize --------------------------------------------------------------

Synchronize::Synchronize() : OneByOneTool(true, ToolMenu{__("Synchronize"), QStringLiteral("TSY"), ToolLocation::FILETOOL}) {}
QString Synchronize::getToolTitle() const { return __("Synchronize"); }
QString Synchronize::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::sync); }

bool Synchronize::affect(QList<SubEntryPtr> &list) {
    if (offset_ < 0)  // walk backwards so earlier copies do not disturb later ones
        std::reverse(list.begin(), list.end());
    return OneByOneTool::affect(list);
}

void Synchronize::affect(SubEntry &sub) {
    if (!model_ || !target_)
        return;
    int idx = -1;
    for (int i = 0; i < target_->size(); ++i)
        if (target_->get(i).get() == &sub) { idx = i; break; }
    const int modid = idx + offset_;
    if (idx < 0 || modid < 0 || modid >= model_->size())
        return;
    const SubEntryPtr from = model_->elementAt(modid);
    if (copytime_) {
        sub.setStartTime(from->getStartTime());
        sub.setFinishTime(from->getFinishTime());
    }
    if (copytext_)
        sub.setTextWithFormatting(*from);
}

QString Synchronize::applyToolSpecificArguments(const QMap<QString, QString> &args) {
    if (!args.contains(QStringLiteral("sourcesub")))
        return QStringLiteral("Missing source subtitle file");
    QString error;
    model_ = CommandLineContext::resolve(args.value(QStringLiteral("sourcesub")), error);
    if (!model_)
        return QStringLiteral("Unable to locate sourcesub %1: %2").arg(args.value(QStringLiteral("sourcesub")), error);
    target_ = CommandLineContext::getSubtitles(QString());
    // Defaults follow the dialog: timing on, text off.
    // An unreadable value is false (Java Boolean.TRUE.equals); only a missing one defaults to true.
    copytime_ = args.contains(QStringLiteral("timestamp")) ? parseBooleanParameter(args, QStringLiteral("timestamp")).value_or(false) : true;
    copytext_ = parseBooleanParameter(args, QStringLiteral("text")).value_or(false);
    offset_ = 0;
    try { offset_ = parseIntParameter(args, QStringLiteral("offset")); } catch (const FilterException &) {}
    return QString();
}

// ---- Fixer --------------------------------------------------------------------

Fixer::Fixer() : OneByOneTool(false, ToolMenu{__("Time fix"), QStringLiteral("TFI"), ToolLocation::TIMETOOL}) {}
QString Fixer::getToolTitle() const { return __("Fix time inconsistencies"); }
QString Fixer::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::fix); }

bool Fixer::affect(QList<SubEntryPtr> &list) {
    pushTime_ = 0;
    walls_.clear();
    origStart_.clear();
    for (const SubEntryPtr &e : std::as_const(list)) origStart_.insert(e.get(), e->getStartTime().toSeconds());
    if (subtitles_) {
        QSet<const SubEntry *> affected;
        for (const SubEntryPtr &e : std::as_const(list)) affected.insert(e.get());
        for (int i = 0; i + 1 < subtitles_->size(); ++i) {
            const SubEntryPtr &e = subtitles_->get(i), &after = subtitles_->get(i + 1);
            if (affected.contains(e.get()) && !affected.contains(after.get()))
                walls_.insert(e.get(), after->getStartTime().toSeconds());
        }
    }
    const bool done = OneByOneTool::affect(list);
    if (fix_)
        for (int i = 0; i < list.size(); ++i)
            if (const auto wall = walls_.constFind(list.at(i).get()); wall != walls_.cend())
                fitBeforeWall(list, i, *wall);
    walls_.clear();
    origStart_.clear();
    return done;
}

double Fixer::explicitMinDuration(const SubEntry &sub) const {
    if (minAbs_ >= 0) return minAbs_;
    if (fastCps_ > 0) return sub.getMetrics().length / fastCps_;
    return 0;
}

// A wall is the start of a subtitle that is not affected, right after an
// affected one: it does not move, so no affected subtitle may end after it
// (less the gap). When one does, the block of affected subtitles before the
// wall that holds it is fitted between the block's start and the wall. The
// block reaches back over every subtitle that overlaps or touches it (a pushed
// chain shrinks as a whole), and over more of them while their minimum
// durations do not fit. Durations shrink toward their minimum first, in
// proportion to what each has above it; below that every duration shrinks in
// proportion, and when even the gaps do not fit, they go too. Every subtitle
// keeps at least a millisecond (times are kept in milliseconds) and its place
// in the order.
void Fixer::fitBeforeWall(QList<SubEntryPtr> &list, int last, double wall) {
    constexpr double EPS = 0.0005, LEAST = 0.001;
    auto start = [&](int i) { return list.at(i)->getStartTime().toSeconds(); };
    auto finish = [&](int i) { return list.at(i)->getFinishTime().toSeconds(); };
    // The run of affected subtitles this wall closes: back to the previous wall.
    int runStart = last;
    while (runStart > 0 && !walls_.contains(list.at(runStart - 1).get())) --runStart;
    double hi = wall - gap_;
    int needed = -1;   // the earliest subtitle that ends after the wall or has no duration
    for (int i = runStart; i <= last; ++i)
        if (finish(i) > hi + EPS || finish(i) - start(i) < LEAST - EPS) { needed = i; break; }
    if (needed < 0) return;

    QList<double> dur, mins;   // of the block, first to last
    double sumDur = 0, sumMin = 0, lo = 0;
    int first = last + 1;
    auto include = [&]() {
        --first;
        const double d = std::max(LEAST, finish(first) - start(first));
        const double m = std::clamp(explicitMinDuration(*list.at(first)), LEAST, d);
        dur.prepend(d);
        mins.prepend(m);
        sumDur += d;
        sumMin += m;
        lo = first == last ? start(first) : std::min(lo, start(first));
    };
    include();
    while (first > runStart) {
        const int n = last - first + 1;
        const double before = finish(first - 1) + gap_;
        // Taken in: what ends after the wall, what overlaps or touches the
        // block, and what stands where the block needs room for its minimums.
        if (first > needed || before > lo - EPS || hi - before - (n - 1) * gap_ < sumMin)
            include();
        else
            break;
    }
    const int n = last - first + 1;
    // The end of the subtitle before the block, wherever it is in the file.
    double floor = 0;
    bool hasBefore = false;
    if (subtitles_) {
        for (int i = 1; i < subtitles_->size(); ++i)
            if (subtitles_->get(i).get() == list.at(first).get()) {
                floor = subtitles_->get(i - 1)->getFinishTime().toSeconds();
                hasBefore = true;
                break;
            }
    }
    // Like the first subtitle of the tool, the first of the file never moves
    // toward the empty time before it.
    const double lowest = hasBefore ? floor + gap_ : lo;
    // The block goes back toward where its first subtitle started before a
    // push, as far as its durations need; further, down to the subtitle
    // before it, only as far as its minimums need.
    const double wanted = hi - (n - 1) * gap_ - sumDur, required = hi - (n - 1) * gap_ - sumMin;
    if (wanted < lo) lo = std::min(lo, std::max({wanted, lowest, origStart_.value(list.at(first).get(), lo)}));
    if (required < lo) lo = std::min(lo, std::max(required, lowest));
    double gap = gap_;
    constexpr double TINY = 1e-9;   // rounding of the sums above
    if (hi - lo < n * LEAST - TINY) {
        // No room even without the subtitles: the gaps give way, the one at
        // the wall and the one before the block included.
        hi = wall;
        lo = std::min(lo, std::max(hasBefore ? floor : lo, hi - n * LEAST));
    }
    double room = hi - lo - (n - 1) * gap;
    if (room < n * LEAST - TINY) {
        gap = 0;
        room = hi - lo;
    }
    if (room < n * LEAST - TINY) return;   // the wall stands before the end of the subtitle before the block
    if (room < sumDur)
        for (int i = 0; i < n; ++i)
            dur[i] = room >= sumMin ? mins[i] + (dur[i] - mins[i]) * (room - sumMin) / (sumDur - sumMin)
                                    : LEAST + dur[i] * (room - n * LEAST) / sumDur;
    double t = lo;
    for (int i = 0; i < n; ++i) {
        const SubEntryPtr &sub = list.at(first + i);
        sub->getStartTime().setTime(t);
        sub->getFinishTime().setTime(t + dur[i]);
        t += dur[i] + gap;
    }
}

void Fixer::affect(SubEntry &sub) {
    sub.getStartTime().addTime(pushTime_);
    sub.getFinishTime().addTime(pushTime_);
    const double curstart = sub.getStartTime().toSeconds();
    double curdur = sub.getFinishTime().toSeconds() - curstart;
    // Characters counted as the quality check counts them for its CPS rule.
    const int charcount = sub.getMetrics().length;
    double mindur = -1, maxdur = -1;
    if (minAbs_ >= 0) mindur = minAbs_;
    else if (fastCps_ > 0) mindur = charcount / fastCps_;
    if (maxAbs_ >= 0) maxdur = maxAbs_;
    else if (slowCps_ > 0) maxdur = charcount / slowCps_;
    if (mindur < 0 && maxdur < 0)
        mindur = maxdur = curdur;
    else if (mindur < 0)
        mindur = curdur > maxdur ? maxdur : curdur;
    else if (maxdur < 0)
        maxdur = curdur < mindur ? mindur : curdur;
    if (curdur > maxdur) curdur = maxdur;
    if (curdur < mindur) curdur = mindur;
    if (!fix_) {
        sub.getFinishTime().setTime(curstart + curdur);
        return;
    }
    const SubEntryPtr next = getNextEntry();
    const SubEntryPtr prev = getPreviousEntry();
    const auto wall = walls_.constFind(&sub);
    double upperlimit = next ? next->getStartTime().toSeconds() : Time::MAX_TIME;
    if (wall != walls_.cend()) upperlimit = std::min(upperlimit, *wall);
    // The first subtitle has no neighbour before it: its own start is its lower
    // limit, so it never moves toward the empty time before it.
    const double lowerlimit = prev ? prev->getFinishTime().toSeconds() : std::min(curstart, upperlimit);
    switch (pushmodel_) {
        case SHIFT: {
            sub.getFinishTime().setTime(curstart + curdur);
            if (wall != walls_.cend()) {
                // The push stops at a subtitle that is not affected: the block
                // pushed into it is fitted before it afterwards (fitBeforeWall).
                pushTime_ = 0;
                break;
            }
            // The next entry is still at its original start: it receives the
            // push accumulated so far only on its own turn.
            const double dt = curstart + curdur + gap_ - (upperlimit + pushTime_);
            if (dt > 0)
                pushTime_ += dt;
            break;
        }
        case DIVIDE:
            if (prev) {
                const double timesplit = (lowerlimit - curstart + gap_) / 2.0;
                if (timesplit > 0) {
                    constexpr double LEAST = 0.001;   // times are kept in milliseconds
                    const double prevstart = prev->getStartTime().toSeconds();
                    const double curfinish = sub.getFinishTime().toSeconds();
                    if (curstart + timesplit <= curfinish - LEAST && lowerlimit - timesplit >= prevstart + LEAST) {
                        sub.getStartTime().setTime(curstart + timesplit);
                        prev->getFinishTime().setTime(lowerlimit - timesplit);
                    } else if (curfinish - prevstart >= 2 * LEAST) {
                        // The overlap is longer than one of them (one inside the
                        // other): halving it would leave no duration, so the time
                        // both span is shared in proportion to their durations.
                        const double prevdur = std::max(LEAST, lowerlimit - prevstart);
                        const double curlen = std::max(LEAST, curfinish - curstart);
                        const double gap = curfinish - prevstart - gap_ >= 2 * LEAST ? gap_ : 0;
                        const double avail = curfinish - prevstart - gap;
                        const double split = std::clamp(avail * prevdur / (prevdur + curlen), LEAST, avail - LEAST);
                        prev->getFinishTime().setTime(prevstart + split);
                        sub.getStartTime().setTime(prevstart + split + gap);
                    }
                }
            }
            break;
        default: {
            // A gap only between subtitles, never before the first.
            const double lead = prev ? gap_ : 0;
            const double avail = upperlimit - lowerlimit;
            if (curdur + lead + gap_ <= avail) {
                // Fits: the subtitle with its gaps is shifted inside the limits.
                const double blockstart = curstart - lead;
                const double blockfinish = curstart + curdur + gap_;
                double dt = 0;
                if (blockfinish > upperlimit) dt = upperlimit - blockfinish;
                else if (blockstart < lowerlimit) dt = lowerlimit - blockstart;
                const double newstart = blockstart + dt + lead;
                sub.getStartTime().setTime(newstart);
                sub.getFinishTime().setTime(newstart + curdur);
            } else {
                // Squeezed between its neighbours. The first subtitle has none
                // before it to share room with: it keeps its start.
                const double room = upperlimit - lowerlimit;
                const double gaps = lead + gap_;
                if (mindur >= room) {
                    sub.getStartTime().setTime(lowerlimit);
                    sub.getFinishTime().setTime(lowerlimit + room);
                } else {
                    const double dcur = curdur - mindur;
                    const double factor = (room - mindur) / (dcur + gaps);
                    const double newdur = dcur * factor + mindur;
                    const double newbegin = lowerlimit + lead * factor;
                    sub.getStartTime().setTime(newbegin);
                    sub.getFinishTime().setTime(newbegin + newdur);
                }
            }
        }
    }
}

QString Fixer::applyToolSpecificArguments(const QMap<QString, QString> &args) {
    auto opt = [&](const QString &k) { const double v = parseDoubleParameter(args, k); return std::isnan(v) ? -1 : v; };
    minAbs_ = opt(QStringLiteral("mintime"));
    maxAbs_ = opt(QStringLiteral("maxtime"));
    // maxcps (reading no faster than) bounds the duration from below, mincps
    // (no slower than) from above; an absolute time on the same side wins.
    fastCps_ = opt(QStringLiteral("maxcps"));
    slowCps_ = opt(QStringLiteral("mincps"));
    if (minAbs_ >= 0) fastCps_ = -1;
    if (maxAbs_ >= 0) slowCps_ = -1;
    if (args.contains(QStringLiteral("overlap"))) {
        const QString overlap = args.value(QStringLiteral("overlap"));
        if (overlap == QLatin1String("distribute")) pushmodel_ = DISTRIBUTE;
        else if (overlap == QLatin1String("divide")) pushmodel_ = DIVIDE;
        else if (overlap == QLatin1String("shift")) pushmodel_ = SHIFT;
        else return QStringLiteral("Invalid overlap value: ") + overlap;
        gap_ = parseDoubleParameter(args, QStringLiteral("gap"));
        if (std::isnan(gap_)) gap_ = 0;
        fix_ = true;
    } else {
        fix_ = false;
        gap_ = 0;
    }
    return QString();
}

// ---- Rounder ------------------------------------------------------------------

Rounder::Rounder() : OneByOneTool(true, ToolMenu{__("Round time"), QStringLiteral("TRO"), ToolLocation::TIMETOOL}) {}
QString Rounder::getToolTitle() const { return __("Round timing"); }
QString Rounder::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::round); }

void Rounder::setDecimals(int decimals) {
    precise_ = int(std::pow(10, std::max(0, std::min(3, decimals))));
}

void Rounder::roundTime(Time &t, int precise) {
    const double r = jc::roundJavaL(t.toSeconds() * precise);
    t.setTime(r / precise);
}

void Rounder::affect(SubEntry &sub) {
    roundTime(sub.getStartTime(), precise_);
    roundTime(sub.getFinishTime(), precise_);
}

QString Rounder::applyToolSpecificArguments(const QMap<QString, QString> &args) {
    const int decimals = parseIntParameter(args, QStringLiteral("decimals"));
    if (decimals < 0) return QStringLiteral("Invalid decimals parameter, must be >= 0");
    if (decimals > 3) return QStringLiteral("Invalid decimals parameter, must be <= 3");
    precise_ = int(std::pow(10, decimals));
    return QString();
}

// ---- Marker -------------------------------------------------------------------

Marker::Marker() : OneByOneTool(true, ToolMenu{__("By selection"), QStringLiteral("EMS"), ToolLocation::MARK}) {}
QString Marker::getToolTitle() const { return __("Mark region"); }
QString Marker::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::mark); }

QString Marker::applyToolSpecificArguments(const QMap<QString, QString> &args) {
    mark_ = parseMarkParam(args, QStringLiteral("mark"));
    if (mark_ < 0)
        return QStringLiteral("Invalid mark parameter: ") + args.value(QStringLiteral("mark"));
    return QString();
}

// ---- DelSelection -------------------------------------------------------------

DelSelection::DelSelection() : OneByOneTool(true, ToolMenu{__("By selection"), QStringLiteral("EDS"), ToolLocation::DELETE}) {}
QString DelSelection::getToolTitle() const { return __("Delete selection"); }
QString DelSelection::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::delete_); }

void DelSelection::affect(SubEntry &sub) {
    if (!subtitles_) return;
    for (int i = 0; i < subtitles_->size(); ++i)
        if (subtitles_->get(i).get() == &sub) { subtitles_->remove(i); return; }
}

// ---- Styler -------------------------------------------------------------------

Styler::Styler() : OneByOneTool(true, ToolMenu{__("By selection"), QStringLiteral("ESS"), ToolLocation::STYLE}) {}
QString Styler::getToolTitle() const { return __("Set region style"); }
QString Styler::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::style); }

QString Styler::applyToolSpecificArguments(const QMap<QString, QString> &args) {
    style_ = parseStyleParam(args, CommandLineContext::getSubtitles(QString()), QStringLiteral("style"));
    if (!style_)
        return QStringLiteral("Unable to find style named ") + args.value(QStringLiteral("style"));
    return QString();
}

// ---- JoinEntries --------------------------------------------------------------

JoinEntries::JoinEntries() : TimeBaseTool(true, ToolMenu{__("Join entries"), QStringLiteral("TJE"), ToolLocation::CONTENTTOOL, Qt::Key_Equal, Qt::ControlModifier}) {}
QString JoinEntries::getToolTitle() const { return __("Join entries"); }
QString JoinEntries::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::jointext); }

bool JoinEntries::affect(QList<SubEntryPtr> &list) {
    if (list.isEmpty() || !subtitles_)
        return true;
    const SubEntryPtr first = list.first();
    first->setFinishTime(list.last()->getFinishTime());
    for (int i = 1; i < list.size(); ++i) {
        first->appendWithFormatting(*list.at(i), QStringLiteral("\n"));
        subtitles_->remove(list.at(i));
    }
    return true;
}

// ---- SplitEntries -------------------------------------------------------------

SplitEntries::SplitEntries() : OneByOneTool(true, ToolMenu{__("Split entries"), QStringLiteral("TSE"), ToolLocation::CONTENTTOOL, Qt::Key_Minus, Qt::ControlModifier}) {}
QString SplitEntries::getToolTitle() const { return __("Split entries"); }
QString SplitEntries::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::splittext); }

void SplitEntries::affect(SubEntry &sub) {
    if (!subtitles_) return;
    // The lines (empty ones left out) with where each starts in the text.
    QList<QPair<int, int>> lines;
    int total = 0;
    const QString &text = sub.getText();
    for (int pos = 0; pos <= text.length();) {
        int end = text.indexOf(QLatin1Char('\n'), pos);
        if (end < 0) end = text.length();
        if (end > pos) {
            lines.append({pos, end - pos});
            total += end - pos;
        }
        pos = end + 1;
    }
    if (lines.isEmpty())
        return;  // nothing to split; one line with breaks ("abc\n") is trimmed and shortened, as the Java
    // The duration goes to the lines in proportion to their characters (the
    // line breaks have none); 1 ms between them, the last ends where the entry did.
    const double start = sub.getStartTime().toSeconds();
    const double finish = sub.getFinishTime().toSeconds();
    Subtitles newsubs;
    int done = 0;
    for (int k = 0; k < lines.size(); ++k) {
        const double from = start + (finish - start) * done / total + (k > 0 ? 0.001 : 0);
        done += lines[k].second;
        const double upto = k == lines.size() - 1 ? finish : start + (finish - start) * done / total;
        auto e = std::make_shared<SubEntry>(sub.partWithFormatting(lines[k].first, lines[k].second));
        e->setStartTime(Time(from));
        e->setFinishTime(Time(std::max(from, upto)));
        newsubs.add(e);
    }
    sub.copyRecord(*newsubs.elementAt(0));
    newsubs.remove(0);
    SubEntryPtr self;
    for (const SubEntryPtr &e : subtitles_->entries())
        if (e.get() == &sub) { self = e; break; }
    subtitles_->insertSubs(self, newsubs);
}

// ---- RegExpReplace ------------------------------------------------------------

RegExpReplace::RegExpReplace() : OneByOneTool(false, std::nullopt) {}
QString RegExpReplace::getToolTitle() const { return __("Regular Expression replace"); }
QString RegExpReplace::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::regex); }

bool RegExpReplace::setRules(const QList<QPair<QString, QString>> &rules, QString *error) {
    patterns_.clear();
    replacements_.clear();
    for (const auto &r : rules) {
        QRegularExpression re(r.first);
        if (!re.isValid()) {
            if (error) *error = re.errorString();
            patterns_.clear();
            replacements_.clear();
            return false;
        }
        const QString refError = checkReplacement(re, r.second);
        if (!refError.isNull()) {
            if (error) *error = refError;
            patterns_.clear();
            replacements_.clear();
            return false;
        }
        patterns_.append(re);
        replacements_.append(r.second);
    }
    return true;
}

// The references Java's Matcher refuses (an exception there): a trailing
// "\\" or "$", "$" not followed by a group, a group that does not exist.
QString RegExpReplace::checkReplacement(const QRegularExpression &re, const QString &replacement) {
    const int groups = re.captureCount();
    const QStringList names = re.namedCaptureGroups();
    for (int i = 0; i < replacement.length(); ++i) {
        const QChar c = replacement[i];
        if (c == QLatin1Char('\\')) {
            if (i + 1 >= replacement.length()) return __("character to be escaped is missing");
            ++i;
        } else if (c == QLatin1Char('$')) {
            if (i + 1 >= replacement.length()) return __("Illegal group reference: group index is missing");
            const QChar n = replacement[i + 1];
            if (n == QLatin1Char('{')) {
                const int close = replacement.indexOf(QLatin1Char('}'), i + 2);
                const QString name = close < 0 ? QString() : replacement.mid(i + 2, close - i - 2);
                static const QRegularExpression valid(QStringLiteral("^[A-Za-z][A-Za-z0-9]*$"));
                if (close < 0 || !valid.match(name).hasMatch()) return __("named capturing group is missing trailing '}'");
                if (!names.contains(name)) return __("No group with name {0}", QStringLiteral("{%1}").arg(name));
                i = close;
            } else if (n >= QLatin1Char('0') && n <= QLatin1Char('9')) {
                if (n.digitValue() > groups) return __("No group {0}", n.digitValue());
                ++i;
            } else
                return __("Illegal group reference");
        }
    }
    return QString();
}

// Java Matcher.replaceAll semantics: "$n"/"${name}" insert a group, "\\x"
// inserts x literally; an unknown group inserts nothing.
QString RegExpReplace::replaceAll(const QString &text, const QRegularExpression &re, const QString &replacement) {
    return replaceAll(text, re, replacement, nullptr, nullptr);
}

namespace {
// One piece of a replacement: literal text, or a group (by number, or by
// name when `name` is set; group -1 = nothing to insert).
struct ReplacementPiece {
    QString literal;
    int group = -1;
    QString name;
    bool isGroup = false;
};

QList<ReplacementPiece> parseReplacement(const QRegularExpression &re, const QString &replacement) {
    QList<ReplacementPiece> pieces;
    auto literal = [&](QChar c) {
        if (pieces.isEmpty() || pieces.last().isGroup) pieces.append(ReplacementPiece());
        pieces.last().literal += c;
    };
    const int groups = re.captureCount();
    for (int i = 0; i < replacement.length(); ++i) {
        const QChar c = replacement[i];
        if (c == QLatin1Char('\\') && i + 1 < replacement.length()) {
            literal(replacement[++i]);
        } else if (c == QLatin1Char('$') && i + 1 < replacement.length()) {
            if (replacement[i + 1] == QLatin1Char('{')) {
                const int close = replacement.indexOf(QLatin1Char('}'), i + 2);
                if (close > i + 2) {
                    ReplacementPiece p;
                    p.isGroup = true;
                    p.name = replacement.mid(i + 2, close - i - 2);
                    pieces.append(p);
                    i = close;
                    continue;
                }
                literal(c);
            } else if (replacement[i + 1].isDigit()) {
                // The longest group number the pattern has (Java rule); an
                // unmatched group inserts nothing.
                int j = i + 1, number = replacement[j].digitValue();
                while (j + 1 < replacement.length() && replacement[j + 1].isDigit() && number * 10 + replacement[j + 1].digitValue() <= groups) {
                    ++j;
                    number = number * 10 + replacement[j].digitValue();
                }
                ReplacementPiece p;
                p.isGroup = true;
                p.group = number <= groups ? number : -1;
                pieces.append(p);
                i = j;
            } else
                literal(c);
        } else
            literal(c);
    }
    return pieces;
}
}  // namespace

// `source` receives, for every character of the result, the character of
// `text` whose formatting it takes: itself outside the matches and for text
// copied from a group; literal replacement text takes the formatting of the
// matched text it stands for (between the group copied before it and the one
// after it, in whichever order they were in the text), or, when there is none,
// of the matched character next to it: the one before it, or at the start of
// the match the first one ("x $1" and "$1 x" alike take the group's). Only an
// empty match gives it the character before, as typing there would.
// `positions` maps every position of `text` (0..length) to the result: inside
// a match to where the replacement starts.
QString RegExpReplace::replaceAll(const QString &text, const QRegularExpression &re, const QString &replacement, QList<int> *source, QList<int> *positions) {
    const QList<ReplacementPiece> pieces = parseReplacement(re, replacement);
    QString out;
    int last = 0;
    auto keep = [&](int from, int count) {
        for (int k = 0; k < count; ++k) {
            if (positions) positions->append(out.length());
            if (source) source->append(from + k);
            out += text[from + k];
        }
    };
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        keep(last, m.capturedStart() - last);
        const int matchStart = m.capturedStart(), matchEnd = m.capturedEnd();
        if (positions)
            for (int p = matchStart; p < matchEnd; ++p) positions->append(out.length());
        const auto groupStart = [&](const ReplacementPiece &p) { return p.name.isEmpty() ? (p.group < 0 ? -1 : m.capturedStart(p.group)) : m.capturedStart(p.name); };
        const auto groupLength = [&](const ReplacementPiece &p) { return p.name.isEmpty() ? (p.group < 0 ? 0 : m.capturedLength(p.group)) : m.capturedLength(p.name); };
        int previousStart = matchStart, previousEnd = matchStart;   // the last copied group
        for (int i = 0; i < pieces.size(); ++i) {
            const ReplacementPiece &p = pieces.at(i);
            if (p.isGroup) {
                const int start = groupStart(p);
                if (start < 0) continue;
                const int length = groupLength(p);
                out += text.mid(start, length);
                if (source)
                    for (int k = 0; k < length; ++k) source->append(start + k);
                previousStart = start;
                previousEnd = start + length;
                continue;
            }
            out += p.literal;
            if (!source) continue;
            int nextStart = matchEnd, nextEnd = matchEnd;
            for (int j = i + 1; j < pieces.size(); ++j)
                if (pieces.at(j).isGroup && groupStart(pieces.at(j)) >= 0) {
                    nextStart = groupStart(pieces.at(j));
                    nextEnd = nextStart + groupLength(pieces.at(j));
                    break;
                }
            // The matched text between the two groups, also when they are swapped.
            int from;
            if (previousEnd < nextStart) from = previousEnd;
            else if (nextEnd < previousStart) from = nextEnd;
            else if (previousEnd > matchStart) from = previousEnd - 1;
            else if (matchEnd > matchStart) from = matchStart;
            else from = matchStart - 1;
            if (from < 0) from = 0;
            if (from >= text.length()) from = text.length() - 1;   // -1 for an empty text
            for (int k = 0; k < p.literal.length(); ++k) source->append(from);
        }
        last = matchEnd;
        if (m.capturedLength() == 0 && last < text.length()) {
            keep(last, 1);
            ++last;
        }
    }
    keep(last, text.length() - last);
    if (positions) positions->append(out.length());
    return out;
}

void RegExpReplace::affect(SubEntry &sub) {
    for (int i = 0; i < patterns_.size(); ++i) {
        QList<int> source, positions;
        const QString res = replaceAll(sub.getText(), patterns_[i], replacements_[i], &source, &positions);
        sub.setTextRemapped(res, source, positions);
    }
}

QString RegExpReplace::applyToolSpecificArguments(const QMap<QString, QString> &args) {
    if (!args.contains(QStringLiteral("pattern"))) return QStringLiteral("Missing pattern");
    if (!args.contains(QStringLiteral("replace"))) return QStringLiteral("Missing replacement");
    QString err;
    if (!setRules({{args.value(QStringLiteral("pattern")), args.value(QStringLiteral("replace"))}}, &err))
        return QStringLiteral("Invalid pattern: ") + err;
    return QString();
}

// ---- SubSplit -----------------------------------------------------------------

SubSplit::SubSplit() : Tool(ToolMenu{__("Split file"), QStringLiteral("TSP"), ToolLocation::FILETOOL}) {}
QString SubSplit::getToolTitle() const { return __("Split subtitles in two"); }
QString SubSplit::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::split); }

void SubSplit::split(Subtitles &source, double at, Subtitles &first, Subtitles &second) {
    first = Subtitles(source.getSubFile());
    first.getSubFile().appendToFilename(QStringLiteral("_1"));
    first.getStyleList() = source.getStyleList();
    first.setAttribs(source.getAttribs());
    first.setFormatData(source.getFormatData());
    second = Subtitles(source.getSubFile());
    second.getSubFile().appendToFilename(QStringLiteral("_2"));
    second.getStyleList() = source.getStyleList();
    second.setAttribs(source.getAttribs());
    second.setFormatData(source.getFormatData());
    for (const SubEntryPtr &csub : source.entries()) {
        if (csub->getStartTime().toSeconds() < at)
            first.add(csub);
        else {
            csub->getStartTime().addTime(-at);
            csub->getFinishTime().addTime(-at);
            second.add(csub);
        }
    }
    first.revalidateStyles();
    second.revalidateStyles();
}

QString SubSplit::executeParams(const QMap<QString, QString> &params, bool) {
    double at;
    try { at = parseDoubleParameter(params, QStringLiteral("at")); } catch (const FilterException &e) { return e.message(); }
    if (std::isnan(at))
        return QStringLiteral("Invalid at parameter: ") + params.value(QStringLiteral("at"));
    Subtitles *source = CommandLineContext::getSubtitles(QString());
    if (!source)
        return QStringLiteral("No default subtitle file loaded");
    Subtitles first, second;
    const SubFile keep = source->getSubFile();
    split(*source, at, first, second);
    *source = first;
    source->getSubFile() = keep;   // the CLI keeps editing the same document, no "_1" rename
    if (params.contains(QStringLiteral("target"))) {
        SubFile sf(params.value(QStringLiteral("target")), SubFile::EXTENSION_GIVEN);
        sf.setEncoding(source->getSubFile().getEncoding());
        sf.setFPS(source->getSubFile().getFPS());
        const QString ext = QFileInfo(sf.getSaveFile()).suffix();
        if (SubFormatPtr f = Availabilities::formats().findFromExtension(ext))
            sf.setFormat(f);
        else
            sf.setFormat(source->getSubFile().getFormat());
        const QString err = FileCommunicator::save(second, sf, nullptr);
        if (!err.isNull())
            return err;
    }
    return QString();
}

// ---- SubJoin ------------------------------------------------------------------

SubJoin::SubJoin() : Tool(ToolMenu{__("Join files"), QStringLiteral("TJO"), ToolLocation::FILETOOL}) {}
QString SubJoin::getToolTitle() const { return __("Join two subtitles"); }
QString SubJoin::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::join); }

QString SubJoin::executeParams(const QMap<QString, QString> &params, bool) {
    Subtitles *current = CommandLineContext::getSubtitles(QString());
    if (!current)
        return QStringLiteral("No default subtitle file loaded");
    if (!params.contains(QStringLiteral("append")))
        return QStringLiteral("Unable to locate other subtitle file");
    QString error;
    Subtitles *other = CommandLineContext::resolve(params.value(QStringLiteral("append")), error);
    if (!other)
        return QStringLiteral("Unable to locate other subtitle file: ") + error;
    double dt;
    try { dt = parseDoubleParameter(params, QStringLiteral("gap")); } catch (const FilterException &e) { return e.message(); }
    if (std::isnan(dt)) dt = 0;
    // The help's "begins after the current file ends": its first subtitle is
    // placed `gap` seconds after the last end, whatever time it had.
    const double offset = dt + current->getMaxTime() - other->getMinTime();
    for (const SubEntryPtr &it : other->entries()) {
        auto se = std::make_shared<SubEntry>(*it);
        se->getStartTime().addTime(offset);
        se->getFinishTime().addTime(offset);
        current->add(se);
    }
    current->revalidateStyles();
    return QString();
}

// ---- Reparent -----------------------------------------------------------------

Reparent::Reparent() : Tool(ToolMenu{__("Reparent"), QStringLiteral("TPA"), ToolLocation::FILETOOL}) {}
QString Reparent::getToolTitle() const { return __("Reparent subtitles file"); }

// ---- AddSubtitle --------------------------------------------------------------

QString AddSubtitle::getToolTitle() const { return __("Add subtitle"); }
QString AddSubtitle::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::add); }

QString AddSubtitle::executeParams(const QMap<QString, QString> &params, bool debug) {
    Subtitles *subs = CommandLineContext::getSubtitles(QString());
    if (!subs)
        return QStringLiteral("No subtitles loaded");
    try {
        const double start = parseDoubleParameter(params, QStringLiteral("start"));
        if (std::isnan(start)) return QStringLiteral("Missing start time parameter");
        const double end = parseDoubleParameter(params, QStringLiteral("end"));
        if (std::isnan(end)) return QStringLiteral("Missing end time parameter");
        const QString text = params.value(QStringLiteral("text"));
        if (text.trimmed().isEmpty()) return QStringLiteral("Missing text parameter");
        if (start >= end) return QStringLiteral("Start time must be less than end time");
        if (start < 0) return QStringLiteral("Start time cannot be negative");
        SubStylePtr style;
        if (!params.value(QStringLiteral("style")).trimmed().isEmpty()) {
            style = parseStyleParam(params, subs, QStringLiteral("style"));
            if (!style)
                return QStringLiteral("Style '%1' not found").arg(params.value(QStringLiteral("style")));
        } else if (subs->getStyleList().size())
            style = subs->getStyleList().get(0);
        const int mark = parseMarkParam(params, QStringLiteral("mark"));
        QString processed = text;
        processed.replace(QLatin1String("\\n"), QLatin1String("\n")).replace(QLatin1String("\\t"), QLatin1String("\t")).replace(QLatin1String("\\\\"), QLatin1String("\\"));
        auto entry = std::make_shared<SubEntry>(start, end, processed);
        if (style) entry->setStyle(style);
        if (mark >= 0) entry->setMark(mark);
        subs->addSorted(entry);
        if (debug)
            Debug::debug(QStringLiteral("Added subtitle: %1s-%2s: %3").arg(start).arg(end).arg(processed));
        return QString();
    } catch (const FilterException &e) {
        return e.message();
    }
}

// ---- SortSubtitles ------------------------------------------------------------

QString SortSubtitles::getToolTitle() const { return __("Sort subtitles"); }
QString SortSubtitles::getCommandLineHelp() const { return QString::fromUtf8(ToolHelp::sort); }

QString SortSubtitles::executeParams(const QMap<QString, QString> &params, bool debug) {
    Subtitles *subs = CommandLineContext::getSubtitles(QString());
    if (!subs)
        return QStringLiteral("No subtitles loaded");
    try {
        double startTime = 0.0, endTime = std::numeric_limits<double>::max();
        const double ps = parseDoubleParameter(params, QStringLiteral("start"));
        if (!std::isnan(ps)) startTime = ps;
        const double pe = parseDoubleParameter(params, QStringLiteral("end"));
        if (!std::isnan(pe)) endTime = pe;
        if (startTime < 0) return QStringLiteral("Start time cannot be negative");
        if (endTime <= startTime) return QStringLiteral("End time must be greater than start time");
        if (endTime == std::numeric_limits<double>::max() && subs->size() > 0)
            endTime = subs->getMaxTime();  // the whole document
        const int originalSize = subs->size();
        subs->sort(startTime, endTime);
        if (debug)
            Debug::debug(QStringLiteral("Sorted subtitles in time range %1s-%2s (%3 entries)").arg(startTime).arg(endTime).arg(originalSize));
        return QString();
    } catch (const FilterException &e) {
        return e.message();
    }
}

// ---- registration -------------------------------------------------------------

void registerSpellAndTranslateTools(ToolRegistry &reg);  // tools/SpellTranslateTools.cpp

void registerBuiltinTools(ToolRegistry &reg) {
    // Java CoreTools order (Speller and Translate are registered by their
    // own modules, in the same slots: after Rounder).
    reg.add(std::make_shared<SubSplit>());
    reg.add(std::make_shared<SubJoin>());
    reg.add(std::make_shared<Reparent>());
    reg.add(std::make_shared<Synchronize>());
    reg.add(std::make_shared<ShiftTime>());
    reg.add(std::make_shared<RecodeTime>());
    reg.add(std::make_shared<Fixer>());
    reg.add(std::make_shared<Rounder>());
    registerSpellAndTranslateTools(reg);
    reg.add(std::make_shared<JoinEntries>());
    reg.add(std::make_shared<SplitEntries>());
    reg.add(std::make_shared<DelSelection>());
    reg.add(std::make_shared<Marker>());
    reg.add(std::make_shared<Styler>());
    reg.add(std::make_shared<AddSubtitle>());
    reg.add(std::make_shared<SortSubtitles>());
    reg.add(std::make_shared<RegExpReplace>());
}
