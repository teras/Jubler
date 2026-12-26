/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/media/MediaProbe.h"

#include <QCoreApplication>
#include <QDialog>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QApplication>
#include <QFileInfo>
#include <QHash>
#include <QLabel>
#include <QPointer>
#include <QProgressBar>
#include <QSet>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <QtConcurrent>
#include <mutex>


#include "app/media/LibAv.h"
#include "app/Theme.h"
#include "core/i18n/I18N.h"
#include "core/media/MediaCache.h"
#include "core/media/MediaFile.h"
#include "core/os/Debug.h"

namespace {

QString metadata(const AVDictionary *dict, const char *key) {
    const AVDictionaryEntry *e = av_dict_get(dict, key, nullptr, 0);
    return e ? QString::fromUtf8(e->value) : QString();
}

// The main video stream: the best one that is not cover art.
const AVStream *videoStream(AVFormatContext *ctx) {
    const int best = av_find_best_stream(ctx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (best >= 0 && !(ctx->streams[best]->disposition & AV_DISPOSITION_ATTACHED_PIC))
        return ctx->streams[best];
    for (unsigned i = 0; i < ctx->nb_streams; ++i) {
        const AVStream *st = ctx->streams[i];
        if (st->codecpar->codec_type == AVMEDIA_TYPE_VIDEO && !(st->disposition & AV_DISPOSITION_ATTACHED_PIC))
            return st;
    }
    return nullptr;
}

// Reads the packets of the last seconds of `st` (5, else 30 when no key
// frame is among them) for its last frame and last key frame.
void readVideoEnd(AVFormatContext *ctx, const AVStream *st, MediaInfo &info) {
    if (ctx->duration <= 0) return;
    const int64_t start = ctx->start_time != AV_NOPTS_VALUE ? ctx->start_time : 0;
    const double tb = av_q2d(st->time_base), startS = double(start) / AV_TIME_BASE;
    AVPacket *pkt = av_packet_alloc();
    if (!pkt) return;
    for (const int64_t windowS : {int64_t(5), int64_t(30)}) {
        const int64_t from = start + std::max<int64_t>(0, ctx->duration - windowS * AV_TIME_BASE);
        if (av_seek_frame(ctx, -1, from, AVSEEK_FLAG_BACKWARD) < 0) break;
        int64_t last = AV_NOPTS_VALUE, key = AV_NOPTS_VALUE;
        while (av_read_frame(ctx, pkt) >= 0) {
            const int64_t ts = pkt->pts != AV_NOPTS_VALUE ? pkt->pts : pkt->dts;
            if (pkt->stream_index == st->index && ts != AV_NOPTS_VALUE) {
                if (last == AV_NOPTS_VALUE || ts > last) last = ts;
                if ((pkt->flags & AV_PKT_FLAG_KEY) && (key == AV_NOPTS_VALUE || ts > key)) key = ts;
            }
            av_packet_unref(pkt);
        }
        if (last != AV_NOPTS_VALUE) info.lastFrame = std::max(0.0, last * tb - startS);
        if (key != AV_NOPTS_VALUE) {
            info.lastKeyFrame = std::max(0.0, key * tb - startS);
            break;
        }
    }
    av_packet_free(&pkt);
}

}  // namespace

namespace MediaProbe {

MediaInfo probe(const QString &path, int timeoutMs) {
    MediaInfo info;
    if (path.isEmpty() || !QFileInfo::exists(path)) return info;
    LibAv::Interrupt irq;
    irq.setTimeout(timeoutMs);
    QString err;
    const LibAv::FormatPtr fmt = LibAv::open(path, &irq, &err);
    if (!fmt) {
        Debug::debug(QStringLiteral("Unable to read media information of %1: %2").arg(path, err));
        return info;
    }
    AVFormatContext *ctx = fmt.get();
    info.ok = true;
    if (ctx->duration > 0) info.duration = double(ctx->duration) / AV_TIME_BASE;
    if (const AVStream *st = videoStream(ctx)) {
        info.width = st->codecpar->width;
        info.height = st->codecpar->height;
        info.fps = av_q2d(av_guess_frame_rate(ctx, const_cast<AVStream *>(st), nullptr));
    }
    int subIndex = 0;
    for (unsigned i = 0; i < ctx->nb_streams; ++i) {
        const AVStream *st = ctx->streams[i];
        if (st->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) continue;
        const AVCodecDescriptor *desc = avcodec_descriptor_get(st->codecpar->codec_id);
        SubtitleStreamInfo s;
        s.index = subIndex++;
        s.id = st->index;
        s.language = metadata(st->metadata, "language");
        if (s.language == QLatin1String("und")) s.language.clear();   // ISO 639 "undetermined"
        s.title = metadata(st->metadata, "title");
        s.codecName = QString::fromUtf8(avcodec_get_name(st->codecpar->codec_id));
        s.codecDescription = desc && desc->long_name ? QString::fromUtf8(desc->long_name) : s.codecName;
        s.extractable = desc && (desc->props & AV_CODEC_PROP_TEXT_SUB);
        s.isDefault = st->disposition & AV_DISPOSITION_DEFAULT;
        info.subtitleStreams.append(s);
    }
    int audioIndex = 0;
    for (unsigned i = 0; i < ctx->nb_streams; ++i) {
        const AVStream *st = ctx->streams[i];
        if (st->codecpar->codec_type != AVMEDIA_TYPE_AUDIO) continue;
        AudioStreamInfo a;
        a.index = audioIndex++;
        a.id = st->index;
        a.language = metadata(st->metadata, "language");
        if (a.language == QLatin1String("und")) a.language.clear();
        a.title = metadata(st->metadata, "title");
        a.codecDescription = QString::fromUtf8(avcodec_get_name(st->codecpar->codec_id)).toUpper();
        char layout[64] = {};
        if (st->codecpar->ch_layout.nb_channels > 0 && av_channel_layout_describe(&st->codecpar->ch_layout, layout, sizeof(layout)) > 0)
            a.channels = QString::fromUtf8(layout);
        a.isDefault = st->disposition & AV_DISPOSITION_DEFAULT;
        info.audioStreams.append(a);
    }
    if (ctx->iformat && qstrcmp(ctx->iformat->name, "mpegts") == 0)
        if (const AVStream *st = videoStream(ctx)) readVideoEnd(ctx, st, info);
    return info;
}

namespace {
std::mutex g_mutex;
QSet<VideoFile *> g_pending;   // probes still running
}  // namespace

void start(const std::shared_ptr<VideoFile> &video) {
    if (!video) return;
    if (!video->exists()) {
        video->setInformation(video->getWidth(), video->getHeight(), video->getLength(), video->getFPS());
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_pending.insert(video.get());
    }
    // Applied on the GUI thread, so readers never race the writer.
    info(video->getPath(), qApp, [video](const MediaInfo &info) {
        video->setInformation(info.width > 0 ? info.width : VideoFile::DEFAULT_WIDTH,
                              info.height > 0 ? info.height : VideoFile::DEFAULT_HEIGHT,
                              info.duration > 0 ? float(info.duration) : VideoFile::DEFAULT_LENGTH,
                              info.fps > 0 ? float(info.fps) : VideoFile::DEFAULT_FPS);
        std::lock_guard<std::mutex> lock(g_mutex);
        g_pending.remove(video.get());
    });
}

namespace {
// The wait dialog cannot be dismissed (Escape included): it closes itself.
class WaitDialog : public QDialog {
public:
    using QDialog::QDialog;
    void reject() override {}
};
}  // namespace

void await(VideoFile *video, int timeoutMs, QWidget *parent) {
    if (!video || video->isInfoReady()) return;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_pending.contains(video)) return;
    }
    WaitDialog dlg(parent);
    dlg.setWindowTitle(__("Reading media information…"));
    dlg.setWindowFlags(dlg.windowFlags() & ~Qt::WindowCloseButtonHint);
    auto *lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(20, 16, 20, 16);
    lay->setSpacing(12);
    lay->addWidget(new QLabel(__("Reading media information…"), &dlg));
    auto *bar = new QProgressBar(&dlg);
    bar->setRange(0, 0);
    lay->addWidget(bar);
    QEventLoop loop;
    QTimer poll;
    poll.setInterval(50);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&]() { if (video->isInfoReady()) loop.quit(); });
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    poll.start();
    dlg.setModal(true);
    // Most probes end within milliseconds: show the dialog only for a slow one (network mounts).
    QTimer::singleShot(400, &dlg, [&dlg]() { dlg.show(); });
    loop.exec(QEventLoop::ExcludeUserInputEvents);   // nothing may be started or closed meanwhile
    dlg.hide();
}

namespace {
struct Waiter {
    QPointer<QObject> context;
    bool hasContext;
    std::function<void(const MediaInfo &)> done;
};
QHash<QString, MediaInfo> g_known;              // by identity; GUI thread only
QHash<QString, QList<Waiter>> g_probing;        // by identity: probes under way and who waits
constexpr int PROBE_TIMEOUT_MS = 15000;
}  // namespace

std::optional<MediaInfo> known(const QString &path) {
    if (path.isEmpty()) return std::nullopt;
    const auto it = g_known.constFind(MediaCache::identity(path));
    if (it == g_known.constEnd()) return std::nullopt;
    return *it;
}

void info(const QString &path, QObject *context, std::function<void(const MediaInfo &)> done) {
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        done(MediaInfo());
        return;
    }
    const QString id = MediaCache::identity(path);
    if (const auto it = g_known.constFind(id); it != g_known.constEnd()) {
        done(*it);
        return;
    }
    const bool first = !g_probing.contains(id);
    g_probing[id].append(Waiter{context, context != nullptr, std::move(done)});
    if (!first) return;   // the probe under way answers this one too
    auto future = QtConcurrent::run([path, id]() {
        const MediaInfo result = probe(path, PROBE_TIMEOUT_MS);
        QMetaObject::invokeMethod(qApp, [id, result]() {
            if (result.ok) g_known.insert(id, result);
            const QList<Waiter> waiters = g_probing.take(id);
            for (const Waiter &w : waiters)
                if (!w.hasContext || w.context) w.done(result);
        }, Qt::QueuedConnection);
    });
    Q_UNUSED(future);
}

MediaInfo infoNow(const QString &path) {
    if (const std::optional<MediaInfo> k = known(path)) return *k;
    MediaInfo result;
    bool finished = false;
    QEventLoop wait;
    info(path, &wait, [&](const MediaInfo &i) {
        result = i;
        finished = true;
        wait.quit();
    });
    if (!finished) {
        QApplication::setOverrideCursor(Theme::waitCursor());
        wait.exec(QEventLoop::ExcludeUserInputEvents);
        QApplication::restoreOverrideCursor();
    }
    return result;
}

}  // namespace MediaProbe
