/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/media/AppMediaFile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QApplication>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

#include "app/media/AudioStreamChooser.h"
#include "app/media/MediaProbe.h"
#include "core/media/MediaCache.h"
#include "core/i18n/I18N.h"
#include "core/os/FileCommunicator.h"
#include "core/os/SystemDependent.h"
#include "core/subs/Subtitles.h"

// ---- filters ----------------------------------------------------------------------------------

namespace MediaFilters {

const QStringList &videoExtensions() {
    static const QStringList l{QStringLiteral(".avi"), QStringLiteral(".mpg"), QStringLiteral(".mpeg"), QStringLiteral(".m1v"), QStringLiteral(".m2v"),
                               QStringLiteral(".mov"), QStringLiteral(".mkv"), QStringLiteral(".ogm"), QStringLiteral(".divx"), QStringLiteral(".bin"),
                               QStringLiteral(".wmv"), QStringLiteral(".flv"), QStringLiteral(".mp4"), QStringLiteral(".m4v"), QStringLiteral(".webm"),
                               QStringLiteral(".ts"), QStringLiteral(".m2ts"), QStringLiteral(".mts"), QStringLiteral(".m2t"), QStringLiteral(".vob"),
                               QStringLiteral(".3gp"), QStringLiteral(".3g2"), QStringLiteral(".ogv"), QStringLiteral(".asf"), QStringLiteral(".rm"),
                               QStringLiteral(".rmvb"), QStringLiteral(".f4v"), QStringLiteral(".mxf"), QStringLiteral(".dv")};
    return l;
}

const QStringList &audioExtensions() {
    static const QStringList l{QStringLiteral(".wav"), QStringLiteral(".mp3"), QStringLiteral(".ogg"), QStringLiteral(".ac3"), QStringLiteral(".m4a"),
                               QStringLiteral(".flac"), QStringLiteral(".aac"), QStringLiteral(".opus"), QStringLiteral(".mka"),
                               QStringLiteral(".oga"), QStringLiteral(".wma"), QStringLiteral(".aif"), QStringLiteral(".aiff"), QStringLiteral(".alac"),
                               QStringLiteral(".mp2"), QStringLiteral(".eac3"), QStringLiteral(".dts"), QStringLiteral(".amr"), QStringLiteral(".ape"),
                               QStringLiteral(".wv"), QStringLiteral(".weba")};
    return l;
}

static bool endsWithAny(const QString &path, const QStringList &exts) {
    const QString name = QFileInfo(path).fileName().toLower();
    for (const QString &e : exts)
        if (name.endsWith(e)) return true;
    return false;
}

bool isVideo(const QString &path) { return endsWithAny(path, videoExtensions()); }
bool isAudio(const QString &path) { return endsWithAny(path, audioExtensions()); }
bool isMedia(const QString &path) { return isVideo(path) || isAudio(path); }

static QString globs(const QStringList &exts) {
    QStringList g;
    for (const QString &e : exts) g.append(QLatin1Char('*') + e);
    return g.join(QLatin1Char(' '));
}

QString videoFilter() { return __("All Video files") + QStringLiteral(" (") + globs(videoExtensions()) + QLatin1Char(')'); }
QString audioFilter() { return __("All Audio files") + QStringLiteral(" (") + globs(audioExtensions()) + QLatin1Char(')'); }
QString mediaFilter() { return __("All Media files") + QStringLiteral(" (") + globs(videoExtensions() + audioExtensions()) + QLatin1Char(')'); }

}  // namespace MediaFilters

// ---- MediaSelector ------------------------------------------------------------------------------

MediaSelector::MediaSelector(QWidget *parent) : QWidget(parent) {
    auto *lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    auto row = [&](QLineEdit *&field, QPushButton *&button, const QString &fieldTip, const QString &buttonTip) {
        auto *h = new QHBoxLayout();
        field = new QLineEdit(this);
        // A typed path is taken on Enter or when the field is left; in the
        // Flatpak only the portal's file chooser opens files.
        field->setReadOnly(SystemDependent::isFlatpak());
        field->setMinimumWidth(320);
        field->setToolTip(fieldTip);
        button = new QPushButton(__("Browse"), this);
        button->setToolTip(buttonTip);
        h->addWidget(field, 1);
        h->addWidget(button);
        lay->addLayout(h);
    };
    lay->addWidget(new QLabel(__("Use the following audio/video file"), this));
    row(vfName_, vBrowse_, __("Filename of the audio/video file. Use the \"Browse\" button to change it."), __("Change the audio/video filename"));
    lay->addSpacing(6);
    externalAudio_ = new QCheckBox(__("Use a different audio stream"), this);
    externalAudio_->setToolTip(__("Use an audio stream outside from this video file.\n(E.g. a WAV or MP3 file)"));
    lay->addWidget(externalAudio_);
    row(afName_, aBrowse_, __("Filename of the external audio file. Use the \"Browse\" button to change it."), __("Change the external audio filename"));
    // Shown only when the audio source has more than one audio stream.
    auto *sh = new QHBoxLayout();
    streamLabel_ = new QLabel(__("Audio stream:"), this);
    streamBox_ = new QComboBox(this);
    streamBox_->setToolTip(__("The audio stream that is heard, shown as the waveform and given to the external tools"));
    sh->addWidget(streamLabel_);
    sh->addWidget(streamBox_, 1);
    lay->addLayout(sh);
    connect(streamBox_, &QComboBox::activated, this, [this](int i) {
        if (!mfile_ || i < 0 || i >= shownStreams_.size()) return;
        AudioStreamChooser::choose(mfile_, shownStreams_.at(i));
    });

    // A typed path that is no file goes back to the one in use.
    connect(vfName_, &QLineEdit::editingFinished, this, [this]() {
        if (!mfile_ || vfName_->isReadOnly()) return;
        const QString typed = QDir::fromNativeSeparators(vfName_->text().trimmed());
        const QString cur = mfile_->getVideoFile() ? mfile_->getVideoFile()->getPath() : QString();
        if (QFileInfo(typed).isFile() && QFileInfo(typed).absoluteFilePath() != QFileInfo(cur).absoluteFilePath())
            mfile_->setVideoPath(QFileInfo(typed).absoluteFilePath());
        updateFiles();
    });
    connect(afName_, &QLineEdit::editingFinished, this, [this]() {
        if (!mfile_ || afName_->isReadOnly() || !afName_->isEnabled()) return;
        const QString typed = QDir::fromNativeSeparators(afName_->text().trimmed());
        const QString cur = mfile_->getAudioFile() ? mfile_->getAudioFile()->getPath() : QString();
        if (QFileInfo(typed).isFile() && QFileInfo(typed).absoluteFilePath() != QFileInfo(cur).absoluteFilePath())
            mfile_->setAudioPath(QFileInfo(typed).absoluteFilePath());
        updateFiles();
    });
    connect(vBrowse_, &QPushButton::clicked, this, [this]() {
        if (!mfile_) return;
        const QString cur = mfile_->getVideoFile() ? mfile_->getVideoFile()->getPath() : QString();
        const QString f = chooseFile(cur, MediaFilters::mediaFilter() + QStringLiteral(";;") + MediaFilters::videoFilter() + QStringLiteral(";;") + MediaFilters::audioFilter());
        if (f.isEmpty()) return;
        FileCommunicator::setDefaultDir(QFileInfo(f).path());
        mfile_->setVideoPath(f);
        updateFiles();
    });
    connect(aBrowse_, &QPushButton::clicked, this, [this]() {
        if (!mfile_) return;
        const QString cur = mfile_->getAudioFile() ? mfile_->getAudioFile()->getPath() : QString();
        const QString f = chooseFile(cur, MediaFilters::audioFilter());
        if (!f.isEmpty()) {
            mfile_->setAudioPath(f);
            FileCommunicator::setDefaultDir(QFileInfo(f).path());
        }
        updateFiles();   // even on cancel: the checkbox follows the media state
    });
    connect(externalAudio_, &QCheckBox::clicked, this, [this](bool checked) {
        if (!mfile_) return;
        if (checked)
            aBrowse_->click();
        else {
            mfile_->setAudioFileUnused();
            updateFiles();
        }
    });
}

QString MediaSelector::chooseFile(const QString &current, const QString &filter) {
    QString dir = FileCommunicator::getDefaultDirPath();
    QString start = dir;
    if (!current.isEmpty()) {
        const QFileInfo fi(current);
        if (fi.dir().exists()) dir = fi.dir().path();
        start = dir + QLatin1Char('/') + fi.fileName();
    }
    return QFileDialog::getOpenFileName(this, __("Select media"), start, filter);
}

void MediaSelector::setMediaFile(AppMediaFile *mfile) {
    mfile_ = mfile;
    updateFiles();
}

void MediaSelector::updateFiles() {
    const VideoFile *v = mfile_ ? mfile_->getVideoFile() : nullptr;
    const AudioFile *a = mfile_ ? mfile_->getAudioFile() : nullptr;
    vfName_->setText(v && v->exists() ? SystemDependent::displayPath(v->getPath()) : QString());
    const bool external = a && !a->isSameAsVideo();
    if (!external) {
        afName_->clear();
        afName_->setEnabled(false);
        externalAudio_->setChecked(false);
        aBrowse_->setEnabled(false);
    } else {
        afName_->setText(QFileInfo::exists(a->getPath()) ? SystemDependent::displayPath(a->getPath()) : QString());
        afName_->setEnabled(true);
        externalAudio_->setChecked(true);
        aBrowse_->setEnabled(true);
    }
    updateStreams();
    emit selectionChanged();
}

void MediaSelector::updateStreams() {
    shownStreams_ = mfile_ ? mfile_->audioStreams() : QList<AudioStreamInfo>();
    const AudioFile *a = mfile_ ? mfile_->getAudioFile() : nullptr;
    // Not chosen yet: what the question will preselect.
    const int current = a && a->isStreamResolved() ? a->getStream() : AudioStreamChoice::preselect(shownStreams_);
    streamBox_->clear();
    for (const AudioStreamInfo &st : shownStreams_) {
        streamBox_->addItem(st.label());
        if (st.id == current) streamBox_->setCurrentIndex(streamBox_->count() - 1);
    }
    const bool several = shownStreams_.size() > 1;
    streamLabel_->setVisible(several);
    streamBox_->setVisible(several);
}

bool MediaSelector::isValidSelection() const {
    const VideoFile *v = mfile_ ? mfile_->getVideoFile() : nullptr;
    const AudioFile *a = mfile_ ? mfile_->getAudioFile() : nullptr;
    if (!v || !v->exists()) return false;
    return !a || a->isSameAsVideo() || QFileInfo::exists(a->getPath());
}

void MediaSelector::setSelectorEnabled(bool enabled) {
    vBrowse_->setEnabled(enabled);
    vfName_->setReadOnly(!enabled || SystemDependent::isFlatpak());
    afName_->setReadOnly(!enabled || SystemDependent::isFlatpak());
    externalAudio_->setEnabled(enabled);
    const AudioFile *a = mfile_ ? mfile_->getAudioFile() : nullptr;
    aBrowse_->setEnabled(enabled && a && !a->isSameAsVideo());
}

// ---- AppMediaFile -------------------------------------------------------------------------------

AppMediaFile::AppMediaFile() = default;

AppMediaFile::AppMediaFile(const AppMediaFile &other) : MediaFile(other) {}

AppMediaFile::~AppMediaFile() {
    disconnectListener();
}

MediaSelector *AppMediaFile::selector() {
    if (!selector_) {
        selector_ = std::make_unique<MediaSelector>();
        selector_->setMediaFile(this);
    }
    return selector_.get();
}

void AppMediaFile::setSelectorEnabled(bool enabled) {
    selector()->setSelectorEnabled(enabled);
}

std::shared_ptr<VideoFile> AppMediaFile::guessVideo(const Subtitles *subs) {
    QString base = subs ? subs->getSubFile().getStrippedFile() : QString();
    if (base.isEmpty()) base = FileCommunicator::getDefaultDirPath() + __("Untitled");
    const QString placeholder = base + MediaFilters::videoExtensions().first();
    const QFileInfo bi(base);
    const QDir dir = bi.dir();
    if (!dir.exists()) return std::make_shared<VideoFile>(placeholder);
    // Longest common prefix of the lower-case names; first wins on ties.
    const QString wanted = bi.fileName().toLower();
    // Every video file of the folder is a candidate (the Java compared full
    // paths, so the directory always matched); the longest common name
    // prefix wins, the first candidate on ties.
    QString best;
    int matchcount = -1;
    for (const QFileInfo &fi : dir.entryInfoList(QDir::Files | QDir::Hidden, QDir::Name)) {
        if (!MediaFilters::isVideo(fi.fileName())) continue;
        const QString name = fi.fileName().toLower();
        int j = 0;
        while (j < wanted.length() && j < name.length() && wanted[j] == name[j]) ++j;
        if (j > matchcount) {
            matchcount = j;
            best = fi.filePath();
        }
    }
    auto v = std::make_shared<VideoFile>(best.isEmpty() ? placeholder : best);
    MediaProbe::start(v);
    return v;
}

void AppMediaFile::guessMediaFiles(const Subtitles *subs) {
    if (!video_ || !video_->exists()) {
        video_ = guessVideo(subs);
        if (!audio_ || !QFileInfo::exists(audio_->getPath())) setAudioFileUnused();
    }
    selector()->setMediaFile(this);
}

bool AppMediaFile::validateMediaFile(const Subtitles *subs, bool forceNew, QWidget *parent) {
    if (!forceNew && video_ && video_->exists()) {
        // A probe started a moment ago ("New from video") may still be running.
        MediaProbe::await(video_.get(), 10000, parent);
        return true;
    }
    auto oldVideo = video_;
    auto oldAudio = audio_;
    guessMediaFiles(subs);
    while (true) {
        QDialog dlg(parent);
        dlg.setWindowTitle(__("Select media"));
        auto *lay = new QVBoxLayout(&dlg);
        MediaSelector *sel = selector();
        sel->setParent(&dlg);
        lay->addWidget(sel);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        lay->addWidget(buttons);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        auto gate = [sel, buttons]() { buttons->button(QDialogButtonBox::Ok)->setEnabled(sel->isValidSelection()); };
        QObject::connect(sel, &MediaSelector::selectionChanged, &dlg, gate);
        sel->show();
        gate();
        const int r = dlg.exec();
        lay->removeWidget(sel);
        sel->setParent(nullptr);
        if (r != QDialog::Accepted) {
            video_ = oldVideo;
            audio_ = oldAudio;
            audioChanged();
            return false;
        }
        if (video_ && video_->exists()) break;
        QMessageBox::warning(parent, __("Error in videofile selection"), __("This file does not exist.\nPlease provide a valid file name."));
    }
    // The FPS chooser and the ASS/QuickTime writers read the probed info right after.
    MediaProbe::await(video_.get(), 10000, parent);
    return true;
}

bool AppMediaFile::equals(const AppMediaFile &o) const {
    auto same = [](const QString &a, const QString &b) { return a == b; };
    return same(video_ ? video_->getPath() : QString(), o.video_ ? o.video_->getPath() : QString()) &&
           same(audio_ ? audio_->getPath() : QString(), o.audio_ ? o.audio_->getPath() : QString());
}

void AppMediaFile::setVideoPath(const QString &path) {
    if (path.isEmpty() || !QFileInfo::exists(path)) return;
    video_ = std::make_shared<VideoFile>(path);
    MediaProbe::start(video_);
    if (!audio_ || audio_->isSameAsVideo()) setAudioFileUnused();
}

void AppMediaFile::setAudioPath(const QString &path) {
    if (path.isEmpty() || !QFileInfo::exists(path)) return;
    audio_ = std::make_shared<AudioFile>(path, video_ ? *video_ : VideoFile());
    audioChanged();
}

void AppMediaFile::setAudioFileUnused() {
    if (!video_) return;
    audio_ = std::make_shared<AudioFile>(video_->getPath(), *video_);
    audioChanged();
}

QList<AudioStreamInfo> AppMediaFile::audioStreamsOf(const QString &path) {
    return MediaProbe::infoNow(path).audioStreams;   // probed once per file version
}

QList<AudioStreamInfo> AppMediaFile::audioStreams() const {
    return audio_ ? audioStreamsOf(audio_->getPath()) : QList<AudioStreamInfo>();
}

void AppMediaFile::setAudioStream(int stream) {
    if (!audio_) return;
    if (audio_->isStreamResolved() && audio_->getStream() == stream) return;
    // A copy: a cloned document shares the old object and keeps its own choice.
    auto a = std::make_shared<AudioFile>(*audio_);
    a->setStream(stream);
    audio_ = std::move(a);
    audioChanged();
    if (audioStreamChanged_) audioStreamChanged_();
}

QString AppMediaFile::externalAudioPath() const {
    return audio_ && !audio_->isSameAsVideo() ? audio_->getPath() : QString();
}

// mpv numbers the audio tracks from 1 in their order in the file, the video's
// own first and then those of an added audio file.
QString AppMediaFile::mpvAudioTrack() const {
    if (!audio_) return QStringLiteral("auto");
    const bool external = !audio_->isSameAsVideo();
    const int before = external && video_ ? int(audioStreamsOf(video_->getPath()).size()) : 0;
    for (const AudioStreamInfo &s : audioStreams())
        if (s.id == audio_->getStream()) return QString::number(before + s.index + 1);
    // No choice made (a single stream): mpv's own pick, but an added audio file is what was asked for.
    return external ? QString::number(before + 1) : QStringLiteral("auto");
}

int AppMediaFile::audioStreamPosition() const {
    if (!audio_) return 0;
    for (const AudioStreamInfo &s : audioStreams())
        if (s.id == audio_->getStream()) return s.index;
    return 0;
}

void AppMediaFile::setNewVideoFile(const QString &path) {
    if (path.isEmpty() || !QFileInfo::exists(path)) return;
    video_ = std::make_shared<VideoFile>(path);
    MediaProbe::start(video_);
    setAudioFileUnused();
}

// Other peaks now belong to this media: the old ones are released (and
// their analysis stops if nobody else uses them). The same file changed on
// disk is another media.
void AppMediaFile::audioChanged() {
    if (peaks_ && audio_ && peaks_->identity() == AudioPeaks::identityOf(audio_->getPath(), audio_->getStream())) return;
    disconnectListener();
    peaks_.reset();
}

void AppMediaFile::disconnectListener() {
    for (const auto &c : listenerConnections_) QObject::disconnect(c);
    listenerConnections_.clear();
    // Whoever was watching this analysis hears no more of it: told now, so a
    // progress row of an audio that is gone does not stay on the screen.
    if (listener_) listener_->stopPeaks();
    listener_ = nullptr;
}

bool AppMediaFile::startPeaks(AudioPeaksListener *listener, bool analyse) {
    disconnectListener();
    if (!audio_) return false;
    // Kept since the preview was last on, but the file has changed since.
    if (peaks_ && peaks_->identity() != AudioPeaks::identityOf(audio_->getPath(), audio_->getStream())) peaks_.reset();
    if (!peaks_) peaks_ = AudioPeaks::forFile(audio_->getPath(), audio_->getStream());
    listener_ = listener;
    if (listener) {
        AudioPeaks *p = peaks_.get();
        QObject *ctx = listener->peaksContext();   // a destroyed panel receives nothing more
        listenerConnections_.append(QObject::connect(p, &AudioPeaks::started, ctx, [listener]() { listener->startPeaks(); }, Qt::QueuedConnection));
        listenerConnections_.append(QObject::connect(p, &AudioPeaks::progress, ctx, [listener](float v) { listener->updatePeaks(v); }, Qt::QueuedConnection));
        listenerConnections_.append(QObject::connect(p, &AudioPeaks::finished, ctx, [listener](bool) { listener->stopPeaks(); }, Qt::QueuedConnection));
        // Joining an analysis another window started: show its progress row too.
        if (p->isAnalysing()) listener->startPeaks();
    }
    return peaks_->start(analyse);
}

AppMediaFile::PeaksState AppMediaFile::peaksState() const {
    if (!audio_) return PeaksState::NONE;
    if (peaks_ && peaks_->isReady()) return PeaksState::READY;
    if (peaks_ && peaks_->isAnalysing()) return PeaksState::ANALYSING;
    // Only what is known already: a probe still under way (a slow share) is not waited for.
    if (const std::optional<MediaInfo> info = MediaProbe::known(audio_->getPath()); info && info->audioStreams.isEmpty()) return PeaksState::NO_AUDIO;
    if (peaks_ && peaks_->isRunning()) return PeaksState::CHECKING;
    return PeaksState::MISSING;
}

void AppMediaFile::stopPeaks() {
    disconnectListener();
    if (peaks_ && !peaks_->isReady()) peaks_.reset();
}

// Another window showing the same media keeps its analysis: this one only
// stops following it.
void AppMediaFile::cancelPeaks() {
    if (!peaks_) return;
    if (peaks_.use_count() > 1) {
        AudioPeaksListener *l = listener_;
        disconnectListener();
        peaks_.reset();
        if (l) l->stopPeaks();
        return;
    }
    peaks_->cancel();
}

std::unique_ptr<AudioPreviewData> AppMediaFile::getAudioPreview(const WaveGrid &grid) const {
    return peaks_ ? peaks_->getAudioPreview(grid) : nullptr;
}

// Key frames are collected by the audio analysis, in the same pass over the
// file. A video without audio has none, and this is intended: with no speech
// there is nothing to subtitle, so there is nothing to snap to either.
QVector<double> AppMediaFile::keyframes(double from, double to) const {
    return peaks_ ? peaks_->keyframes(from, to) : QVector<double>();
}

