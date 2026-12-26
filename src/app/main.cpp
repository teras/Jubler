/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include <QAction>
#include <QApplication>
#include <QDir>
#include <QEventLoop>
#include <QFileInfo>
#include <QFileOpenEvent>
#include <QScreen>
#include <QLibraryInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLocale>
#include <QMessageBox>
#include <QSurfaceFormat>
#include <QTextStream>
#include <QTimer>
#include <QTranslator>
#include <clocale>
#include <cstdio>
#include <cmath>
#include <exception>
#include <utility>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

#include "app/AppContext.h"
#include "app/DesktopIntegration.h"
#include "app/Theme.h"
#include "app/tools/TranslateDialogs.h"
#include "app/externals/RecipeDialogs.h"
#include "core/externals/Recipe.h"
#include "app/subdownload/PluginRegistry.h"
#include "app/update/AutoUpdater.h"
#include "app/ui/MainWindow.h"
#include "core/cmdline/CommandLine.h"
#include "core/i18n/I18N.h"
#include "core/options/JavaPrefs.h"
#include "core/options/Options.h"
#include "core/options/Prefs.h"
#include "core/os/AutoSaver.h"
#include "core/os/Debug.h"
#include "core/os/SystemDependent.h"
#include "app/Version.h"
#include "app/media/AppMediaFile.h"
#include "core/subs/SubFile.h"
#include "core/subs/Subtitles.h"

#ifdef Q_OS_WIN
// Only AttachConsole: without the GDI macros (ERROR, …) and min/max.
#define WIN32_LEAN_AND_MEAN
#define NOGDI
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cstdio>
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

// One instance per user: the real user id on Unix (the environment can be
// missing or changed), the user name on Windows.
QString instanceName() {
#ifdef Q_OS_UNIX
    return QStringLiteral("jubler-") + QString::number(getuid());
#else
    QString user = qEnvironmentVariable("USERNAME");
    if (user.isEmpty()) user = QStringLiteral("default");
    return QStringLiteral("jubler-") + user;
#endif
}

// Open every existing, readable path through the active window (into it when
// it is empty, else a new one); the running instance also raises its current
// window.
QStringList g_pendingFiles;   // arrived before the first window existed

void openFiles(const QStringList &paths) {
    if (AppContext::windows().isEmpty()) {
        g_pendingFiles += paths;   // opened once the first window is up
        return;
    }
    QStringList files;
    for (const QString &p : paths) {
        const QFileInfo fi(p);
        if (fi.exists() && fi.isFile() && fi.isReadable()) files.append(fi.absoluteFilePath());
    }
    // A video (command line, "Open with", the Finder) starts a document for it,
    // or becomes the video of the subtitles given with it.
    MainWindow *target = AppContext::currentWindow();
    if (!target || !AppContext::windows().contains(target)) target = AppContext::windows().last();
    target->openFiles(files, false);
}

void raiseCurrent() {
    MainWindow *w = AppContext::currentWindow();
    if (!w && !AppContext::windows().isEmpty()) w = AppContext::windows().last();
    if (!w) return;
    w->setWindowState((w->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    w->show();
    w->raise();
    w->activateWindow();
}

// Every uncaught exception is logged and reported; the application keeps
// running. Port of `ExceptionHandler`.
class JublerApplication : public QApplication {
public:
    using QApplication::QApplication;
    bool notify(QObject *receiver, QEvent *event) override {
        try {
            return QApplication::notify(receiver, event);
        } catch (const std::exception &e) {
            Debug::debug(e);
            QMessageBox::critical(nullptr, __("Error"),
                                  __("An unexpected error occurred:\n{0}\n\nPlease check the log file for details.", QString::fromUtf8(e.what())));
        } catch (...) {
            Debug::debug(QStringLiteral("Unexpected non-standard exception"));
            QMessageBox::critical(nullptr, __("Error"),
                                  __("An unexpected error occurred.\n\nPlease check the log file for details."));
        }
        return false;
    }
    // Files handed over by the OS ("open with", dock drop on macOS).
    bool event(QEvent *e) override {
        if (e->type() == QEvent::FileOpen) {
            // macOS hands over the files of one "open" (the Finder, "open -a")
            // as one event each: they are gathered and opened together, so a
            // video and its subtitles pair as on the command line. Out of the
            // event handler: opening a video runs an event loop.
            fileOpenBatch_.append(static_cast<QFileOpenEvent *>(e)->file());
            if (forwardWait_) {   // a second instance: they are forwarded, not opened
                forwardWait_->start(FORWARD_QUIET_MS);
                return true;
            }
            if (!fileOpenTimer_) {
                fileOpenTimer_ = new QTimer(this);
                fileOpenTimer_->setSingleShot(true);
                fileOpenTimer_->setInterval(200);
                connect(fileOpenTimer_, &QTimer::timeout, this, [this]() { openFiles(std::exchange(fileOpenBatch_, {})); });
            }
            fileOpenTimer_->start();
            return true;
        }
        return QApplication::event(e);
    }

    // A second instance started by LaunchServices ("open -n", the Finder when
    // another copy is the default handler) gets its documents as file-open
    // events once its event loop runs, never in argv. They are collected here
    // for the running instance: up to FORWARD_WAIT_MS for the first one, then
    // until none came for FORWARD_QUIET_MS (one event per file).
    QStringList collectFileOpenEvents() {
        QEventLoop loop;
        QTimer wait;
        wait.setSingleShot(true);
        connect(&wait, &QTimer::timeout, &loop, &QEventLoop::quit);
        forwardWait_ = &wait;
        wait.start(FORWARD_WAIT_MS);
        loop.exec();
        forwardWait_ = nullptr;
        return std::exchange(fileOpenBatch_, {});
    }

private:
    static constexpr int FORWARD_WAIT_MS = 1000;
    static constexpr int FORWARD_QUIET_MS = 300;
    QStringList fileOpenBatch_;
    QTimer *fileOpenTimer_ = nullptr;
    QTimer *forwardWait_ = nullptr;
};

// The standard dialog buttons (QPlatformTheme) through Jubler's own catalog:
// Qt ships no qtbase translation for some of Jubler's languages (el, sr).
class StandardButtonTranslator : public QTranslator {
public:
    using QTranslator::QTranslator;
    bool isEmpty() const override { return false; }
    QString translate(const char *context, const char *sourceText, const char *, int) const override {
        if (!context || !sourceText) return QString();
        // The colour chooser's texts, from the catalog where Jubler translates
        // them (languages Qt has no translation of); Qt's own otherwise.
        if (qstrcmp(context, "QColorDialog") == 0) {
            const QString t = QCoreApplication::translate("jubler", sourceText);
            return t == QString::fromUtf8(sourceText) ? QString() : t;
        }
        // macOS names Discard "Don't Save" under its own context (QCocoaTheme::standardButtonText).
        if (qstrcmp(context, "QPlatformTheme") != 0 && qstrcmp(context, "QCocoaTheme") != 0) return QString();
        const QString plain = QString::fromUtf8(sourceText).remove(QLatin1Char('&'));
        const QString t = QCoreApplication::translate("jubler", plain.toUtf8().constData());
        return t == plain ? QString() : t;
    }
};

// Listed for the catalog (the texts QPlatformTheme asks for).
[[maybe_unused]] const char *const STANDARD_BUTTONS[] = {N__("OK"), N__("Save"), N__("Save All"), N__("Open"), N__("Yes"), N__("Yes to All"), N__("No"),
                                                         N__("No to All"), N__("Abort"), N__("Retry"), N__("Ignore"), N__("Close"), N__("Cancel"),
                                                         N__("Discard"), N__("Don't Save"), N__("Help"), N__("Apply"), N__("Reset"), N__("Restore Defaults")};

bool loadJublerCatalog(QTranslator &t, const QLocale &locale) {
    // A jubler_<lang>.qm next to the binary (i18n/) wins over the embedded one,
    // so translators can try their work without rebuilding.
    return t.load(locale, QStringLiteral("jubler"), QStringLiteral("_"), QCoreApplication::applicationDirPath() + QStringLiteral("/i18n"))
        || t.load(locale, QStringLiteral("jubler"), QStringLiteral("_"), QStringLiteral(":/i18n"));
}

// The interface language when none is chosen: the first of the user's
// preferred languages that Jubler speaks. English, the source language, has
// no catalog, so asking for all of them at once (QTranslator::load with the
// system locale) would skip it and take the next one (en-US, el-GR: Greek).
QLocale automaticUiLocale() {
    for (const QString &tag : QLocale::system().uiLanguages()) {
        const QLocale candidate(tag);
        if (candidate.language() == QLocale::English || candidate.language() == QLocale::C) return QLocale(QLocale::English);
        QTranslator probe;
        if (loadJublerCatalog(probe, candidate)) return candidate;
    }
    return QLocale(QLocale::English);
}

// Callable again (after a preferences migration): replaces the translators it installed.
void installTranslations(QCoreApplication &app) {
    static QList<QTranslator *> installed;
    for (QTranslator *t : std::as_const(installed)) {
        app.removeTranslator(t);
        delete t;
    }
    installed.clear();
    const QString pref = Options::getLanguage();
    const bool automatic = pref.isEmpty() || pref == QLatin1String("auto");
    const QLocale locale = automatic ? automaticUiLocale() : QLocale(pref);
    // A chosen language is Qt's default locale too (formats, dialogs); the
    // automatic one keeps the system's formats. The C library's numeric
    // locale stays "C" for libmpv.
    QLocale::setDefault(automatic ? QLocale::system() : locale);
    auto *qt = new QTranslator(&app);
    installed.append(qt);
    if (qt->load(locale, QStringLiteral("qtbase"), QStringLiteral("_"), QLibraryInfo::path(QLibraryInfo::TranslationsPath))) app.installTranslator(qt);
    auto *own = new QTranslator(&app);
    installed.append(own);
    if (locale.language() != QLocale::English && loadJublerCatalog(*own, locale)) app.installTranslator(own);
    auto *buttons = new StandardButtonTranslator(&app);   // installed last: asked first
    installed.append(buttons);
    app.installTranslator(buttons);
}

// The program arguments. On Windows `argv` is in the ANSI code page, where
// every character outside it is already a '?': the UTF-16 command line is
// split instead, by the same rules.
QStringList programArguments(int argc, char *argv[]) {
    QStringList args;
#ifdef Q_OS_WIN
    int count = 0;
    if (LPWSTR *wide = CommandLineToArgvW(GetCommandLineW(), &count)) {
        for (int i = 1; i < count; ++i) args.append(QString::fromWCharArray(wide[i]));
        LocalFree(wide);
        return args;
    }
#endif
    for (int i = 1; i < argc; ++i) args.append(QString::fromLocal8Bit(argv[i]));
    return args;
}

// The second launch hands its files over as UTF-8 lines and disconnects; they
// are opened once everything has arrived, outside the socket's signal
// handlers: opening a video runs an event loop, during which the socket
// finishes and is deleted.
void acceptForwardedFiles(QLocalSocket *s) {
    auto data = std::make_shared<QByteArray>();
    auto done = std::make_shared<bool>(false);
    auto finish = [s, data, done]() {
        if (*done) return;
        *done = true;
        *data += s->readAll();
        s->deleteLater();
        const QStringList lines = QString::fromUtf8(*data).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QTimer::singleShot(0, qApp, [lines]() {
            if (!lines.isEmpty()) openFiles(lines);
            raiseCurrent();
        });
    };
    QObject::connect(s, &QLocalSocket::readyRead, s, [s, data]() { *data += s->readAll(); });
    QObject::connect(s, &QLocalSocket::disconnected, s, finish);
    if (s->state() == QLocalSocket::UnconnectedState) finish();   // gone before we looked
}

}  // namespace

int main(int argc, char *argv[]) {
    const QStringList args = programArguments(argc, argv);

    if (CommandLine::isCommandLineInvocation(args)) {
#ifdef Q_OS_WIN
        // A GUI program has no console of its own: the command line writes to
        // the one it was started from — unless its output already goes
        // somewhere (a pipe, a file), which it keeps.
        const HANDLE stdOut = GetStdHandle(STD_OUTPUT_HANDLE);
        if ((stdOut == nullptr || stdOut == INVALID_HANDLE_VALUE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
            std::freopen("CONOUT$", "w", stdout);
            std::freopen("CONOUT$", "w", stderr);
        }
        // The output is UTF-8: a console shows it as such (file names, plugin
        // texts) only in code page 65001, given back to it at the end.
        struct ConsoleCodePage {
            UINT before = GetConsoleOutputCP();
            ConsoleCodePage() { if (before) SetConsoleOutputCP(CP_UTF8); }
            ~ConsoleCodePage() { if (before) SetConsoleOutputCP(before); }
        } consoleCodePage;
#endif
        QCoreApplication app(argc, argv);
        // Start-up diagnostics (plugins found, ...) reach the console only with --debug.
        bool debug = false;
        CommandLine::guiFiles(args, &debug);
        Debug::setConsole(debug);
        // Plain lines on standard output, as the command line's own (CommandLine::run).
        Debug::setConsoleWriter([](const QString &line) {
            std::fprintf(stdout, "%s\n", line.toUtf8().constData());
            std::fflush(stdout);
        });
        std::setlocale(LC_NUMERIC, "C");
        QCoreApplication::setApplicationName(QStringLiteral("Jubler"));
        QCoreApplication::setApplicationVersion(Version::current());
        Options::load();
        installTranslations(app);
        PluginRegistry::discover(false);   // plugin command-line tools and formats
        int rc;
        {
            QTextStream out(stdout), err(stderr);
            rc = CommandLine::run(args, out, err);
        }   // flushed while the console still has the UTF-8 code page
        return rc;
    }

#ifdef Q_OS_LINUX
    // The AppImage carries Qt's GTK theme (GNOME and the GTK desktops use it by
    // themselves) but not KDE's: on KDE its dialogs come from the desktop
    // through the portal (as the Java's did), unless the user chose a theme.
    if (!qEnvironmentVariableIsEmpty("APPIMAGE") && !qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME")
        && qEnvironmentVariable("XDG_CURRENT_DESKTOP").split(QLatin1Char(':')).contains(QStringLiteral("KDE"), Qt::CaseInsensitive))
        qputenv("QT_QPA_PLATFORMTHEME", "xdgdesktopportal");
#endif
    // The UI scaling preference must reach Qt before the application exists.
    QCoreApplication::setApplicationName(QStringLiteral("Jubler"));
    QCoreApplication::setApplicationVersion(Version::current());
    const bool firstRun = !Prefs::storeExists();
    Options::load();
    const float scaling = Options::getScaling();
    if (scaling > 0 && std::abs(scaling - 1.0f) >= 0.005f && !qEnvironmentVariableIsSet("QT_SCALE_FACTOR"))
        qputenv("QT_SCALE_FACTOR", QByteArray::number(double(scaling)));

    // The GL context libmpv renders into (set before the application exists).
    QSurfaceFormat fmt = QSurfaceFormat::defaultFormat();
    fmt.setSwapInterval(1);
    fmt.setAlphaBufferSize(0);
#ifdef Q_OS_MACOS
    // Without a core profile macOS gives OpenGL 2.1, and mpv turns its
    // scalers off ("GLSL version too old"). Every Mac on macOS 12 has 3.2 core.
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setVersion(3, 2);
#endif
    QSurfaceFormat::setDefaultFormat(fmt);
    JublerApplication app(argc, argv);
    // libmpv parses numbers with the C locale; Qt may have switched it.
    std::setlocale(LC_NUMERIC, "C");
    QApplication::setApplicationDisplayName(QStringLiteral("Jubler"));
    QApplication::setDesktopFileName(QStringLiteral("com.panayotis.jubler"));
    // Single instance: hand the file list to the running instance and exit.
    {
        QLocalSocket probe;
        probe.connectToServer(instanceName());
        if (probe.waitForConnected(500)) {
            QStringList files = CommandLine::guiFiles(args);
#ifdef Q_OS_MACOS
            // A launch with files in argv is a command line, not LaunchServices.
            if (files.isEmpty()) files = app.collectFileOpenEvents();
#endif
            QStringList absolute;
            for (const QString &a : std::as_const(files)) absolute.append(QFileInfo(a).absoluteFilePath());
            probe.write((absolute.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8());
            probe.flush();
            probe.waitForBytesWritten(1000);
            probe.disconnectFromServer();
            return 0;
        }
    }
    Debug::init();
    if (const QScreen *screen = QGuiApplication::primaryScreen()) {
        const double using_ = screen->devicePixelRatio();
        Debug::debug(QStringLiteral("UI scaling: screen %1 dpi, system %2, extra zoom %3, using %4")
                         .arg(qRound(screen->physicalDotsPerInch()))
                         .arg(using_ / qEnvironmentVariable("QT_SCALE_FACTOR", QStringLiteral("1")).toDouble())
                         .arg(double(Options::getScaling()))
                         .arg(using_));
    }
    Theme::applyVariation(int(Options::getThemeVariation()));
    installTranslations(app);
    app.setWindowIcon(Theme::windowIcon());
    RecipeUi::installSecretPrompts();
    RecipeResolver::startLoginShellProbe();
    PluginRegistry::discover();

    auto *server = new QLocalServer(&app);
    server->setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(instanceName());
    if (server->listen(instanceName())) {
        QObject::connect(server, &QLocalServer::newConnection, &app, [server]() {
            while (QLocalSocket *s = server->nextPendingConnection())
                acceptForwardedFiles(s);
        });
    } else
        Debug::debug(QStringLiteral("Single-instance server unavailable: ") + server->errorString());

    // First run: offer the preferences of the Java Jubler, if it was used here.
    if (firstRun) {
        const QMap<QString, QString> java = JavaPrefs::readNativeStore();
        if (!java.isEmpty()
            && QMessageBox::question(nullptr, __("Import from Java Jubler"),
                                     __("Preferences of the older, Java based, Jubler were found.\nDo you want to use them in this version?"))
                   == QMessageBox::Yes) {
            JavaPrefs::apply(java);
            Options::load();
            Theme::applyVariation(int(Options::getThemeVariation()));
            installTranslations(app);
            if (std::abs(Options::getScaling() - scaling) >= 0.005f)
                QMessageBox::information(nullptr, __("Import from Java Jubler"), __("The interface scaling will be applied the next time Jubler starts."));
        }
        Prefs::set(QStringLiteral("system.javaprefs.asked"), true);   // never ask again, whatever the answer
    }

    auto *first = new MainWindow();
    first->show();
    // Files from the command line, then the recovered autosaves.
    QTimer::singleShot(0, &app, [files = CommandLine::guiFiles(args), first]() {
        TranslateUi::migrateLegacyKeys(first);
        const QList<PluginRegistry::PluginInfo> fresh = PluginRegistry::newPlugins();
        if (!fresh.isEmpty()) {
            QString msg = __("New plugins were found but not loaded yet:");
            for (const auto &p : fresh) msg += QStringLiteral("\n  • ") + p.name;
            msg += QStringLiteral("\n\n") + __("To use them, enable them in Preferences → Plugins and restart Jubler.");
            QMessageBox::information(first, __("New plugins found"), msg);
        }
        openFiles(files + std::exchange(g_pendingFiles, {}));
        openFiles(AutoSaver::getAutoSaveListOnLoad());
        AutoUpdater::checkAtStartup();
        DesktopIntegration::registerAppImage();
        AutoSaver::launch([]() {
            QList<AutoSaver::Candidate> out;
            for (MainWindow *w : AppContext::windows())
                if (w->isUnsaved() && !w->isEmptyContent() && w->getSubtitles())
                    out.append({w->getSubtitles(), QFileInfo(w->getSubtitles()->getSubFile().getSaveFile()).fileName(),
                                w->getSubtitles()->getSubFile().getSaveFile()});
            return out;
        });
    });
    // Development aid: JUBLER_SCREENSHOT=<png> grabs the first window after
    // three seconds and quits (works with QT_QPA_PLATFORM=offscreen).
    // JUBLER_VIDEO=<file> attaches a video first, JUBLER_ACTIONS=<names> triggers
    // named menu actions (comma separated) one second after start, or
    // JUBLER_ACTIONS_DELAY ms later (or "NAME@ms" each). JUBLER_WINDOW=<w>x<h> sizes the window
    // (the offscreen platform gives a small screen).
    const QString shot = qEnvironmentVariable("JUBLER_SCREENSHOT");
    if (!shot.isEmpty()) {
        QTimer::singleShot(1000, &app, []() {
            if (AppContext::windows().isEmpty()) return;
            MainWindow *w = AppContext::windows().first();
            if (const QString size = qEnvironmentVariable("JUBLER_WINDOW"); size.contains(QLatin1Char('x'))) {
                const QStringList wh = size.split(QLatin1Char('x'));
                w->resize(wh.at(0).toInt(), wh.at(1).toInt());   // offscreen: the screen is 800x600
            }
            const QString video = qEnvironmentVariable("JUBLER_VIDEO");
            if (!video.isEmpty()) { w->getMediaFile()->setNewVideoFile(video); w->mediaChanged(); }
            // "TPE,TPP" fires JUBLER_ACTIONS_DELAY ms after the start; "TPE@2000,TPP@6000"
            // gives each its own moment (a media needs seconds to settle).
            const int common = qEnvironmentVariableIntValue("JUBLER_ACTIONS_DELAY");
            for (const QString &item : qEnvironmentVariable("JUBLER_ACTIONS").split(QLatin1Char(','), Qt::SkipEmptyParts)) {
                const QString name = item.section(QLatin1Char('@'), 0, 0);
                const int at = item.contains(QLatin1Char('@')) ? item.section(QLatin1Char('@'), 1).toInt() : common;
                QTimer::singleShot(at, w, [w, name]() {
                    if (auto *a = w->findChild<QAction *>(name)) a->trigger();
                });
            }
        });
        QTimer::singleShot(qEnvironmentVariableIntValue("JUBLER_SCREENSHOT_DELAY") > 0 ? qEnvironmentVariableIntValue("JUBLER_SCREENSHOT_DELAY") : 3000, &app, [shot]() {
            QWidget *target = QApplication::activeWindow();
            if (!target && !AppContext::windows().isEmpty()) target = AppContext::windows().first();
            if (target) target->grab().save(shot);
            QApplication::exit(0);
        });
    }
    const int rc = app.exec();
    return rc;
}
