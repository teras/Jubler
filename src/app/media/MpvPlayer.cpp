/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/media/MpvPlayer.h"

#include <QApplication>
#include <QMetaObject>
#include <QMouseEvent>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QPainter>
#include <QVBoxLayout>
#include <QWindow>
#include <QStringList>
#include <cmath>
#include <utility>

#include <mpv/client.h>
#include <mpv/render_gl.h>

#include "app/media/MediaProbe.h"
#include "core/options/Options.h"
#include "core/os/Debug.h"

#include <QGuiApplication>
#ifdef Q_OS_MACOS
#include <CoreAudio/CoreAudio.h>
#endif
#if QT_CONFIG(xcb)
#include <dlfcn.h>
#endif

namespace {
// macOS without an output device (a Mac mini with nothing attached): Core
// Audio still opens for mpv, but never asks for samples, so the audio clock
// and with it the picture stand still. Other systems fail to open the output
// instead, which "audio-fallback-to-null" covers.
bool hasAudioOutput() {
#ifdef Q_OS_MACOS
    AudioObjectPropertyAddress address{kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, 0};
    AudioDeviceID device = kAudioObjectUnknown;
    UInt32 size = sizeof(device);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, &device) != noErr) return true;
    return device != kAudioObjectUnknown;
#else
    return true;
#endif
}

// Reply tags of our own, apart from the seek serials (which count up from 1).
constexpr quint64 POSITION_REPLY = ~quint64(0);
constexpr quint64 STEP_REPLY = ~quint64(0) - 1;

void *getProcAddress(void *, const char *name) {
    QOpenGLContext *gl = QOpenGLContext::currentContext();
    return gl ? reinterpret_cast<void *>(gl->getProcAddress(name)) : nullptr;
}

// On X11 Qt ends the process (qFatal "Could not initialize GLX") when GLX
// offers no frame buffer configuration, as on a system with the GLVND
// libraries but no GLX driver: the OpenGL probe below would never return. So
// on X11 GLX itself is asked first, with the same libraries Qt would load.
bool glxUsable() {
#if QT_CONFIG(xcb)
    auto *x11 = qGuiApp ? qGuiApp->nativeInterface<QNativeInterface::QX11Application>() : nullptr;
    Display *display = x11 ? x11->display() : nullptr;
    if (!display) return true;   // not X11: Qt's probe fails without ending the process
    const QByteArray integration = qgetenv("QT_XCB_GL_INTEGRATION");
    if (!integration.isEmpty() && integration != "xcb_glx") return true;   // EGL, or none: no GLX involved
    void *gl = dlopen("libGL.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!gl) gl = dlopen("libGLX.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!gl) return false;
    // Left loaded: Qt loads the same library next, and GLVND does not unload cleanly.
    using QueryExtension = int (*)(Display *, int *, int *);
    using ChooseFBConfig = void **(*)(Display *, int, const int *, int *);
    using DefaultScreen = int (*)(Display *);
    using Free = int (*)(void *);
    const auto query = reinterpret_cast<QueryExtension>(dlsym(gl, "glXQueryExtension"));
    const auto choose = reinterpret_cast<ChooseFBConfig>(dlsym(gl, "glXChooseFBConfig"));
    const auto screen = reinterpret_cast<DefaultScreen>(dlsym(RTLD_DEFAULT, "XDefaultScreen"));
    const auto xfree = reinterpret_cast<Free>(dlsym(RTLD_DEFAULT, "XFree"));
    int errorBase = 0;
    int eventBase = 0;
    if (!query || !choose || !query(display, &errorBase, &eventBase)) return false;
    // GLX_RENDER_TYPE = GLX_RGBA_BIT, GLX_DRAWABLE_TYPE = GLX_WINDOW_BIT, None
    const int attributes[]{0x8011, 0x1, 0x8010, 0x1, 0};
    int count = 0;
    void **configs = choose(display, screen ? screen(display) : 0, attributes, &count);
    if (configs && xfree) xfree(configs);
    return configs && count > 0;
#else
    return true;
#endif
}
}  // namespace

// The picture when OpenGL is there: mpv renders into the widget's framebuffer.
// The clicks on it belong to the player.
class MpvPlayer::GLView : public QOpenGLWidget {
public:
    explicit GLView(MpvPlayer *player) : QOpenGLWidget(player), player_(player) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }

protected:
    void initializeGL() override { player_->createRenderContext(true); }
    void paintGL() override { player_->renderGL(); }

private:
    MpvPlayer *player_;
};

bool MpvPlayer::openGLAvailable() {
    static const bool available = []() {
        if (!glxUsable()) {
            Debug::debug(QStringLiteral("OpenGL: GLX has no usable configuration"));
            return false;
        }
        QOpenGLContext gl;
        QOffscreenSurface surface;
        if (gl.create()) {
            surface.setFormat(gl.format());
            surface.create();
            if (surface.isValid() && gl.makeCurrent(&surface)) {
                gl.doneCurrent();
                return true;
            }
        }
        Debug::debug(QStringLiteral("OpenGL: no usable context"));
        return false;
    }();
    return available;
}

MpvPlayer::MpvPlayer(QWidget *parent) : QWidget(parent) {
    // A 16:9 frame at the minimum width: with the preview open, a 1080p screen
    // at 200 % has no room for more next to the window's other minimum heights,
    // and the window's bottom bar would be cut.
    setMinimumSize(160, 90);
    mpv_ = mpv_create();
    if (!mpv_) {
        Debug::debug(QStringLiteral("mpv: could not create the player context"));
        return;
    }
    mpv_set_option_string(mpv_, "vo", "libmpv");
    mpv_set_option_string(mpv_, "hr-seek", "yes");
    // Hardware decoding is opt-in (preference "videopreview.hardware"). Without
    // it the interops stay out too: libmpv would load them all, whatever hwdec
    // says, and they probe VA-API and CUDA. They load with the render context,
    // so neither is changed later.
    const bool hardware = Options::isVideoPreviewHardware();
    mpv_set_option_string(mpv_, "hwdec", hardware ? "auto-safe" : "no");
    mpv_set_option_string(mpv_, "gpu-hwdec-interop", hardware ? "auto" : "no");
    mpv_set_option_string(mpv_, "keep-open", "yes");
    mpv_set_option_string(mpv_, "idle", "yes");
    mpv_set_option_string(mpv_, "pause", "yes");
    mpv_set_option_string(mpv_, "sub-visibility", "yes");
    mpv_set_option_string(mpv_, "sub-auto", "no");
    mpv_set_option_string(mpv_, "audio-file-auto", "no");
    mpv_set_option_string(mpv_, "osc", "no");
    mpv_set_option_string(mpv_, "input-default-bindings", "no");
    mpv_set_option_string(mpv_, "input-vo-keyboard", "no");
    mpv_set_option_string(mpv_, "terminal", "no");
    mpv_set_option_string(mpv_, "audio-fallback-to-null", "yes");
    if (!hasAudioOutput()) {
        nullAudio_ = true;
        mpv_set_option_string(mpv_, "ao", "null");
        Debug::debug(QStringLiteral("mpv: no audio output device, playing without sound"));
    }
    if (mpv_initialize(mpv_) < 0) {
        Debug::debug(QStringLiteral("mpv: could not initialise the player"));
        mpv_terminate_destroy(mpv_);
        mpv_ = nullptr;
        return;
    }
    mpv_observe_property(mpv_, 0, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 0, "duration", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 0, "pause", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv_, 0, "eof-reached", MPV_FORMAT_FLAG);
    mpv_observe_property(mpv_, 0, "container-fps", MPV_FORMAT_DOUBLE);
    mpv_observe_property(mpv_, 0, "file-format", MPV_FORMAT_STRING);
    // Development aid: JUBLER_MPV_LOG=<level> (e.g. "v") logs mpv at that level,
    // which shows which hardware decoder is tried and why it fails.
    mpv_request_log_messages(mpv_, qEnvironmentVariableIsSet("JUBLER_MPV_LOG") ? qgetenv("JUBLER_MPV_LOG").constData() : "warn");
    mpv_set_wakeup_callback(mpv_, &MpvPlayer::onWakeup, this);
    stallTimer_ = new QTimer(this);
    stallTimer_->setInterval(500);
    connect(stallTimer_, &QTimer::timeout, this, &MpvPlayer::checkStall);
    if (openGLAvailable()) {
        glView_ = new GLView(this);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(glView_);
    } else {
        setAttribute(Qt::WA_OpaquePaintEvent);
        createRenderContext(false);
    }
}

MpvPlayer::~MpvPlayer() {
    release();
}

void MpvPlayer::release() {
    if (released_) return;
    released_ = true;
    if (glView_) glView_->makeCurrent();
    if (renderCtx_) {
        mpv_render_context_free(renderCtx_);
        renderCtx_ = nullptr;
    }
    if (glView_) glView_->doneCurrent();
    if (mpv_) {
        mpv_set_wakeup_callback(mpv_, nullptr, nullptr);
        mpv_terminate_destroy(mpv_);
        mpv_ = nullptr;
    }
}

void MpvPlayer::createRenderContext(bool gl) {
    if (!mpv_ || renderCtx_) return;
    mpv_opengl_init_params glInit{getProcAddress, nullptr};
    int advanced = 0;
    // The window system's display: mpv's VA-API interop opens its VA display on
    // it, and without it VA-API is never used (only Vulkan or NVDEC, or the CPU).
    mpv_render_param display{MPV_RENDER_PARAM_INVALID, nullptr};
#if QT_CONFIG(wayland)
    if (auto *wayland = qGuiApp->nativeInterface<QNativeInterface::QWaylandApplication>(); wayland && wayland->display())
        display = {MPV_RENDER_PARAM_WL_DISPLAY, wayland->display()};
#endif
#if QT_CONFIG(xcb)
    if (auto *x11 = qGuiApp->nativeInterface<QNativeInterface::QX11Application>(); display.type == MPV_RENDER_PARAM_INVALID && x11 && x11->display())
        display = {MPV_RENDER_PARAM_X11_DISPLAY, x11->display()};
#endif
    mpv_render_param glParams[]{
        {MPV_RENDER_PARAM_API_TYPE, const_cast<char *>(MPV_RENDER_API_TYPE_OPENGL)},
        {MPV_RENDER_PARAM_OPENGL_INIT_PARAMS, &glInit},
        {MPV_RENDER_PARAM_ADVANCED_CONTROL, &advanced},
        display,
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    mpv_render_param swParams[]{
        {MPV_RENDER_PARAM_API_TYPE, const_cast<char *>(MPV_RENDER_API_TYPE_SW)},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    if (mpv_render_context_create(&renderCtx_, mpv_, gl ? glParams : swParams) < 0) {
        renderCtx_ = nullptr;
        renderImpossible_ = true;
        Debug::debug(gl ? QStringLiteral("mpv: no usable GL render context; video disabled")
                        : QStringLiteral("mpv: no software render context; video disabled"));
        // No picture will ever come, so the player stops waiting for one: without
        // a video output the sound, the clock and everything driven by them go on
        // (the panel shows the notice in place of the frame).
        setOption("vo", QStringLiteral("null"));
        if (loadDeferred_) {
            loadDeferred_ = false;
            loading_ = true;
            command({QStringLiteral("loadfile"), path_, QStringLiteral("replace")});
        }
        QMetaObject::invokeMethod(this, &MpvPlayer::renderUnavailable, Qt::QueuedConnection);   // not from inside initializeGL
        return;
    }
    if (!gl) Debug::debug(QStringLiteral("mpv: no OpenGL; the video is drawn by the software renderer"));
    mpv_render_context_set_update_callback(renderCtx_, &MpvPlayer::onUpdate, this);
    if (loadDeferred_) {
        loadDeferred_ = false;
        loading_ = true;
        command({QStringLiteral("loadfile"), path_, QStringLiteral("replace")});
    }
}

void MpvPlayer::renderGL() {
    if (!renderCtx_) return;
    const qreal dpr = glView_->devicePixelRatioF();
    mpv_opengl_fbo fbo{int(glView_->defaultFramebufferObject()), int(glView_->width() * dpr), int(glView_->height() * dpr), 0};
    int flipY = 1;
    mpv_render_param params[]{
        {MPV_RENDER_PARAM_OPENGL_FBO, &fbo},
        {MPV_RENDER_PARAM_FLIP_Y, &flipY},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    mpv_render_context_render(renderCtx_, params);
    // mpv leaves the context in the OpenGL standard defaults, and the default framebuffer binding is 0;
    // QOpenGLWidget requires paintGL() to return with its own framebuffer bound, and goes on to discard it
    // with attachment names only a framebuffer object accepts. Left unbound, that discard hits the default
    // framebuffer instead (GL_INVALID_ENUM every frame, which mpv then reported as its own error).
    if (QOpenGLContext *glc = QOpenGLContext::currentContext())
        glc->functions()->glBindFramebuffer(GL_FRAMEBUFFER, glView_->defaultFramebufferObject());
}

void MpvPlayer::paintEvent(QPaintEvent *) {
    QPainter p(this);
    if (!renderCtx_ || glView_) {
        p.fillRect(rect(), Qt::black);
        return;
    }
    const qreal dpr = devicePixelRatioF();
    const QSize size(qMax(1, int(width() * dpr)), qMax(1, int(height() * dpr)));
    if (frame_.size() != size) frame_ = QImage(size, QImage::Format_RGBX8888);
    int swSize[2]{size.width(), size.height()};
    size_t stride = size_t(frame_.bytesPerLine());
    mpv_render_param params[]{
        {MPV_RENDER_PARAM_SW_SIZE, swSize},
        {MPV_RENDER_PARAM_SW_FORMAT, const_cast<char *>("rgb0")},   // the bytes of Format_RGBX8888
        {MPV_RENDER_PARAM_SW_STRIDE, &stride},
        {MPV_RENDER_PARAM_SW_POINTER, frame_.bits()},
        {MPV_RENDER_PARAM_INVALID, nullptr},
    };
    if (mpv_render_context_render(renderCtx_, params) < 0) {
        p.fillRect(rect(), Qt::black);
        return;
    }
    // mpv leaves the fourth byte undefined (often 0), Format_RGBX8888 requires 255,
    // and a compositor takes it for the window's alpha: the video would be clear.
    const quint32 opaque = QSysInfo::ByteOrder == QSysInfo::LittleEndian ? 0xFF000000u : 0x000000FFu;
    for (int y = 0; y < size.height(); ++y) {
        quint32 *line = reinterpret_cast<quint32 *>(frame_.scanLine(y));
        for (int x = 0; x < size.width(); ++x) line[x] |= opaque;
    }
    frame_.setDevicePixelRatio(dpr);
    p.drawImage(0, 0, frame_);
}

void MpvPlayer::onUpdate(void *ctx) {
    // Render thread → GUI thread.
    QMetaObject::invokeMethod(static_cast<MpvPlayer *>(ctx), [ctx]() {
        auto *player = static_cast<MpvPlayer *>(ctx);
        if (player->glView_) player->glView_->update(); else player->update();
    }, Qt::QueuedConnection);
}

void MpvPlayer::onWakeup(void *ctx) {
    QMetaObject::invokeMethod(static_cast<MpvPlayer *>(ctx), [ctx]() { static_cast<MpvPlayer *>(ctx)->handleEvents(); }, Qt::QueuedConnection);
}

void MpvPlayer::handleEvents() {
    while (mpv_ && !released_) {
        mpv_event *event = mpv_wait_event(mpv_, 0);
        if (event->event_id == MPV_EVENT_NONE) break;
        handleEvent(event);
    }
}

void MpvPlayer::handleEvent(void *ev) {
    auto *event = static_cast<mpv_event *>(ev);
    switch (event->event_id) {
        case MPV_EVENT_PROPERTY_CHANGE: {
            auto *prop = static_cast<mpv_event_property *>(event->data);
            if (!prop->data) {
                if (qstrcmp(prop->name, "container-fps") == 0) frameMs_ = 0;
                else if (qstrcmp(prop->name, "file-format") == 0) seekBackStep_ = false;
                break;
            }
            if (qstrcmp(prop->name, "time-pos") == 0 && prop->format == MPV_FORMAT_DOUBLE) {
                const qint64 ms = qint64(std::llround(*static_cast<double *>(prop->data) * 1000.0));
                if (seeking_ || checkingLanding_) break;   // where it lands is read when it has landed
                if (ms != timeMs_) sinceAdvance_.restart();
                timeMs_ = ms;
                emit timeChanged(timeMs_);
            } else if (qstrcmp(prop->name, "duration") == 0 && prop->format == MPV_FORMAT_DOUBLE) {
                const qint64 d = qint64(std::llround(*static_cast<double *>(prop->data) * 1000.0));
                if (d > 0 && d != durationMs_) {
                    durationMs_ = d;
                    // Seeks made before the length was known could not be clamped.
                    timeMs_ = std::min(timeMs_, durationMs_);
                    if (pendingSeekMs_ > durationMs_) pendingSeekMs_ = durationMs_;
                    emit durationAvailable(durationMs_);
                }
            } else if (qstrcmp(prop->name, "pause") == 0 && prop->format == MPV_FORMAT_FLAG) {
                // Not while a pause is what we asked for: a frame step takes the
                // flag off for the one frame.
                const bool playing = *static_cast<int *>(prop->data) == 0 && loaded_ && !pauseRequested_;
                if (playing != playing_) {
                    playing_ = playing;
                    if (playing_) {
                        sinceAdvance_.restart();
                        stallTimer_->start();
                    } else
                        stallTimer_->stop();
                    emit playingStateChanged(playing_);
                }
            } else if (qstrcmp(prop->name, "container-fps") == 0 && prop->format == MPV_FORMAT_DOUBLE) {
                const double fps = *static_cast<double *>(prop->data);
                frameMs_ = fps > 0 ? 1000.0 / fps : 0;
            } else if (qstrcmp(prop->name, "file-format") == 0 && prop->format == MPV_FORMAT_STRING) {
                seekBackStep_ = QByteArray(*static_cast<char **>(prop->data)).split(',').contains("mpegts");
            } else if (qstrcmp(prop->name, "eof-reached") == 0 && prop->format == MPV_FORMAT_FLAG) {
                atEof_ = *static_cast<int *>(prop->data) != 0;
                if (atEof_) {
                    // A frame step that runs into the end leaves mpv's own muting
                    // of it on (handle_sstep): a change of the mute flag makes it
                    // apply the volume again (the same value would be ignored).
                    setOption("mute", QStringLiteral("yes"));
                    setOption("mute", QStringLiteral("no"));
                    // keep-open: the player pauses on the last frame.
                    if (playing_) {
                        playing_ = false;
                        emit playingStateChanged(false);
                    }
                    // The end of a played subtitle (mpv stopped the file there),
                    // or the end of the media for one that reaches past it. The
                    // pause flag of keep-open stays off, so it is set here.
                    if (rangeActive_) {
                        const qint64 back = rangeStartMs_;
                        dropRange();
                        pause();
                        applySeek(back);
                        emit rangeEnded(back);
                    }
                }
            }
            break;
        }
        case MPV_EVENT_FILE_LOADED: {
            loaded_ = true;
            loading_ = false;
            emit mediaLoaded();
            // Options set before the load apply to it; re-apply the user state.
            setOption("volume", QString::number(volume_));
            setOption("speed", QString::number(speed_));
            if (!subPath_.isEmpty()) command({QStringLiteral("sub-add"), subPath_, QStringLiteral("select")});
            if (pendingSeekMs_ >= 0) {
                applySeek(pendingSeekMs_);   // the move already asked for, not a new one
                pendingSeekMs_ = -1;
            }
            emit timeChanged(timeMs_);
            if (durationMs_ > 0) emit durationAvailable(durationMs_);
            // A play() issued while loading: the pause flag is already off
            // (never read synchronously: the core may be waiting on the GUI thread).
            if (!pauseRequested_ && !playing_) {
                playing_ = true;
                emit playingStateChanged(true);
            }
            break;
        }
        case MPV_EVENT_COMMAND_REPLY:
            // `frame-step` takes its flags from mpv 0.40 on: a plain step then.
            if (event->reply_userdata == STEP_REPLY && event->error < 0) command({QStringLiteral("frame-step")});
            // Only the newest seek matters: the replies of the ones mpv dropped
            // in favour of it carry an older serial.
            if (event->reply_userdata == seekSerial_ && seeking_) {
                if (event->error < 0) {
                    // Refused (a stream that cannot be sought, nothing loaded):
                    // there will be no landing to wait for.
                    Debug::debug(QStringLiteral("mpv: the seek was refused: ") + QString::fromUtf8(mpv_error_string(event->error)));
                    seeking_ = seekAccepted_ = false;
                    dragMs_ = -1;
                    exactTargetMs_ = backStepFromMs_ = -1;
                } else {
                    seekAccepted_ = true;   // the next restart of playback is its landing
                }
            }
            break;
        case MPV_EVENT_PLAYBACK_RESTART:
            if (seekAccepted_) {   // our seek landed
                seeking_ = seekAccepted_ = false;
                // Asked for: mpv reports a position only when it changes, and a
                // seek to a key frame may land where it stood. Asked before the
                // next step of a drag goes out, so it is this landing's.
                checkingLanding_ = (exactTargetMs_ >= 0 || backStepFromMs_ >= 0) && dragMs_ < 0;
                mpv_get_property_async(mpv_, POSITION_REPLY, "time-pos", MPV_FORMAT_DOUBLE);
                if (dragMs_ >= 0) applySeek(std::exchange(dragMs_, -1), dragExact_);
            } else if (exactTargetMs_ >= 0 && !seeking_ && loaded_) {
                // The file opened at "start": that is an exact seek too.
                checkingLanding_ = true;
                mpv_get_property_async(mpv_, POSITION_REPLY, "time-pos", MPV_FORMAT_DOUBLE);
            }
            break;
        case MPV_EVENT_GET_PROPERTY_REPLY: {
            auto *prop = static_cast<mpv_event_property *>(event->data);
            if (event->reply_userdata != POSITION_REPLY || event->error < 0 || prop->format != MPV_FORMAT_DOUBLE) break;
            const qint64 ms = qint64(std::llround(*static_cast<double *>(prop->data) * 1000.0));
            if (std::exchange(checkingLanding_, false)) {
                // Not moved back by at least half a frame: the step failed.
                const qint64 from = std::exchange(backStepFromMs_, -1);
                if (from >= 0 && ms > from - frameMs_ / 2 && stepBackBySeek(from)) break;
                if (retryOvershoot(ms)) break;
            }
            // The picture shown; while the next step of a drag is on its way,
            // the player is still known by where it goes.
            if (!seeking_) timeMs_ = ms;
            emit timeChanged(ms);
            break;
        }
        case MPV_EVENT_LOG_MESSAGE: {
            auto *msg = static_cast<mpv_event_log_message *>(event->data);
            Debug::debug(QStringLiteral("mpv [%1] %2").arg(QString::fromUtf8(msg->prefix), QString::fromUtf8(msg->text).trimmed()));
            break;
        }
        case MPV_EVENT_END_FILE: {
            auto *ef = static_cast<mpv_event_end_file *>(event->data);
            if (ef && ef->reason == MPV_END_FILE_REASON_ERROR)
                Debug::debug(QStringLiteral("mpv: playback failed: ") + QString::fromUtf8(mpv_error_string(ef->error)));
            loaded_ = false;
            dropRange();   // whatever was being played is gone with the file
            // "loadfile … replace" ends the outgoing file: that report is about
            // the one being dropped, while ours is still on its way.
            if (!ef || ef->reason != MPV_END_FILE_REASON_STOP) {
                loading_ = false;
                exactTargetMs_ = -1;   // that load's opening position is not reached either
            }
            seeking_ = seekAccepted_ = false;
            dragMs_ = -1;
            checkingLanding_ = false;
            backStepFromMs_ = -1;
            if (playing_) {
                playing_ = false;
                emit playingStateChanged(false);
            }
            break;
        }
        default:
            break;
    }
}

void MpvPlayer::command(const QStringList &args, quint64 serial) {
    if (!mpv_ || released_) return;
    QList<QByteArray> bytes;
    QList<const char *> argv;
    for (const QString &a : args) bytes.append(a.toUtf8());
    for (const QByteArray &b : bytes) argv.append(b.constData());
    argv.append(nullptr);
    mpv_command_async(mpv_, serial, argv.data());
}

// Every call into libmpv from the GUI thread is asynchronous: the core may
// be waiting for us to render a frame, so a synchronous call would deadlock.
void MpvPlayer::setOption(const char *name, const QString &value) {
    if (!mpv_ || released_) return;
    QByteArray v = value.toUtf8();
    char *data = v.data();
    mpv_set_property_async(mpv_, 0, name, MPV_FORMAT_STRING, &data);
}

void MpvPlayer::useNullAudio(const char *why) {
    if (nullAudio_ || !mpv_ || released_) return;
    nullAudio_ = true;
    Debug::debug(QStringLiteral("mpv: ") + QLatin1String(why) + QStringLiteral(", playing without sound"));
    setOption("ao", QStringLiteral("null"));
    command({QStringLiteral("ao-reload")});
}

void MpvPlayer::checkStall() {
    if (!playing_ || nullAudio_ || !mpv_ || released_) {
        stallTimer_->stop();
        return;
    }
    if (seeking_ || loading_ || atEof_ || sinceAdvance_.elapsed() < 3000) return;
    int flag = 0;
    if (mpv_get_property(mpv_, "paused-for-cache", MPV_FORMAT_FLAG, &flag) >= 0 && flag) {
        sinceAdvance_.restart();   // waiting for a slow source is no stall
        return;
    }
    char *ao = mpv_get_property_string(mpv_, "current-ao");
    const bool audioOpen = ao && qstrcmp(ao, "null") != 0;
    mpv_free(ao);
    if (audioOpen) useNullAudio("the audio output does not advance");
}

void MpvPlayer::loadMedia(const QString &path, qint64 startMs, const QString &audioFile, const QString &audioTrack) {
    dropRange();
    if (!hasAudioOutput()) useNullAudio("no audio output device");
    const bool sameFile = path == path_;
    path_ = path;
    audioFile_ = audioFile;
    audioTrack_ = audioTrack;
    // Options, so they hold for every load of this file (Play after the end
    // opens it again). A list node: a path may hold the list separators.
    if (mpv_ && !released_) {
        QByteArray file = audioFile_.toUtf8();
        mpv_node item;
        item.format = MPV_FORMAT_STRING;
        item.u.string = file.data();
        mpv_node_list list{audioFile_.isEmpty() ? 0 : 1, &item, nullptr};
        mpv_node node;
        node.format = MPV_FORMAT_NODE_ARRAY;
        node.u.list = &list;
        mpv_set_property_async(mpv_, 0, "audio-files", MPV_FORMAT_NODE, &node);
    }
    setOption("aid", audioTrack_);
    loaded_ = false;
    durationMs_ = 0;
    timeMs_ = std::max<qint64>(0, startMs);
    pendingSeekMs_ = -1;   // the file opens where it should ("start" below)
    const bool wasAtEof = atEof_;   // keep-open leaves "pause" off at the end
    atEof_ = false;
    seeking_ = seekAccepted_ = false;   // of the file being left behind
    // The length, the position and everything drawn from them belong to the
    // file that is going: until the new one is open, only its start is known.
    emit mediaLoading(timeMs_);
    // Media changed while playing keeps playing (Java); otherwise it loads
    // paused — and one that had reached its end was not playing, whatever the
    // pause flag of keep-open says. Asked for, not reported: a Pause that mpv
    // has not applied yet is a pause already.
    pauseRequested_ = pauseRequested_ || wasAtEof || path.isEmpty();
    setOption("pause", pauseRequested_ ? QStringLiteral("yes") : QStringLiteral("no"));
    // mpv opens the file at the position we want (hr-seek): no seek of our own
    // after it loads, so the first frame shown is already the right one.
    loadStartMs_ = timeMs_;
    setOption("start", QString::number(timeMs_ / 1000.0, 'f', 3));
    exactTargetMs_ = timeMs_ > 0 ? timeMs_ : -1;
    checkingLanding_ = false;
    overshootRetries_ = 0;
    if (!sameFile && demuxerOffsetS_ > 0) {
        demuxerOffsetS_ = 0;   // learned per file
        setOption("hr-seek-demuxer-offset", QStringLiteral("0"));
    }
    if (!sameFile) {
        lastFrameMs_ = lastKeyFrameMs_ = -1;
        // Known before the load (the media file probed it already): the
        // opening position gets its offset too.
        if (const std::optional<MediaInfo> info = path.isEmpty() ? std::nullopt : MediaProbe::known(path))
            setVideoEnd(path, info->lastFrame, info->lastKeyFrame);
        else if (!path.isEmpty())
            MediaProbe::info(path, this, [this, path](const MediaInfo &i) { setVideoEnd(path, i.lastFrame, i.lastKeyFrame); });
    }
    reachLastKeyFrame(timeMs_);
    // The video output needs the GL render context, created on first show.
    if (!renderCtx_ && !renderImpossible_) {
        loadDeferred_ = true;
        loading_ = false;
        return;
    }
    if (path.isEmpty()) {
        loading_ = false;
        command({QStringLiteral("stop")});   // no file at all, not a file named ""
        return;
    }
    loading_ = true;
    command({QStringLiteral("loadfile"), path, QStringLiteral("replace")});
}

void MpvPlayer::setAudioTrack(const QString &audioTrack) {
    audioTrack_ = audioTrack;
    setOption("aid", audioTrack_);
}

void MpvPlayer::play() {
    dropRange();
    if (!hasMedia()) return;
    if (atEof_ && loaded_) seek(0);   // Play at the end starts over (Java)
    if (!loaded_ && !loading_ && !loadDeferred_) {
        loading_ = true;   // never loaded, or the file ended: open it again
        loadStartMs_ = timeMs_;
        setOption("start", QString::number(timeMs_ / 1000.0, 'f', 3));
        exactTargetMs_ = timeMs_ > 0 ? timeMs_ : -1;
        command({QStringLiteral("loadfile"), path_, QStringLiteral("replace")});
    }
    pauseRequested_ = false;
    setOption("pause", QStringLiteral("no"));
}

// mpv ends the range itself: "end" stops the file at that time, frame exactly
// and with the sound, and keep-open holds the last frame — the same
// "eof-reached" that the real end of a media raises, which is where we pause
// and go back to the start of the subtitle.
void MpvPlayer::playRange(qint64 startMs, qint64 endMs) {
    // A subtitle rarely begins on a frame: the player stands on the first frame
    // of it, while a seek to its time shows the frame that time falls in, the
    // one before — so seek() does nothing when the frame is already the one
    // shown, and the picture no longer steps back and forth at every press.
    seek(startMs);
    play();
    if (endMs <= startMs) return;
    armRange(startMs, endMs);
}

void MpvPlayer::armRange(qint64 startMs, qint64 endMs) {
    rangeStartMs_ = std::max<qint64>(0, startMs);
    rangeEndMs_ = endMs;
    rangeActive_ = true;
    setOption("end", QString::number(endMs / 1000.0, 'f', 3));
}

void MpvPlayer::pause() {
    dropRange();
    pauseRequested_ = true;
    setOption("pause", QStringLiteral("yes"));
}

void MpvPlayer::togglePlayPause() {
    if (playing_) pause(); else play();
}

void MpvPlayer::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton) {
        leftPressed_ = true;
        pressPos_ = e->globalPosition().toPoint();
        // What a double click puts back: the first click has toggled already.
        beforeClick_ = {playing_, timeMs_, rangeActive_, rangeStartMs_, rangeEndMs_};
    }
    QWidget::mousePressEvent(e);
}

// Moved by the window manager, the only way on Wayland; the release then goes
// to it, so the press ends here.
void MpvPlayer::mouseMoveEvent(QMouseEvent *e) {
    if (leftPressed_ && (e->buttons() & Qt::LeftButton)
            && (e->globalPosition().toPoint() - pressPos_).manhattanLength() >= QApplication::startDragDistance()) {
        leftPressed_ = false;
        if (QWindow *w = window()->windowHandle()) w->startSystemMove();
    }
    QWidget::mouseMoveEvent(e);
}

// Only a click: a press that moved away before its release is not one, nor a
// release whose press went elsewhere (a click that closed a popup). Measured
// on the screen: a double click moves the picture itself.
void MpvPlayer::mouseReleaseEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton && std::exchange(leftPressed_, false) && loaded_
            && (e->globalPosition().toPoint() - pressPos_).manhattanLength() < QApplication::startDragDistance())
        togglePlayPause();
    QWidget::mouseReleaseEvent(e);
}

// The first click has played or paused; the playback goes back to what it was
// before it (a range included, the place too when it stood still: a Play at
// the end starts over), as media players leave it. Its release is no click.
void MpvPlayer::mouseDoubleClickEvent(QMouseEvent *e) {
    if (e->button() != Qt::LeftButton || !loaded_) {
        QWidget::mouseDoubleClickEvent(e);
        return;
    }
    leftPressed_ = false;
    if (beforeClick_.playing) {
        play();
        if (beforeClick_.range) armRange(beforeClick_.rangeStartMs, beforeClick_.rangeEndMs);
    } else {
        pause();
        seek(beforeClick_.ms);
    }
    emit doubleClicked();
}

void MpvPlayer::scrubTo(qint64 ms, bool exact) {
    dropRange();
    ms = std::max<qint64>(0, ms);
    if (!loaded_) {
        seek(ms);
        return;
    }
    // One seek on its way at a time, the newest step waiting for it: so every
    // picture shown is a landing whose position is reported.
    if (seeking_) {
        if (durationMs_ > 0) ms = std::min(ms, durationMs_);
        timeMs_ = dragMs_ = ms;
        dragExact_ = exact;
    } else
        applySeek(ms, exact);
    // The label and the preview follow at once; a key frame is known only once
    // the player is there.
    if (exact) emit timeChanged(ms);
}

void MpvPlayer::seek(qint64 ms) {
    dropRange();   // going somewhere else ends a played range
    dragMs_ = -1;
    // The frame of that moment is the one shown. Not while a key-frame seek
    // there is on its way: it lands elsewhere.
    if (loaded_ && !(seeking_ && coarseSeek_) && standsAt(ms)) return;
    applySeek(ms);
}

qint64 MpvPlayer::lastFrameMs() const {
    if (lastFrameMs_ >= 0) return lastFrameMs_;
    if (frameMs_ <= 0) return durationMs_;
    return std::max<qint64>(0, durationMs_ - qint64(std::ceil(frameMs_)));
}

void MpvPlayer::setVideoEnd(const QString &path, double lastFrameS, double lastKeyFrameS) {
    if (path != path_) return;
    // Rounded down: hr-seek lands on the first frame at or after its target.
    lastFrameMs_ = lastFrameS >= 0 ? qint64(std::floor(lastFrameS * 1000)) : -1;
    lastKeyFrameMs_ = lastKeyFrameS >= 0 ? qint64(std::floor(lastKeyFrameS * 1000)) : -1;
    // Opened (or gone) in the last group of pictures before this was known:
    // shown again from its key frame.
    if (loaded_ && !seeking_ && lastKeyFrameMs_ >= 0 && timeMs_ > lastKeyFrameMs_ - 1000) applySeek(timeMs_);
}

void MpvPlayer::reachLastKeyFrame(qint64 ms) {
    if (lastKeyFrameMs_ < 0 || ms <= lastKeyFrameMs_ - 1000) return;
    const double need = (ms - lastKeyFrameMs_) / 1000.0 + 1.0;
    if (need <= demuxerOffsetS_) return;
    demuxerOffsetS_ = need;
    setOption("hr-seek-demuxer-offset", QString::number(demuxerOffsetS_, 'f', 3));
}

bool MpvPlayer::standsAt(qint64 ms) const {
    const qint64 frame = frameMs_ > 0 ? qint64(std::ceil(frameMs_)) : 1;
    return timeMs_ >= ms && timeMs_ < ms + frame;
}

void MpvPlayer::dropRange() {
    if (!rangeActive_) return;
    rangeActive_ = false;
    setOption("end", QStringLiteral("none"));
}

void MpvPlayer::applySeek(qint64 ms, bool exact) {
    ms = std::max<qint64>(0, ms);
    // Past the end the player does not move and reports nothing, so the
    // position we keep would stay in a place the media never had — and the
    // skip buttons would need as many presses back to return from it.
    if (durationMs_ > 0 || lastFrameMs_ >= 0) ms = std::min(ms, lastFrameMs());
    reachLastKeyFrame(ms);
    timeMs_ = ms;
    if (!loaded_) {
        // The file is not open yet, so it is opened at this position: "start"
        // is read when the load begins, which is why a load already on its way
        // still needs the seek kept for when it is done.
        // A load already under way has read "start": that one needs the seek
        // kept for when it is done, unless it opens there anyway.
        pendingSeekMs_ = loading_ && ms != loadStartMs_ ? ms : -1;
        if (!loading_) {
            loadStartMs_ = ms;
            setOption("start", QString::number(ms / 1000.0, 'f', 3));
        }
        if (hasMedia() && !loading_ && !loadDeferred_) {
            loading_ = true;
            command({QStringLiteral("loadfile"), path_, QStringLiteral("replace")});
        }
        // Nothing will report back before the file is there: show where it goes.
        emit timeChanged(ms);
        return;
    }
    // The player can only stand on a frame, so it lands on the first one at or
    // after `ms`; the position comes from its own report of that landing.
    coarseSeek_ = !exact;
    if (!std::exchange(retryingSeek_, false)) {
        overshootRetries_ = 0;
        landingLimitMs_ = -1;
    }
    exactTargetMs_ = exact ? ms : -1;
    sendSeek(QString::number(ms / 1000.0, 'f', 3), exact ? QStringLiteral("absolute+exact") : QStringLiteral("absolute+keyframes"));
}

bool MpvPlayer::retryOvershoot(qint64 landedMs) {
    const qint64 target = std::exchange(exactTargetMs_, -1);
    if (target < 0 || seeking_) return false;
    // A frame or two late is the frame `target` falls in (or playback that
    // went on before the reply); a key frame further on is a miss.
    const qint64 slack = std::max<qint64>(150, qint64(std::ceil(2 * frameMs_)));
    const bool missed = landingLimitMs_ >= 0 ? landedMs >= landingLimitMs_ : std::abs(landedMs - target) > slack;
    // A target just before a key frame (a step back above all) misses by a
    // frame or so, which says little of how far the key frame before it is:
    // the offset doubles on, which covers key frames up to about 30 s apart.
    if (!missed || overshootRetries_ >= 6) {
        if (missed) Debug::debug(QStringLiteral("mpv: a seek to %1 ms landed at %2 ms, giving up").arg(target).arg(landedMs));
        overshootRetries_ = 0;
        landingLimitMs_ = -1;
        return false;
    }
    ++overshootRetries_;
    // The key frame it reached says there is none in between: the next try
    // starts at least that far, and a second before, back.
    demuxerOffsetS_ = std::min(120.0, std::max(demuxerOffsetS_ * 2, std::abs(landedMs - target) / 1000.0 + 1.0));
    Debug::debug(QStringLiteral("mpv: a seek to %1 ms landed at %2 ms, seeking again with a demuxer offset of %3 s").arg(target).arg(landedMs).arg(demuxerOffsetS_));
    setOption("hr-seek-demuxer-offset", QString::number(demuxerOffsetS_, 'f', 3));
    retryingSeek_ = true;
    applySeek(target);
    return true;
}

bool MpvPlayer::stepBackBySeek(qint64 fromMs) {
    const qint64 target = qint64(std::llround(fromMs - frameMs_));
    if (frameMs_ <= 0 || target < 0) return false;
    Debug::debug(QStringLiteral("mpv: a frame step back from %1 ms is an exact seek to %2 ms").arg(fromMs).arg(target));
    applySeek(target);
    landingLimitMs_ = fromMs;   // set after applySeek, which clears it for a new seek
    return true;
}

void MpvPlayer::sendSeek(const QString &target, const QString &flags) {
    backStepFromMs_ = -1;   // superseded
    atEof_ = false;
    seeking_ = true;
    seekAccepted_ = false;
    dragMs_ = -1;   // superseded
    command({QStringLiteral("seek"), target, flags}, ++seekSerial_);
}

// Counted by mpv from where it really is, not from where we think it is: the
// ends of the media are its business too, so pressing past them costs nothing.
void MpvPlayer::skip(qint64 deltaMs) {
    dropRange();   // going somewhere else ends a played range
    if (!loaded_) {
        seek(std::max<qint64>(0, timeMs_ + deltaMs));   // nothing to be relative to yet
        return;
    }
    // Past the last frame: an exact seek to it (mpv would go past it).
    if ((durationMs_ > 0 || lastFrameMs_ >= 0) && timeMs_ + deltaMs >= lastFrameMs()) {
        applySeek(timeMs_ + deltaMs);
        return;
    }
    // Where it is going, as applySeek keeps it: the view is placed there at
    // once, and the report of the landing corrects it.
    timeMs_ = std::max<qint64>(0, timeMs_ + deltaMs);
    coarseSeek_ = false;
    overshootRetries_ = 0;
    exactTargetMs_ = timeMs_;
    sendSeek(QString::number(deltaMs / 1000.0, 'f', 3), QStringLiteral("relative+exact"));
}

// mpv's own steps, for they also hold for a variable frame rate: forwards it
// decodes on (muted: it plays the frame), backwards it seeks (an exact seek of
// ours instead in MPEG-TS, or when mpv's step does not move). A step back
// asked for before the last one is done is dropped, so a key held down does
// not pile them up.
void MpvPlayer::stepFrame(bool forward) {
    if (!loaded_ || frameMs_ <= 0) return;   // no pictures: mpv would do nothing, and report nothing
    pause();
    if (seeking_) return;
    dragMs_ = -1;
    if (forward) {
        if (!atEof_) command({QStringLiteral("frame-step"), QStringLiteral("1"), QStringLiteral("mute")}, STEP_REPLY);
        return;
    }
    if (seekBackStep_) {
        stepBackBySeek(timeMs_);
        return;
    }
    atEof_ = false;
    coarseSeek_ = false;
    exactTargetMs_ = -1;
    backStepFromMs_ = timeMs_;
    seeking_ = true;
    seekAccepted_ = false;
    command({QStringLiteral("frame-back-step")}, ++seekSerial_);
}

void MpvPlayer::setSpeed(double rate) {
    speed_ = rate;
    setOption("speed", QString::number(rate));
}

void MpvPlayer::setVolume(int percent) {
    volume_ = std::clamp(percent, 0, 100);
    setOption("mute", QStringLiteral("no"));
    setOption("volume", QString::number(volume_));
}

void MpvPlayer::setSubtitleFile(const QString &path) {
    const bool same = path == subPath_;
    subPath_ = path;
    if (!loaded_) return;   // applied on FILE_LOADED
    if (same)
        command({QStringLiteral("sub-reload")});
    else
        command({QStringLiteral("sub-add"), path, QStringLiteral("select")});
}
