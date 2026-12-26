/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include <QPointer>
#include <QFutureWatcher>
#include <QShortcut>
#include <QRegularExpression>
#include <QProgressDialog>
#include <QtConcurrent>
#include <atomic>

#include "app/DroppedFiles.h"
#include "app/ui/MainWindow.h"

#include <QAction>
#include <QApplication>
#include <QWindow>
#include <QMouseEvent>
#include <QMimeData>
#include <QDropEvent>
#include <QDragEnterEvent>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QHeaderView>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QSplitter>
#include <QStackedWidget>
#include <QToolBar>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>
#include <QWindowStateChangeEvent>

#include "app/AppContext.h"
#include "app/Theme.h"
#include "app/dialogs/AboutDialog.h"
#include "app/dialogs/EncodingBar.h"
#include "app/dialogs/InformationDialog.h"
#include "app/dialogs/PasterDialog.h"
#include "app/dialogs/QualityDialog.h"
#include "app/dialogs/ReplaceDialog.h"
#include "app/dialogs/SubFileDialog.h"
#include "app/dialogs/TimeSelectionDialogs.h"
#include "app/externals/RecipeDialogs.h"
#include "app/media/EmbeddedSubtitles.h"
#include "app/media/MediaProbe.h"
#include "app/media/AppMediaFile.h"
#include "app/media/AudioStreamChooser.h"
#include "app/media/SubPreview.h"
#include "app/options/PreferencesDialog.h"
#include "app/tools/ToolRunner.h"
#include "app/update/AutoUpdater.h"
#include "app/ui/CelebrationPanel.h"
#include "app/ui/SubtitleTableModel.h"
#include "app/ui/SubtitleTableView.h"
#include "core/i18n/I18N.h"
#include "core/plugins/PluginHost.h"
#include "core/options/AutoSaveOptions.h"
#include "core/options/Options.h"
#include "core/os/AutoSaver.h"
#include "core/os/Debug.h"
#include "core/os/FileCommunicator.h"
#include "core/os/SystemDependent.h"
#include "core/tools/CoreTools.h"

namespace {
constexpr double NEW_SUB_DURATION = 2.0;   // seconds
constexpr double NEW_SUB_GAP = 0.0;
// A menu item that is not a command of the shortcuts page: the recent files
// (their Ctrl+1..9 come with the list) and the help links. As the Java.
const QString IGNORED = QStringLiteral("ignore");
}  // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent), undo_(this) {
    init();
}

MainWindow::MainWindow(std::unique_ptr<Subtitles> data) : QMainWindow(nullptr), undo_(this) {
    init();
    show();
    setSubs(std::move(data));
}

MainWindow::~MainWindow() = default;

void MainWindow::init() {
    setAttribute(Qt::WA_DeleteOnClose, false);
    AppContext::setCurrentWindow(this);
    mfile_ = std::make_unique<AppMediaFile>();
    setWindowIcon(Theme::windowIcon());
    setWindowTitle(QStringLiteral("Jubler"));
    setUnifiedTitleAndToolBarOnMac(true);
    model_ = new SubtitleTableModel(this);
#ifdef Q_OS_MACOS
    menus_ = menuBar();   // the screen menu bar
#else
    // The menus are shown as icon buttons in the toolbar's row (the window
    // keeps its native title bar); this menu bar only owns them and is never
    // shown. The window's own menu bar is an empty hidden placeholder: styles
    // such as Breeze call QMainWindow::menuBar() while polishing, which would
    // otherwise create a visible empty one.
    menus_ = new QMenuBar(this);
    menus_->setNativeMenuBar(false);   // never the Plasma global menu (as the Java)
    menus_->hide();
    auto *placeholder = new QMenuBar(this);
    placeholder->setNativeMenuBar(false);
    setMenuBar(placeholder);
    placeholder->hide();
#endif
    buildToolbar();
    buildLayout();
    buildMenus();
    buildPopup();
    ToolRunner::registerMenus(this, toolsMenu_, deleteMenu_, markMenu_, styleMenu_);
    addPluginTools();
    rebuildExternalsMenu();
    subeditor_->setToolsLocked(false);
    enablePreview(false);
    setPreviewOrientation(AutoSaveOptions::getPreviewOrientation());
    applyShortcuts();
    AppContext::putWindowPosition(this);
    resize(std::max(width(), AppContext::DEFAULT_WIDTH), std::max(height(), AppContext::DEFAULT_HEIGHT));
    if (!AppContext::celebrationShown()) {
        AppContext::setCelebrationShown();
        showCelebration();
    }
    setDoText(QString(), true);
    setDoText(QString(), false);
    showInfo();
    for (const auto &l : PluginHost::eventListeners()) {
        try {
            l->windowCreated(this);
        } catch (...) {
            Debug::debug(QStringLiteral("A plugin failed while a window was created"));
        }
    }
}

// Runs `call` for every plugin listener on the current document (stops at
// the first false). Changes a listener makes become one undo step.
bool MainWindow::dispatchPluginEvent(const std::function<bool(jubler::EventListener &, jubler::Document &)> &call) {
    if (!subs_ || PluginHost::eventListeners().isEmpty() || inPluginEvent_) return true;
    inPluginEvent_ = true;
    const QPointer<MainWindow> self(this);
    const QList<SubEntryPtr> selected = getSelectedSubs();
    auto snapshot = std::make_unique<UndoEntry>(*subs_, __("Plugin changes"));
    PluginDocument doc(*subs_, getSelectedRows(), mediaPath());
    bool ok = true;
    for (const auto &l : PluginHost::eventListeners()) {
        try {
            if (!call(*l, doc)) ok = false;
        } catch (...) {
            Debug::debug(QStringLiteral("A plugin event listener failed"));
        }
        if (!self) return false;   // a listener closed the window
        if (!ok) break;
    }
    if (doc.changed()) {
        undo_.addUndo(std::move(snapshot));
        tableHasChanged(selected);
    }
    inPluginEvent_ = false;
    return ok;
}

// Java String.trim(): only characters up to U+0020 (Qt's trimmed() also
// strips no-break and other Unicode spaces).
QString javaTrim(const QString &s) {
    int a = 0, b = int(s.size());
    while (a < b && s.at(a).unicode() <= 0x20) ++a;
    while (b > a && s.at(b - 1).unicode() <= 0x20) --b;
    return s.mid(a, b - a);
}

// ---- plugins ------------------------------------------------------------------------------------

// The plugins' tools, in the Tools menu before Preview/Externals.
void MainWindow::addPluginTools() {
    const auto &tools = PluginHost::tools();
    if (tools.isEmpty()) return;
    QAction *before = previewMenu_->menuAction();
    toolsMenu_->insertSeparator(before);
    for (const auto &tool : tools) {
        QString id = tool->id();
        id.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_]")), QStringLiteral("_"));
        QAction *a = addMenuAction(toolsMenu_, tool->menuText(), QStringLiteral("PLG_") + id, QKeySequence(), [this, tool]() { runPluginTool(tool); }, true);
        toolsMenu_->removeAction(a);
        toolsMenu_->insertAction(before, a);
    }
}

QString MainWindow::mediaPath() const {
    const VideoFile *v = mfile_ ? mfile_->getVideoFile() : nullptr;
    return v && v->exists() ? v->getPath() : QString();
}

// One undo step when the tool changed the document.
void MainWindow::runPluginTool(const std::shared_ptr<jubler::Tool> &tool) {
    if (!subs_) return;
    const QList<SubEntryPtr> selected = getSelectedSubs();
    auto snapshot = std::make_unique<UndoEntry>(*subs_, tool->menuText());
    PluginDocument doc(*subs_, getSelectedRows(), mediaPath());
    const QPointer<MainWindow> self(this);
    bool changed = false;
    try {
        changed = tool->run(doc, this);
    } catch (...) {
        Debug::debug(QStringLiteral("The plugin tool %1 failed").arg(tool->menuText()));
    }
    if (!self || !subs_) return;
    if (changed || doc.changed()) {
        undo_.addUndo(std::move(snapshot));
        tableHasChanged(selected);
    }
}

// ---- construction --------------------------------------------------------------------

void MainWindow::buildToolbar() {
    toolbar_ = addToolBar(QStringLiteral("Jubler"));
    toolbar_->setMovable(false);
    toolbar_->setFloatable(false);
    toolbar_->setIconSize(Theme::naturalSize(QStringLiteral("new")));   // the SVGs' own size (32), as the Java
    toolbar_->layout()->setSpacing(2);   // room between the tight buttons
#ifndef Q_OS_MACOS
    menuAnchor_ = toolbar_->addSeparator();   // the menu buttons go in front of it (buildMenus)
#endif
    auto tb = [&](const QString &icon, const QString &tip, std::function<void()> fn, bool enabled = true) {
        QAction *a = toolbar_->addAction(Theme::icon(icon), tip);
        a->setToolTip(tip);
        // Tight around the icon, as the Java's toolbar buttons (3 px margins).
        if (QWidget *b = toolbar_->widgetForAction(a)) b->setFixedSize(toolbar_->iconSize() + QSize(6, 6));
        a->setEnabled(enabled);
        connect(a, &QAction::triggered, this, [fn]() { fn(); });
        return a;
    };
    tb(QStringLiteral("new"), __("New"), [this]() { fileNew(); });
    tb(QStringLiteral("load"), __("Load"), [this]() { fileOpen(); });
    tbSave_ = tb(QStringLiteral("save"), __("Save"), [this]() { fileSave(); }, false);
    toolbar_->addSeparator();
    tbEncoding_ = tb(QStringLiteral("geardocument"), __("Encoding, frame rate and subtitle format"), [this]() { toggleEncodingBar(); }, false);
    tbEncoding_->setCheckable(true);
    tbInfo_ = tb(QStringLiteral("info"), __("Project Information"), [this]() { fileInformation(); }, false);
    tbQuality_ = tb(QStringLiteral("quality"), __("Quality configuration"), [this]() { fileQuality(); }, false);
    toolbar_->addSeparator();
    tbCut_ = tb(QStringLiteral("cut"), __("Cut"), [this]() { editCut(); }, false);
    tbCopy_ = tb(QStringLiteral("copy"), __("Copy"), [this]() { editCopy(); }, false);
    tbPaste_ = tb(QStringLiteral("paste"), __("Paste"), [this]() { editPaste(); }, false);
    toolbar_->addSeparator();
    tbUndo_ = tb(QStringLiteral("undo"), __("Undo"), [this]() { undoRedo(true); }, false);
    tbRedo_ = tb(QStringLiteral("redo"), __("Redo"), [this]() { undoRedo(false); }, false);
    toolbar_->addSeparator();
    tbSort_ = tb(QStringLiteral("sort"), __("Sort subtitles"), [this]() { sortAll(); }, false);
    toolbar_->addSeparator();
    tbPreview_ = tb(QStringLiteral("previewc"), __("Enable preview"), [this]() { enablePreview(tbPreview_->isChecked()); }, false);
    tbPreview_->setCheckable(true);
    // Right-click on the preview button: bring the selected row into view.
    if (auto *pb = qobject_cast<QToolButton *>(toolbar_->widgetForAction(tbPreview_))) {
        pb->setContextMenuPolicy(Qt::CustomContextMenu);
        pb->setToolTip(__("Enable preview") + QStringLiteral("\n") + __("Right mouse click to bring selected row into view"));
        connect(pb, &QToolButton::customContextMenuRequested, this, [this](const QPoint &) { bringSelectedRowIntoView(getSelectedRowIdx()); });
    }
    tbOrientation_ = tb(QStringLiteral("turndown"), __("Change orientation of Preview panel"), [this]() {
        const bool horizontal = AutoSaveOptions::getPreviewOrientation();
        setPreviewOrientation(!horizontal);
    }, false);
    // "New version!" at the right end of the same row, in a toolbar of its own
    // that never shrinks: when the row is short of room the main toolbar folds
    // its last buttons into its "›" menu instead of hiding the announcement.
    newsBar_ = addToolBar(QStringLiteral("JublerNews"));
    newsBar_->setMovable(false);
    newsBar_->setFloatable(false);
    newsBar_->setIconSize(toolbar_->iconSize());
    auto *spacer = new QWidget(newsBar_);
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    newsBar_->addWidget(spacer);
    tbNewVersion_ = newsBar_->addAction(Theme::icon(QStringLiteral("newversion")), __("New version!"));
    tbNewVersion_->setToolTip(__("New version is available"));
    connect(tbNewVersion_, &QAction::triggered, this, [this]() { if (newVersionCb_) newVersionCb_(this); });
    if (auto *nb = qobject_cast<QToolButton *>(newsBar_->widgetForAction(tbNewVersion_)))
        nb->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    newsBar_->hide();
}

void MainWindow::buildLayout() {
    basicPanel_ = new QWidget(this);
    auto *bl = new QVBoxLayout(basicPanel_);
    bl->setContentsMargins(0, 0, 0, 0);
    bl->setSpacing(0);
    // A box of its own around a panel whose visibility other code decides:
    // the maximized video hides the box and leaves that decision alone.
    auto box = [this](QWidget *panel) {
        auto *b = new QWidget(basicPanel_);
        auto *l = new QVBoxLayout(b);
        l->setContentsMargins(0, 0, 0, 0);
        l->addWidget(panel);
        return b;
    };
    encodingBar_ = new EncodingBar(basicPanel_);
    encodingBar_->hide();
    connect(encodingBar_, &EncodingBar::reloadRequested, this, &MainWindow::reloadFromBar);
    connect(encodingBar_, &EncodingBar::formatSelected, this, &MainWindow::applyFormatFromBar);
    connect(encodingBar_, &EncodingBar::mediaChanged, this, &MainWindow::mediaChanged);
    connect(encodingBar_, &EncodingBar::importRequested, this, &MainWindow::importFromBar);
    encodingBox_ = box(encodingBar_);
    bl->addWidget(encodingBox_);

    table_ = new SubtitleTableView(basicPanel_);
    table_->setModel(model_);
    table_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table_, &QWidget::customContextMenuRequested, this, [this](const QPoint &p) { popup_->exec(table_->viewport()->mapToGlobal(p)); });
    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this]() {
        if (!ignoreTableSelections_ && table_->selectionModel()->hasSelection())
            displaySubData(true);   // the user moved the selection
        dispatchPluginEvent([](jubler::EventListener &l, jubler::Document &d) { l.selectionChanged(d); return true; });
    });
    connect(table_, &SubtitleTableView::filesDropped, this, &MainWindow::openDroppedFiles);
    // Clicking the selected row again brings the preview (and the video) back to it.
    connect(table_, &SubtitleTableView::selectedRowClicked, this, [this](int) {
        if (preview_->isPreviewEnabled()) preview_->subsHaveChanged(getSelectedRows(), true);
    });

    preview_ = new SubPreview(this, basicPanel_);
    splitter_ = new QSplitter(AutoSaveOptions::getPreviewOrientation() ? Qt::Vertical : Qt::Horizontal, basicPanel_);
    splitter_->addWidget(preview_);
    splitter_->addWidget(table_);
    splitter_->setStretchFactor(0, 1);
    splitter_->setStretchFactor(1, 1);

    centerStack_ = new QStackedWidget(basicPanel_);
    centerStack_->addWidget(splitter_);
    bl->addWidget(centerStack_, 1);

    subEditP_ = new QWidget(basicPanel_);
    auto *sl = new QVBoxLayout(subEditP_);
    sl->setContentsMargins(0, 0, 0, 0);
    subeditor_ = new SubEditor(this, subEditP_);
    makeDraggable(toolbar_);
    makeDraggable(subeditor_->stylePanel());
    sl->addWidget(subeditor_);
    subEditBox_ = box(subEditP_);
    bl->addWidget(subEditBox_);
    setCentralWidget(basicPanel_);
    setAcceptDrops(true);
}

QAction *MainWindow::addMenuAction(QMenu *menu, const QString &text, const QString &name, const QKeySequence &key, std::function<void()> fn, bool enabledAtStart) {
    QAction *a = menu->addAction(text);
    if (!key.isEmpty()) a->setShortcut(key);
    a->setShortcutContext(Qt::WindowShortcut);
    a->setEnabled(enabledAtStart);
    a->setObjectName(name);
    if (!name.isEmpty() && !name.startsWith(QLatin1String("ignore"), Qt::CaseInsensitive)) namedActions_.insert(name, a);
    connect(a, &QAction::triggered, this, [fn]() { fn(); });
    return a;
}

void MainWindow::buildMenus() {
    QMenu *file = menus_->addMenu(__("&File"));
    QMenu *newM = file->addMenu(__("New..."));
    addMenuAction(newM, __("File"), QStringLiteral("FNF"), QKeySequence(Qt::CTRL | Qt::Key_N), [this]() { fileNew(); }, true);
    actChild_ = addMenuAction(newM, __("Child"), QStringLiteral("FNC"), QKeySequence(), [this]() { fileNewChild(); });
    // A subtitle file or a video (its subtitles are offered on the bar).
    addMenuAction(file, __("Open..."), QStringLiteral("FOP"), QKeySequence(Qt::CTRL | Qt::Key_O), [this]() { fileOpen(); }, true);
    actRevert_ = addMenuAction(file, __("Revert"), QStringLiteral("FRE"), QKeySequence(), [this]() { fileRevert(); });
    recentMenu_ = file->addMenu(__("Recent files"));
    actSave_ = addMenuAction(file, __("Save"), QStringLiteral("FSV"), QKeySequence(Qt::CTRL | Qt::Key_S), [this]() { fileSave(); });
    actSaveAs_ = addMenuAction(file, __("Save as..."), QStringLiteral("FSA"), QKeySequence(), [this]() { fileSaveAs(); });
    addMenuAction(file, __("Close"), QStringLiteral("FCL"), QKeySequence(Qt::CTRL | Qt::Key_W), [this]() { closeWindow(true, true); }, true);
    file->addSeparator();
    actInfo_ = addMenuAction(file, __("Information"), QStringLiteral("FIN"), QKeySequence(Qt::CTRL | Qt::Key_I), [this]() { fileInformation(); });
    actQuality_ = addMenuAction(file, __("Quality"), QStringLiteral("FQO"), QKeySequence(Qt::CTRL | Qt::Key_U), [this]() { fileQuality(); });
    // On macOS Qt moves these into the application menu (menu roles), so Cmd+Q
    // still goes through fileQuit and its unsaved check.
    addMenuAction(file, __("Preferences"), QStringLiteral("FPR"), QKeySequence(Qt::CTRL | Qt::Key_Comma), [this]() { filePreferences(); }, true)
        ->setMenuRole(QAction::PreferencesRole);
    addMenuAction(file, __("Quit"), QStringLiteral("FQU"), QKeySequence(Qt::CTRL | Qt::Key_Q), [this]() { fileQuit(); }, true)
        ->setMenuRole(QAction::QuitRole);

    QMenu *edit = menus_->addMenu(__("&Edit"));
    auto ed = [&](QMenu *m, const QString &text, const QString &name, const QKeySequence &key, std::function<void()> fn) {
        QAction *a = addMenuAction(m, text, name, key, fn);
        if (m == edit) editMenuActs_.append(a);
        return a;
    };
    ed(edit, __("Cut subtitles"), QStringLiteral("ECU"), QKeySequence(), [this]() { editCut(); });
    ed(edit, __("Copy subtitles"), QStringLiteral("ECO"), QKeySequence(), [this]() { editCopy(); });
    ed(edit, __("Paste subtitles"), QStringLiteral("EPA"), QKeySequence(), [this]() { editPaste(); });
    ed(edit, __("Paste special"), QStringLiteral("EPS"), QKeySequence(), [this]() { editPasteSpecial(); });
    edit->addSeparator();
    deleteMenu_ = edit->addMenu(__("Delete..."));
    editSubmenus_.append(deleteMenu_);
    // A combination, not plain Delete: selecting a row puts the focus in the
    // text editor, where Delete edits the text. Ctrl is Cmd on macOS.
#ifdef Q_OS_MACOS
    const QKeySequence deleteRowsKey(Qt::CTRL | Qt::SHIFT | Qt::Key_Backspace);
#else
    const QKeySequence deleteRowsKey(Qt::CTRL | Qt::SHIFT | Qt::Key_Delete);
#endif
    ed(deleteMenu_, __("Selected subtitles"), QStringLiteral("EDR"), deleteRowsKey, [this]() { if (!getSelectedRows().isEmpty()) editDeleteSelected(); });
    ed(deleteMenu_, __("Empty Lines"), QStringLiteral("EDE"), QKeySequence(), [this]() { editDeleteEmptyLines(); });
    deleteMenu_->addSeparator();
    QMenu *replace = edit->addMenu(__("Replace..."));
    editSubmenus_.append(replace);
    ed(replace, QString(__("Find & replace")).replace(QLatin1Char('&'), QLatin1String("&&")), QStringLiteral("ERS"), QKeySequence(Qt::CTRL | Qt::Key_F), [this]() { editFindReplace(); });
    ed(replace, __("Regular Expression"), QStringLiteral("ERG"), QKeySequence(Qt::CTRL | Qt::Key_R), [this]() { editRegExp(); });
    QMenu *insert = edit->addMenu(__("Insert..."));
    editSubmenus_.append(insert);
    ed(insert, __("Before"), QStringLiteral("EIB"), QKeySequence(Qt::CTRL | Qt::Key_Backspace), [this]() { addNewSubtitle(false); });
    ed(insert, __("After"), QStringLiteral("EIA"), QKeySequence(Qt::CTRL | Qt::Key_Return), [this]() { addNewSubtitle(true); });
    QMenu *split = edit->addMenu(__("Split..."));
    editSubmenus_.append(split);
    ed(split, __("With previous subtitle"), QStringLiteral("ESP"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Period), [this]() { splitWith(true); });
    ed(split, __("With next subtitle"), QStringLiteral("ESN"), QKeySequence(Qt::CTRL | Qt::Key_Period), [this]() { splitWith(false); });
    ed(split, __("In place proportionally"), QStringLiteral("ESI"), QKeySequence(), [this]() { splitInPlace(); });
    QMenu *gotoM = edit->addMenu(__("Go to..."));
    editSubmenus_.append(gotoM);
    ed(gotoM, __("Previous entry"), QStringLiteral("EGP"), SystemDependent::getUpDownKeystroke(true), [this]() { goTo('p'); });
    ed(gotoM, __("Next entry"), QStringLiteral("EGN"), SystemDependent::getUpDownKeystroke(false), [this]() { goTo('n'); });
    ed(gotoM, __("Previous page"), QStringLiteral("EGU"), QKeySequence(Qt::CTRL | Qt::Key_PageUp), [this]() { goTo('u'); });
    ed(gotoM, __("Next page"), QStringLiteral("EGD"), QKeySequence(Qt::CTRL | Qt::Key_PageDown), [this]() { goTo('d'); });
    ed(gotoM, __("First entry"), QStringLiteral("EGT"), QKeySequence(Qt::CTRL | Qt::Key_BracketLeft), [this]() { goTo('t'); });
    ed(gotoM, __("Last entry"), QStringLiteral("EGB"), QKeySequence(Qt::CTRL | Qt::Key_BracketRight), [this]() { goTo('b'); });
    gotoM->addSeparator();
    ed(gotoM, __("Selection by time"), QStringLiteral("EGM"), QKeySequence(), [this]() { goToTime(); });
    QMenu *select = edit->addMenu(__("Select..."));
    editSubmenus_.append(select);
    ed(select, __("All"), QStringLiteral("ESA"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_A), [this]() { selectAll(); });
    edit->addSeparator();
    markMenu_ = edit->addMenu(__("Mark..."));
    editSubmenus_.append(markMenu_);
    const char *markNames[4] = {"EMN", "EMP", "EMY", "EMC"};
    for (int i = 0; i < 4; ++i)
        ed(markMenu_, SubEntry::markName(i), QLatin1String(markNames[i]), QKeySequence(), [this, i]() { setMark(i); });
    markMenu_->addSeparator();
    columnsMenu_ = edit->addMenu(__("Show columns..."));
    editSubmenus_.append(columnsMenu_);
    const QString colNames[9] = {__("Index"), __("Start"), __("End"), __("Duration"), __("Layer"), __("Style"), __("Characters per minute"), __("Characters per second"), __("Subtitle")};
    const char *colActNames[9] = {"SCI", "SCS", "SCE", "SCD", "SCL", "SCY", "SCM", "SCP", "SCT"};
    for (int i = 0; i < 9; ++i) {
        QAction *a = ed(columnsMenu_, colNames[i], QLatin1String(colActNames[i]), QKeySequence(), [this, i]() { showTableColumn(i, columnActs_[i]->isChecked()); });
        a->setCheckable(true);
        a->setChecked(SubtitleTableModel::isVisibleColumn(i));
        columnActs_.append(a);
    }
    styleMenu_ = edit->addMenu(__("Style..."));
    editSubmenus_.append(styleMenu_);
    styleMenu_->addSeparator();
    edit->addSeparator();
    actToolsLock_ = ed(edit, __("Tools lock"), QStringLiteral("TLO"), QKeySequence(Qt::CTRL | Qt::Key_L), [this]() { subeditor_->setToolsLocked(actToolsLock_->isChecked()); });
    actToolsLock_->setCheckable(true);
    QMenu *focus = edit->addMenu(__("Focus..."));
    editSubmenus_.append(focus);
    ed(focus, __("Change focus from Text area to Time editor"), QStringLiteral("EFJ"), QKeySequence(Qt::CTRL | Qt::Key_D), [this]() { focusToggle(); });
    edit->addSeparator();
    actUndo_ = ed(edit, __("Undo"), QStringLiteral("EUN"), QKeySequence(Qt::CTRL | Qt::Key_Z), [this]() { undoRedo(true); });
    actRedo_ = ed(edit, __("Redo"), QStringLiteral("ERE"), QKeySequence(Qt::CTRL | Qt::Key_Y), [this]() { undoRedo(false); });
    // Cmd+Shift+Z is the standard redo on macOS (Ctrl+Shift+Z elsewhere);
    // applyMenuShortcuts adds it next to the configurable Ctrl+Y.
    actRedo_->setProperty(PreferencesDialog::ALTERNATE_SHORTCUTS_PROP, QStringList{QStringLiteral("Ctrl+Shift+Z")});

    toolsMenu_ = menus_->addMenu(__("&Tools"));
    previewMenu_ = new QMenu(__("Preview"), this);
    actEnablePreview_ = addMenuAction(previewMenu_, __("Enable preview"), QStringLiteral("TPE"), QKeySequence(Qt::Key_F7), [this]() { enablePreview(actEnablePreview_->isChecked()); });
    actEnablePreview_->setCheckable(true);
    previewMenu_->addSeparator();
    actMaxWave_ = addMenuAction(previewMenu_, __("Maximize waveform visualization"), QStringLiteral("TPM"), QKeySequence(), [this]() { preview_->setMaxWave(actMaxWave_->isChecked()); });
    actMaxWave_->setCheckable(true);
    actSnap_ = addMenuAction(previewMenu_, __("Snap to subtitle"), QStringLiteral("TPS"), QKeySequence(), [this]() { preview_->setSnapToSubtitle(actSnap_->isChecked()); });
    actSnap_->setCheckable(true);
    actSnap_->setChecked(true);
    actPlayAudio_ = addMenuAction(previewMenu_, __("Play current subtitle"), QStringLiteral("TPP"), QKeySequence(), [this]() { preview_->playbackWave(); });
    actFrameBack_ = addMenuAction(previewMenu_, __("Go backwards by one frame"), QStringLiteral("TPB"), QKeySequence(), [this]() { preview_->stepFrame(false); });
    actFrameForward_ = addMenuAction(previewMenu_, __("Go forwards by one frame"), QStringLiteral("TPF"), QKeySequence(), [this]() { preview_->stepFrame(true); });
    actAnalyse_ = addMenuAction(previewMenu_, __("Analyse audio"), QStringLiteral("TPW"), QKeySequence(), [this]() { preview_->analyseAudio(); });
    previewMenu_->addSeparator();
    // The video filling the window, as a double click on it; Escape leaves.
    actMaxVideo_ = addMenuAction(previewMenu_, __("Maximize video"), QStringLiteral("TPV"), QKeySequence(), [this]() { setVideoMaximized(actMaxVideo_->isChecked()); });
    actMaxVideo_->setCheckable(true);
    externalsMenu_ = new QMenu(__("Externals"), this);
    if (SystemDependent::isFlatpak())
        externalsMenu_->menuAction()->setVisible(false);
    // ToolRunner::registerMenus inserts the tools before these two.
    toolsMenu_->addMenu(previewMenu_);
    toolsMenu_->addMenu(externalsMenu_);

    QMenu *help = menus_->addMenu(__("&Help"));
    addMenuAction(help, __("Donation"), IGNORED, QKeySequence(), [this]() { helpUrl(QStringLiteral("https://www.jubler.org/donations.html")); }, true);
    addMenuAction(help, __("Issues"), IGNORED, QKeySequence(), [this]() { helpUrl(QStringLiteral("https://github.com/teras/Jubler/issues")); }, true);
    addMenuAction(help, __("FAQ"), IGNORED, QKeySequence(), [this]() { helpUrl(QStringLiteral("https://jubler.org/faq.html")); }, true);
    addMenuAction(help, __("About"), QStringLiteral("HAB"), QKeySequence(Qt::CTRL | Qt::Key_Slash), []() { AppContext::showAbout(); }, true)
        ->setMenuRole(QAction::AboutRole);
#ifndef Q_OS_MACOS
    // The menus as text buttons at the start of the toolbar, as tall as the
    // other tool buttons. Plain buttons (no menu attached, so styles draw no
    // drop-down arrow): a press opens the menu through openTopMenu. The menu
    // items' shortcuts stay active because the menus' actions are also on
    // this (visible) window, not only on the hidden menu bar.
    for (QMenu *menu : {file, edit, toolsMenu_, help}) {
        addAction(menu->menuAction());
        auto *b = new QToolButton(toolbar_);
        b->setText(QString(menu->title()).remove(QLatin1Char('&')));
        b->setToolButtonStyle(Qt::ToolButtonTextOnly);
        b->setAutoRaise(true);
        b->setFixedHeight(toolbar_->iconSize().height() + 6);
        toolbar_->insertWidget(menuAnchor_, b);
        b->installEventFilter(this);      // a press opens the menu
        menu->installEventFilter(this);   // Left/Right and hovering move between the menus, as in a menu bar
        menu->setNoReplayFor(b);          // a click on the button while its menu is open only closes it
        connect(menu, &QMenu::aboutToHide, b, [b]() { b->setDown(false); });
        menuButtons_.append({menu, b});
    }
#endif
    for (QMenu *m : editSubmenus_) m->setEnabled(false);
    previewMenu_->setEnabled(false);
    externalsMenu_->setEnabled(false);
    rebuildRecentMenu();
}

void MainWindow::buildPopup() {
    popup_ = new QMenu(this);
    popup_->addAction(__("Cut"), this, [this]() { editCut(); });
    popup_->addAction(__("Copy"), this, [this]() { editCopy(); });
    popup_->addAction(__("Paste"), this, [this]() { editPaste(); });
    popup_->addAction(__("Delete"), this, [this]() { editDeleteSelected(); });
    markPopup_ = popup_->addMenu(__("Mark"));
    for (int i = 0; i < 4; ++i)
        markPopup_->addAction(SubEntry::markName(i), this, [this, i]() { setMark(i); });
    stylePopup_ = popup_->addMenu(__("Style"));
    popup_->addSeparator();
    columnsPopup_ = popup_->addMenu(__("Show columns"));
    for (int i = 0; i < 9; ++i) {
        QAction *a = columnsPopup_->addAction(columnActs_[i]->text());
        a->setCheckable(true);
        a->setChecked(SubtitleTableModel::isVisibleColumn(i));
        connect(a, &QAction::triggered, this, [this, i, a]() { showTableColumn(i, a->isChecked()); });
        columnPopupActs_.append(a);
    }
}

void MainWindow::applyShortcuts() {
    // Every named action of the menu bar, tools included.
    QMap<QString, QAction *> named = namedActions_;
    std::function<void(QMenu *)> walk = [&](QMenu *m) {
        for (QAction *a : m->actions()) {
            if (a->menu()) walk(a->menu());
            else if (!a->objectName().isEmpty() && !a->objectName().startsWith(QLatin1String("ignore"), Qt::CaseInsensitive))
                named.insert(a->objectName(), a);
        }
    };
    for (QAction *top : menus_->actions())
        if (top->menu()) walk(top->menu());
    PreferencesDialog::applyMenuShortcuts(named);
}

void MainWindow::setCentral(QWidget *w) {
    if (centerStack_->indexOf(w) < 0)
        centerStack_->addWidget(w);
    centerStack_->setCurrentWidget(w);
}

// ---- accessors -------------------------------------------------------------------------

QList<int> MainWindow::getSelectedRows() const { return table_->selectedRows(); }

QList<SubEntryPtr> MainWindow::getSelectedSubs() const {
    QList<SubEntryPtr> out;
    if (!subs_) return out;
    for (int r : table_->selectedRows())
        if (r >= 0 && r < subs_->size()) out.append(subs_->get(r));
    return out;
}

SubEntryPtr MainWindow::getSelectedRow() const {
    const int r = getSelectedRowIdx();
    return subs_ && r >= 0 && r < subs_->size() ? subs_->get(r) : nullptr;
}

int MainWindow::getSelectedRowIdx() const { return table_->selectedRow(); }

bool MainWindow::isEmptyCanvas() const {
    return (!mfile_ || !mfile_->getVideoFile()) && (!subs_ || subs_->isEmpty());
}

bool MainWindow::isEmptyContent() const {
    return !subs_ || subs_->isEmpty() || (subs_->size() == 1 && subs_->get(0)->getText().trimmed().isEmpty());
}

bool MainWindow::isToolLocked() const { return subeditor_->isToolsLocked(); }

QString MainWindow::documentName() const {
    return subs_ ? QFileInfo(subs_->getSubFile().getStrippedFile()).fileName() : QString();
}

// ---- undo host -------------------------------------------------------------------------

void MainWindow::setDoText(const QString &text, bool isUndo) {
    QAction *menu = isUndo ? actUndo_ : actRedo_;
    QAction *tool = isUndo ? tbUndo_ : tbRedo_;
    const QString base = isUndo ? __("Undo") : __("Redo");
    if (text.isNull()) {
        menu->setEnabled(false);
        tool->setEnabled(false);
        menu->setText(base);
    } else {
        menu->setEnabled(true);
        tool->setEnabled(true);
        menu->setText(base + QStringLiteral(" \"") + text + QLatin1Char('"'));
    }
}

void MainWindow::setUnsaved(bool unsaved) { unsaved_ = unsaved; }

std::unique_ptr<Subtitles> MainWindow::swapSubtitles(std::unique_ptr<Subtitles> newsubs) {
    std::unique_ptr<Subtitles> old = std::move(subs_);
    subs_ = std::move(newsubs);
    if (subs_) {
        subs_->updateQuality();
        model_->setSubtitles(subs_.get());
        table_->applyColumnWidths();
        showInfo();
        updateStyleMenu();
        if (preview_->isPreviewEnabled()) {
            preview_->refreshSubtitles();
            // A selection set afterwards moves the view to it; none leaves the
            // bar showing the old document (an undo of a drag of an unselected row).
            preview_->documentChanged(getSelectedRows());
        }
    }
    return old;
}

void MainWindow::keepUndo(const SubEntryPtr &entry) {
    if (!subs_ || entry == lastChangedSub_) return;
    undo_.addUndo(*subs_, __("Change subtitle"));
    lastChangedSub_ = entry;   // addUndo reset it; remember after
}

void MainWindow::subTextChanged() {
    if (subeditor_->shouldIgnoreSubChanges() || !subs_) return;
    // The subtitle the editor shows (the Java used the selected row, which is
    // none after a Ctrl+click deselect: the typed text was lost — JAVA_BUGS #41).
    const SubEntryPtr entry = subeditor_->entry();
    const int row = entry ? subs_->indexOf(entry) : -1;
    if (row < 0) return;
    keepUndo(entry);
    entry->setText(subeditor_->getSubText());
    subeditor_->updateMetrics(*entry);
    rowHasChanged(row, false);
}

void MainWindow::setToolsLockMenu(bool locked) {
    actToolsLock_->setChecked(locked);
}

// The room the editor leaves or takes goes to the subtitle table alone: the
// splitter would share it between both panes and move the split the user set.
void MainWindow::editorAttached(bool attached) {
    const QList<int> before = splitter_->sizes();
    if (attached) {
        subEditP_->layout()->addWidget(subeditor_);
        subeditor_->setParent(subEditP_);
        subeditor_->show();
        subEditP_->show();
    } else
        subEditP_->hide();
    if (before.size() != 2 || !splitter_->isVisible() || !table_->isVisible()) return;
    // The splitter gets its new size now, the editor's box first: its size
    // still counts the editor until its own layout runs.
    subEditBox_->layout()->activate();
    basicPanel_->layout()->activate();
    const QList<int> after = splitter_->sizes();
    const int total = after.value(0) + after.value(1);
    if (total != before.value(0) + before.value(1) && before.value(0) < total)
        splitter_->setSizes({before.value(0), total - before.value(0)});
}

void MainWindow::previewRepaint() {
    if (preview_->isPreviewEnabled()) preview_->refreshSubtitles();
}

// ---- document --------------------------------------------------------------------------

void MainWindow::setSubs(std::unique_ptr<Subtitles> newsubs) {
    const QList<SubEntryPtr> selected = getSelectedSubs();
    swapSubtitles(std::move(newsubs));
    tableHasChanged(selected);
    for (int i = 0; i < 9; ++i) {
        columnActs_[i]->setChecked(SubtitleTableModel::isVisibleColumn(i));
        columnPopupActs_[i]->setChecked(SubtitleTableModel::isVisibleColumn(i));
    }
}

void MainWindow::tableHasChanged(const QList<SubEntryPtr> &oldSelections) {
    if (!subs_) return;
    QList<int> indices;
    if (oldSelections.isEmpty()) {
        if (!subs_->isEmpty()) {
            int cur = getSelectedRowIdx();
            if (cur < 0) cur = 0;
            indices.append(std::min(std::max(cur, 0), subs_->size() - 1));
        }
    } else {
        // By identity in one pass: indexOf per entry is quadratic on a large selection.
        QHash<const SubEntry *, int> rowOf;
        rowOf.reserve(subs_->size());
        for (int i = 0; i < subs_->size(); ++i) rowOf.insert(subs_->get(i).get(), i);
        for (const SubEntryPtr &e : oldSelections)
            indices.append(rowOf.value(e.get(), -1));
    }
    showInfo();
    model_->structureChanged();
    table_->applyColumnWidths();
    updateStyleMenu();
    setSelectedSub(indices, true);
    if (preview_->isPreviewEnabled()) preview_->refreshSubtitles();
}

void MainWindow::rowHasChanged(int row, bool updateDisplay) {
    if (row < 0) return;
    model_->rowsChanged(row, row);
    if (updateDisplay) displaySubData();
    encodingBar_->setImportAllowed(subs_ && isEmptyContent());
    if (preview_->isPreviewEnabled()) preview_->refreshSubtitles();
}

void MainWindow::showInfo() {
    subeditor_->setTotal(subs_ ? subs_->size() : 0);
    subeditor_->setUnsaved(isUnsaved());
    encodingBar_->setImportAllowed(subs_ && isEmptyContent());
    if (!subs_ || subs_->getSubFile().getSaveFile().isEmpty()) {
        setWindowTitle(QStringLiteral("Jubler"));
        setWindowModified(false);
        return;
    }
    const SubFormatPtr fmt = subs_->getSubFile().getFormat();
    const QString formatName = fmt ? fmt->getName() : __("Unknown format");
    // "[*]" becomes the Java's leading "*" while the document is unsaved.
    setWindowTitle(QStringLiteral("[*]") + formatName + QStringLiteral(" - ") + SystemDependent::displayPath(subs_->getSubFile().getSaveFile()) +
                   QStringLiteral(" - Jubler"));
    setWindowModified(isUnsaved());
    setWindowFilePath(subs_->getSubFile().getSaveFile());
}

int MainWindow::setSelectedSub(int which, bool updateVisuals) {
    return setSelectedSub(QList<int>{which}, updateVisuals);
}

int MainWindow::setSelectedSub(const QList<int> &which, bool updateVisuals) {
    ignoreTableSelections_ = true;
    table_->selectionModel()->clearSelection();
    int ret = -1;
    if (!which.isEmpty() && subs_ && !subs_->isEmpty()) {
        ret = which.first();
        table_->selectRows(which);
        ret = table_->selectedRow();
    }
    ignoreTableSelections_ = false;
    if (updateVisuals) displaySubData();
    return ret;
}

void MainWindow::bringSelectedRowIntoView(int row) { table_->bringRowIntoView(row); }

void MainWindow::followPlaybackSelection(int idx) {
    if (!preview_->isPreviewEnabled()) return;
    playbackDrivenSelection_ = true;
    if (idx < 0) {
        ignoreTableSelections_ = true;
        table_->selectionModel()->clearSelection();
        ignoreTableSelections_ = false;
    } else
        setSelectedSub(idx, true);
    playbackDrivenSelection_ = false;
}

void MainWindow::displaySubData(bool fromUserSelection) {
    if (ignoreTableSelections_ || !subs_) return;
    if (subs_->isEmpty()) {
        subeditor_->clearData();
        return;
    }
    const int row = getSelectedRowIdx();
    if (row < 0 || row >= subs_->size()) return;
    const SubEntryPtr entry = subs_->get(row);
    subeditor_->ignoreSubChanges(true);
    subeditor_->setData(entry);
    if (preview_->isPreviewEnabled())
        preview_->subsHaveChanged(getSelectedRows(), fromUserSelection);
    if (jparent_ && jparent_->getSubtitles()) {
        const double mid = (entry->getStartTime().toSeconds() + entry->getFinishTime().toSeconds()) / 2;
        const int pidx = jparent_->getSubtitles()->findSubEntry(mid, true);
        if (pidx >= 0) jparent_->setSelectedSub(pidx, true);
    }
    if (!playbackDrivenSelection_) subeditor_->focusOnText();
    subeditor_->updateMetrics(*entry);
    subeditor_->ignoreSubChanges(false);
}

int MainWindow::addSubEntry(const SubEntryPtr &entry) {
    const QList<SubEntryPtr> sel = getSelectedSubs();
    undo_.addUndo(*subs_, __("Insert subtitle"));
    const int where = subs_->addSorted(entry);
    tableHasChanged(sel);
    return where;
}

void MainWindow::updateStyleMenu() {
    auto build = [this](QMenu *menu, bool shortcuts) {
        // The style items sit before the separator; the tools after it stay.
        QAction *sep = nullptr;
        for (QAction *a : menu->actions()) {
            if (a->isSeparator()) { sep = a; break; }
            menu->removeAction(a);
            a->deleteLater();
        }
        if (!subs_ || subs_->getStyleList().size() < 2) {
            menu->setEnabled(false);
            return;
        }
        menu->setEnabled(true);
        int i = 0;
        for (const SubStylePtr &s : subs_->getStyleList().all()) {
            auto *a = new QAction(s->getName(), menu);
            if (shortcuts && i <= 9) a->setShortcut(QKeySequence(Qt::CTRL | Qt::ALT | (Qt::Key_0 + i)));
            const QString name = s->getName();
            connect(a, &QAction::triggered, this, [this, name]() { changeSubtitleStyle(name); });
            if (sep) menu->insertAction(sep, a); else menu->addAction(a);
            ++i;
        }
    };
    build(stylePopup_, false);
    build(styleMenu_, true);
}

void MainWindow::changeSubtitleStyle(const QString &name) {
    if (!subs_) return;
    const QList<SubEntryPtr> sel = getSelectedSubs();
    undo_.addUndo(*subs_, __("Change style into {0}", name));
    const SubStylePtr style = subs_->getStyleList().getStyleByName(name);
    for (const SubEntryPtr &e : sel) e->setStyle(style);
    tableHasChanged(sel);
}

void MainWindow::enableWindowControls(bool asNewWindow) {
    actRevert_->setEnabled(true);
    actChild_->setEnabled(true);
    actSave_->setEnabled(true);
    actSaveAs_->setEnabled(true);
    actInfo_->setEnabled(true);
    actQuality_->setEnabled(true);
    for (QAction *a : editMenuActs_)
        if (a != actUndo_ && a != actRedo_) a->setEnabled(true);   // those follow the undo list
    // The sub-menu items (including the Delete/Mark/Style tools) as well:
    // they only need a document. (The Java never enabled the three tool
    // items — JAVA_BUGS #16.)
    for (QMenu *m : editSubmenus_) {
        m->setEnabled(true);
        for (QAction *a : m->actions()) a->setEnabled(true);
    }
    for (QAction *a : columnActs_) a->setEnabled(true);
    actToolsLock_->setEnabled(true);
    toolsMenu_->setEnabled(true);
    previewMenu_->setEnabled(true);
    externalsMenu_->setEnabled(true);
    actEnablePreview_->setEnabled(true);
    updateToolsAvailability();
    updateStyleMenu();
    if (!AppContext::windows().isEmpty()) AppContext::windows().first()->updateToolsAvailability();
    if (asNewWindow) {
        setDoText(QString(), true);
        setDoText(QString(), false);
    }
    for (QAction *a : {tbSave_, tbEncoding_, tbInfo_, tbQuality_, tbCut_, tbCopy_, tbPaste_, tbSort_, tbPreview_}) a->setEnabled(true);
    if (asNewWindow) setSelectedSub(0, true);
    subeditor_->removeHelpWanted();
    stopCelebration();
}

void MainWindow::enableSaveControls() {
    undo_.invalidateSaveMark();
    enableWindowControls(true);
    actRevert_->setEnabled(false);
    subeditor_->focusOnText();
}

void MainWindow::updateToolsAvailability() {
    ToolRunner::updateToolsAvailability(this, toolsMenu_);
}

void MainWindow::mediaChanged() {
    const QPointer<MainWindow> self(this);
    resolveAudioStream();   // may ask
    if (!self) return;
    updateToolsAvailability();
    updateEmbeddedRow();
    // The encoding bar's "FPS from video" and the preview hold the media
    // pointer: re-point them at the current object.
    if (subs_ && !encodingBar_->isHidden())
        encodingBar_->showFor(subs_->getSubFile().getEncoding(), mfile_.get(), subs_.get());
    if (preview_->isPreviewEnabled())
        preview_->updateMediaFile(mfile_.get());
}

// Which audio stream of the media is used: asked when its audio source has
// several and none is chosen for it yet. A later change (the media selector,
// the preview) reaches the preview through the listener.
void MainWindow::resolveAudioStream() {
    if (!mfile_) return;
    const QPointer<MainWindow> self(this);
    mfile_->setAudioStreamListener([self]() {
        if (self && self->preview_->isPreviewEnabled()) self->preview_->updateMediaFile(self->mfile_.get());
    });
    AudioStreamChooser::resolve(mfile_.get(), this);
}

void MainWindow::rebuildExternalsMenu() {
    if (!SystemDependent::isFlatpak()) RecipeUi::buildExternalsMenu(this, externalsMenu_);
}

// ---- loading / saving ------------------------------------------------------------------

MainWindow *MainWindow::loadFileFromHere(const SubFile &sfile, bool forceIntoSameWindow) {
    AppContext::setWindowPosition(this, false);
    return loadFile(sfile, forceIntoSameWindow);
}

namespace {
bool sameFile(const QString &a, const QString &b) {
    if (a.isEmpty() || b.isEmpty()) return false;
    const QFileInfo fa(a), fb(b);
    const QString pa = fa.exists() ? fa.canonicalFilePath() : fa.absoluteFilePath();
    const QString pb = fb.exists() ? fb.canonicalFilePath() : fb.absoluteFilePath();
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    return pa.compare(pb, Qt::CaseInsensitive) == 0;   // the usual file systems there ignore case
#else
    return pa == pb;
#endif
}
}  // namespace

MainWindow *MainWindow::raiseWindowOf(const QString &path) {
    for (MainWindow *w : AppContext::windows()) {
        if (!w->subs_ || !sameFile(w->ownFile_, path)) continue;
        w->setWindowState(w->windowState() & ~Qt::WindowMinimized);
        w->show();
        w->raise();
        w->activateWindow();
        AppContext::setCurrentWindow(w);   // before its activation arrives: callers raise the current one
        return w;
    }
    return nullptr;
}

void MainWindow::rememberDiskState() {
    const QFileInfo info(ownFile_);
    diskModified_ = info.exists() ? info.lastModified() : QDateTime();
    diskSize_ = info.exists() ? info.size() : -1;
}

MainWindow *MainWindow::loadFile(const SubFile &sfileIn, bool forceIntoSameWindow) {
    SubFile sfile = sfileIn;
    const QString path = sfile.getSaveFile();
    const bool isAutoload = QFileInfo(path).fileName().startsWith(AutoSaver::AUTOSAVEPREFIX);
    // Revert and reloads with another encoding go into their own window on purpose.
    if (!forceIntoSameWindow && !isAutoload)
        if (MainWindow *open = raiseWindowOf(path)) return open;
    const QByteArray raw = FileCommunicator::loadRawBytes(path);
    // A blank file has no subtitles in any format (the plain text one would
    // make one out of white space).
    const QString data = FileCommunicator::isBlank(raw) ? QString() : FileCommunicator::detectAndDecode(sfile, raw, true);
    // A recovered autosave that cannot be reopened is kept aside, never
    // deleted by the next autosave pass.
    const auto unrecovered = [&]() {
        return isAutoload ? QStringLiteral("\n\n") + __("The autosaved file was kept in {0}", QDir::toNativeSeparators(AutoSaver::keepUnrecovered(path)))
                          : QString();
    };
    if (data.isNull()) {
        QString why;
        switch (FileCommunicator::loadFailure(path, raw)) {
            case FileCommunicator::LoadFailure::Unreadable: why = __("Could not read file {0}", QDir::toNativeSeparators(path)); break;
            case FileCommunicator::LoadFailure::Empty: why = __("The file is empty: it has no subtitles."); break;
            case FileCommunicator::LoadFailure::Binary: why = __("The file is not a text file: it has no subtitles."); break;
            case FileCommunicator::LoadFailure::Encoding: why = __("Could not load file. Possibly an encoding error."); break;
        }
        QMessageBox::critical(this, __("Error while loading file"), why + unrecovered());
        return nullptr;
    }
    SubFormatPtr originalFormat;
    if (isAutoload) {
        // Back to the document's own file and format.
        const AutoSaver::Recovery recovery = AutoSaver::recoveryTarget(path);
        originalFormat = recovery.format;
        sfile.setFile(recovery.path);
    }
    auto newsubs = std::make_unique<Subtitles>(sfile);
    newsubs->setLoadedBytes(raw);
    newsubs->populate(sfile, data, true);
    if (originalFormat && !newsubs->isEmpty()) newsubs->getSubFile().setFormat(originalFormat->newInstance());
    if (newsubs->isEmpty()) {
        QMessageBox::critical(this, __("Error while loading file"), __("File not recognized!") + unrecovered());
        return nullptr;
    }
    // Only now (after a successful parse) decide the target window.
    MainWindow *work = (!subs_ || forceIntoSameWindow) ? this : new MainWindow();
    const bool reload = work->subs_ != nullptr;
    if (reload)
        work->undo_.addUndo(*work->subs_, __("Reload subtitles"));
    if (isAutoload) work->undo_.invalidateSaveMark(); else work->undo_.setSaveMark();
    const QString encoding = sfile.getEncoding();
    work->setSubs(std::move(newsubs));
    work->ownFile_ = sfile.getSaveFile();
    work->rememberDiskState();
    work->recentOverride_.reset();
    work->barFormatChosen_ = false;
    work->encodingBar_->showFor(encoding, work->mfile_.get(), work->subs_.get());
    work->encodingBar_->show();
    work->tbEncoding_->setChecked(true);
    work->enableWindowControls(!reload);   // a new window forgets the undo, a reload can be undone
    if (reload) work->setSelectedSub(0, true);
    work->showInfo();
    work->actSave_->setEnabled(true);
    work->show();
    AppContext::updateRecents();
    if (!isAutoload)
        work->dispatchPluginEvent([](jubler::EventListener &l, jubler::Document &d) { l.documentOpened(d); return true; });
    return work;
}

void MainWindow::saveFile(const SubFile &sfile) {
    if (!subs_) return;
    const QPointer<MainWindow> self(this);
    // A plugin may veto the save (or fix the document first).
    if (!dispatchPluginEvent([this](jubler::EventListener &l, jubler::Document &d) { return l.beforeSave(d, this); }) || !self || !subs_) return;
    // Another program (or another Jubler) wrote the file after this window
    // read or saved it: replacing it would lose that silently.
    const QFileInfo disk(sfile.getSaveFile());
    if (diskSize_ >= 0 && disk.exists() && sameFile(disk.filePath(), ownFile_) && (disk.lastModified() != diskModified_ || disk.size() != diskSize_)
        && QMessageBox::warning(this, __("File changed on disk"),
                                __("File {0} was changed by another program after it was opened or saved here. Do you want to overwrite it?", QDir::toNativeSeparators(disk.absoluteFilePath())),
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
    const QString err = FileCommunicator::save(*subs_, sfile, mfile_.get());
    if (err.isNull()) {
        enableWindowControls(false);
        undo_.setSaveMark();
        subs_->setSubFile(sfile);
        ownFile_ = sfile.getSaveFile();
        rememberDiskState();
        recentOverride_.reset();   // the document is its file now
        showInfo();
        refreshEncodingBar();
        AppContext::updateRecents();
        dispatchPluginEvent([](jubler::EventListener &l, jubler::Document &d) { l.afterSave(d); return true; });
    } else
        QMessageBox::critical(this, __("Error while saving file"), err);
}

void MainWindow::fileNew() {
    MainWindow *work = isEmptyCanvas() ? this : new MainWindow();
    work->show();
    work->ownFile_.clear();
    work->setUnsaved(true);
    auto s = std::make_unique<Subtitles>();
    s->add(std::make_shared<SubEntry>(Time(0.0), Time(5.0), QString(QLatin1String(""))));
    const QString enc = s->getSubFile().getEncoding();
    work->setSubs(std::move(s));
    work->recentOverride_.reset();
    work->enableSaveControls();
    work->encodingBar_->showFor(enc, work->mfile_.get(), work->subs_.get());
    work->encodingBar_->show();
    work->tbEncoding_->setChecked(true);
    AppContext::updateRecents();
}

void MainWindow::fileNewChild() {
    if (!subs_) return;
    auto *w = new MainWindow();
    w->show();
    auto s = std::make_unique<Subtitles>(*subs_);
    for (const SubEntryPtr &e : s->entries()) e->setText(QString(QLatin1String("")));
    s->getSubFile().appendToFilename(__("_child"));
    const QString enc = s->getSubFile().getEncoding();
    w->setSubs(std::move(s));
    w->setUnsaved(true);
    w->showInfo();
    w->jparent_ = this;
    w->enableSaveControls();
    w->encodingBar_->showFor(enc, w->mfile_.get(), w->subs_.get());
    w->encodingBar_->show();
    w->tbEncoding_->setChecked(true);
    AppContext::updateRecents();
}

// A text subtitle stream of the document's video as the document, as if read
// from a file named after the video and the language. (Not in the Java
// Jubler: libav makes it native.)
bool MainWindow::importEmbedded(const SubtitleStreamInfo &chosen) {
    const QString title = __("Import embedded subtitles");
    const VideoFile *v = mfile_ ? mfile_->getVideoFile() : nullptr;
    if (!subs_ || !v || !v->exists()) return false;
    const QString video = v->getPath();

    // The whole file is read (a subtitle stream is spread over it): progress + cancel.
    // The dialog belongs to the window (which may be closed from another one
    // while this waits): on the heap, so its destruction is the window's to do,
    // and watched through a QPointer. The reading thread touches nothing of it
    // — it only writes a percentage that a timer here reads.
    const QPointer<MainWindow> self(this);
    QPointer<QProgressDialog> progress = new QProgressDialog(__("Reading subtitles…"), __("Cancel"), 0, 100, this);
    progress->setWindowTitle(title);
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(400);
    std::atomic<bool> cancel{false};
    auto percent = std::make_shared<std::atomic<int>>(0);
    QFutureWatcher<EmbeddedSubtitles::Result> watcher;
    QEventLoop loop;
    QTimer tick;
    connect(&watcher, &QFutureWatcher<EmbeddedSubtitles::Result>::finished, &loop, &QEventLoop::quit);
    connect(progress, &QProgressDialog::canceled, &loop, [&cancel]() { cancel = true; });
    connect(&tick, &QTimer::timeout, &tick, [progress, percent]() {
        if (progress) progress->setValue(percent->load());
    });
    tick.start(100);
    watcher.setFuture(QtConcurrent::run([video, id = chosen.id, &cancel, percent]() {
        return EmbeddedSubtitles::extract(video, id, cancel, [percent](float p) { percent->store(int(p * 100)); });
    }));
    loop.exec();
    tick.stop();
    const EmbeddedSubtitles::Result res = watcher.result();
    if (!self) return false;   // the window was closed meanwhile (the dialog went with it)
    progress->reset();
    progress->deleteLater();
    if (res.text.isNull()) {
        if (!cancel) QMessageBox::critical(this, title, res.error);
        return false;
    }
    if (!subs_) return false;

    // Named after the media and the language, never over an existing file.
    const QFileInfo vi(video);
    QString base = vi.path() + QLatin1Char('/') + vi.completeBaseName();
    if (!chosen.language.isEmpty()) base += QLatin1Char('.') + chosen.language;
    QString name = base + QLatin1Char('.') + res.extension;
    for (int n = 2; QFileInfo::exists(name); ++n) name = base + QStringLiteral(".%1.").arg(n) + res.extension;
    SubFile sfile(name, SubFile::EXTENSION_GIVEN);
    sfile.setEncoding(QStringLiteral("UTF-8"));
    auto s = std::make_unique<Subtitles>(sfile);
    s->populate(sfile, res.text, false);
    if (s->isEmpty()) {
        QMessageBox::critical(this, title, __("File not recognized!"));
        return false;
    }
    const QString enc = s->getSubFile().getEncoding();
    // Undo returns to the empty document, for another choice.
    undo_.addUndo(*subs_, title);
    setSubs(std::move(s));
    undo_.invalidateSaveMark();
    enableWindowControls(false);   // not as a new window: that forgets the undo
    setSelectedSub(0, true);
    ownFile_.clear();   // its file does not exist yet: Save asks for one
    actRevert_->setEnabled(false);
    showInfo();
    showEncodingBar();
    SubtitleStreamChoice::remember(chosen);
    // The recent entry is the media and the stream: the document's own file
    // does not exist yet (it is named after the media and the language). It
    // takes the place of the bare video.
    SubFile recent(video, SubFile::EXTENSION_GIVEN);
    recent.setEmbedded(chosen.id, chosen.language);
    recentOverride_ = recent;
    AppContext::recentFiles().removeAll(SubFile(video, SubFile::EXTENSION_GIVEN));
    AppContext::addRecentFile(recent);
    dispatchPluginEvent([](jubler::EventListener &l, jubler::Document &d) { l.documentOpened(d); return true; });
    return true;
}

// The bar's import of the subtitles inside the video, once the video is probed
// (off the GUI thread, shared with everything else that asks).
void MainWindow::updateEmbeddedRow() {
    const VideoFile *v = mfile_ ? mfile_->getVideoFile() : nullptr;
    if (!v || !v->exists()) {
        encodingBar_->setEmbeddedStreams({}, -1);
        return;
    }
    const QString path = v->getPath();
    MediaProbe::info(path, this, [this, path](const MediaInfo &info) {
        const VideoFile *now = mfile_ ? mfile_->getVideoFile() : nullptr;
        if (!now || now->getPath() != path) return;   // another video meanwhile
        QList<SubtitleStreamInfo> text;
        for (const SubtitleStreamInfo &st : info.subtitleStreams)
            if (st.extractable) text.append(st);
        encodingBar_->setEmbeddedStreams(info.subtitleStreams, SubtitleStreamChoice::preselect(text));
    });
}

void MainWindow::importFromBar(int stream) {
    const VideoFile *v = mfile_ ? mfile_->getVideoFile() : nullptr;
    if (!v) return;
    for (const SubtitleStreamInfo &st : MediaProbe::infoNow(v->getPath()).subtitleStreams)
        if (st.id == stream && st.extractable) {
            importEmbedded(st);
            return;
        }
}

// A recent entry of an imported stream: the same stream if it still holds the
// same language, else the same language; neither: the bar stays for a choice.
void MainWindow::importRecentStream(int stream, const QString &language) {
    const VideoFile *v = mfile_ ? mfile_->getVideoFile() : nullptr;
    if (!v) return;
    const QPointer<MainWindow> self(this);
    const QList<SubtitleStreamInfo> all = MediaProbe::infoNow(v->getPath()).subtitleStreams;
    if (!self) return;
    const SubtitleStreamInfo *found = nullptr;
    for (const SubtitleStreamInfo &st : all)
        if (st.extractable && st.id == stream && st.language == language) found = &st;
    if (!found && !language.isEmpty())
        for (const SubtitleStreamInfo &st : all)
            if (st.extractable && st.language == language && !found) found = &st;
    if (found) importEmbedded(*found);
}

// Nothing in it worth keeping: the start window, or a File > New not touched
// (one empty line, no video, no changes). A video or a document takes its place.
bool MainWindow::isUntouched() const {
    if (isEmptyCanvas()) return true;
    if (mfile_ && mfile_->getVideoFile()) return false;
    return subs_ && !subs_->getSubFile().hasLocation() && isEmptyContent() && !undo_.canUndo();
}

MainWindow *MainWindow::newFromVideo(const QString &video, bool attach) {
    if (video.isEmpty() || !QFileInfo::exists(video)) return nullptr;
    // A subtitle document without a video: this is its video.
    if (attach && subs_ && !isUntouched() && !(mfile_ && mfile_->getVideoFile())) {
        const QPointer<MainWindow> self(this);
        mfile_->setNewVideoFile(video);
        mediaChanged();
        if (!self) return nullptr;
        enablePreview(true);
        return self;
    }
    MainWindow *work = isUntouched() ? this : new MainWindow();
    const QPointer<MainWindow> w(work);
    work->show();
    work->setUnsaved(true);
    auto s = std::make_unique<Subtitles>();
    s->add(std::make_shared<SubEntry>(Time(0.0), Time(5.0), QString(QLatin1String(""))));
    QString base = video;
    const int dot = QFileInfo(video).fileName().lastIndexOf(QLatin1Char('.'));
    if (dot > 0) base = QFileInfo(video).path() + QLatin1Char('/') + QFileInfo(video).fileName().left(dot);
    s->setSubFile(SubFile(base, SubFile::EXTENSION_OMMITED));
    const QString enc = s->getSubFile().getEncoding();
    work->setSubs(std::move(s));
    work->mfile_->setNewVideoFile(video);
    work->recentOverride_ = SubFile(video, SubFile::EXTENSION_GIVEN);
    work->mediaChanged();   // may ask for the audio stream
    if (!w) return nullptr;
    work->enableSaveControls();
    work->showInfo();
    work->showEncodingBar();
    AppContext::addRecentFile(video);
    // The video was given on purpose: shown at once (its audio is analysed
    // only when asked).
    work->enablePreview(true);
    return w;
}

void MainWindow::recentMenuCallback(const SubFile *sfile) {
    if (!sfile) {
        if (!subs_) return;
        auto copy = std::make_unique<Subtitles>(*subs_);
        copy->getSubFile().appendToFilename(QStringLiteral("_clone"));
        auto *w = new MainWindow(std::move(copy));
        w->enableSaveControls();
        w->showInfo();
        AppContext::updateRecents();
        return;
    }
    if (sfile->getEmbeddedStream() >= 0) {
        const int stream = sfile->getEmbeddedStream();
        const QString language = sfile->getEmbeddedLanguage();
        if (MainWindow *w = newFromVideo(sfile->getSaveFile(), false)) w->importRecentStream(stream, language);
        return;
    }
    if (AppMediaFile::isMediaFile(sfile->getSaveFile())) {
        newFromVideo(sfile->getSaveFile(), false);
        return;
    }
    loadFileFromHere(*sfile, false);
}

// Subtitles and videos alike: a video opens as its own (empty) document.
void MainWindow::fileOpen() {
    auto mf = std::make_unique<AppMediaFile>();
    const std::optional<SubFile> result = SubFileDialog::getLoadFile(this, mf.get());
    if (!result) return;
    if (AppMediaFile::isMediaFile(result->getSaveFile())) {
        newFromVideo(result->getSaveFile(), false);
        return;
    }
    if (raiseWindowOf(result->getSaveFile())) return;   // keeps its own media too
    MainWindow *w = loadFileFromHere(*result, false);
    if (w) {
        w->mfile_ = std::move(mf);
        w->mediaChanged();
    }
}

void MainWindow::fileRevert() {
    if (subs_) loadFileFromHere(subs_->getSubFile(), true);
}

void MainWindow::fileSave() {
    if (!subs_) return;
    // A document without a file of its own yet (new, child, imported) is saved where the user chooses.
    if (ownFile_.isEmpty()) {
        fileSaveAs();
        return;
    }
    if (SystemDependent::isFlatpak() && !SystemDependent::isPortalGranted(subs_->getSubFile().getSaveFile())) {
        fileSaveAs();
        return;
    }
    const SubFile target(subs_->getSubFile());
    // The target is another file than the document's own (a format chosen on
    // the bar changed the extension, or a new document): never replaced unasked.
    const QFileInfo info(target.getSaveFile());
    if (info.exists() && (ownFile_.isEmpty() || info.absoluteFilePath() != QFileInfo(ownFile_).absoluteFilePath())
        && QMessageBox::warning(this, __("Confirm Overwrite"), __("File {0} already exists. Do you want to overwrite it?", QDir::toNativeSeparators(info.absoluteFilePath())),
                                QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
        fileSaveAs();
        return;
    }
    saveFile(target);
}

void MainWindow::fileSaveAs() {
    if (!subs_) return;
    const std::optional<SubFile> result = SubFileDialog::getSaveFile(this, subs_.get(), mfile_.get());
    if (result) saveFile(*result);
}

void MainWindow::fileInformation() {
    if (!subs_) return;
    const SubAttribs oldattr = subs_->getAttribs();
    Subtitles snapshot(*subs_);
    InformationDialog info(this);
    info.exec();
    if (!info.isAccepted()) return;
    subs_->setAttribs(info.getAttribs());
    subs_->updateQuality();
    tableHasChanged(getSelectedSubs());
    if (subs_->getAttribs() != oldattr)
        undo_.addUndo(snapshot, __("Change information"));
}

void MainWindow::fileQuality() {
    QualityDialog dlg(this);
    dlg.exec();
    if (subs_) tableHasChanged(getSelectedSubs());
}

void MainWindow::filePreferences() {
    PreferencesDialog::showPreferencesDialog(this);
}

void MainWindow::fileQuit() {
    if (AppContext::requestQuit(this))
        QApplication::exit(0);
}

// ---- edit ------------------------------------------------------------------------------

void MainWindow::editCopy() {
    QList<SubEntryPtr> &buffer = AppContext::copyBuffer();
    buffer.clear();
    for (const SubEntryPtr &e : getSelectedSubs())
        buffer.append(std::make_shared<SubEntry>(*e));   // table order
}

void MainWindow::editCut() {
    if (!subs_) return;
    QList<SubEntryPtr> &buffer = AppContext::copyBuffer();
    buffer.clear();
    undo_.addUndo(*subs_, __("Cut subtitles"));
    for (const SubEntryPtr &e : getSelectedSubs()) {
        buffer.append(std::make_shared<SubEntry>(*e));
        subs_->remove(e);
    }
    tableHasChanged({});
}

void MainWindow::editPaste() {
    if (!subs_ || AppContext::copyBuffer().isEmpty()) return;
    undo_.addUndo(*subs_, __("Paste subtitles"));
    QList<SubEntryPtr> pasted;
    for (const SubEntryPtr &e : AppContext::copyBuffer()) {
        auto copy = std::make_shared<SubEntry>(*e);
        subs_->addSorted(copy);
        pasted.append(copy);
    }
    subs_->revalidateStyles();
    tableHasChanged(pasted);
}

void MainWindow::editPasteSpecial() {
    if (!subs_ || AppContext::copyBuffer().isEmpty()) return;
    const SubEntryPtr sel = getSelectedRow();
    PasterDialog paster(sel ? sel->getStartTime() : Time(0.0), this);
    if (paster.exec() != QDialog::Accepted) return;
    const int newmark = paster.getMark();
    const double timeoffset = paster.getStartTime().toSeconds();
    double smallest = Time::MAX_TIME;
    for (const SubEntryPtr &e : AppContext::copyBuffer())
        smallest = std::min(smallest, e->getStartTime().toSeconds());
    const double dt = timeoffset - smallest;
    const QList<SubEntryPtr> old = getSelectedSubs();
    undo_.addUndo(*subs_, __("Paste special"));
    for (const SubEntryPtr &e : AppContext::copyBuffer()) {
        auto copy = std::make_shared<SubEntry>(*e);
        if (newmark >= 0) copy->setMark(newmark);
        copy->getStartTime().addTime(dt);
        copy->getFinishTime().addTime(dt);
        subs_->addSorted(copy);
    }
    subs_->revalidateStyles();
    tableHasChanged(old);
}

void MainWindow::editDeleteSelected() {
    if (!subs_) return;
    undo_.addUndo(*subs_, __("Delete subtitles"));
    QList<int> rows = getSelectedRows();
    std::sort(rows.begin(), rows.end(), std::greater<int>());
    for (int r : rows) subs_->remove(r);
    tableHasChanged({});
}

void MainWindow::editDeleteEmptyLines() {
    if (!subs_) return;
    std::unique_ptr<UndoEntry> entry;
    bool changed = false;
    for (int i = subs_->size() - 1; i >= 0; --i) {
        const QString older = subs_->get(i)->getText();
        const QString newer = javaTrim(older);
        if (newer != older || newer.isEmpty()) {
            if (!entry) entry = std::make_unique<UndoEntry>(*subs_, __("Remove empty lines"));
            changed = true;
            if (newer.isEmpty()) subs_->remove(i);
            else subs_->get(i)->setText(newer);
        }
    }
    if (changed) {
        undo_.addUndo(std::move(entry));
        tableHasChanged({});
    } else
        QMessageBox::information(this, __("Remove empty lines"), __("No lines affected"));
}

void MainWindow::editFindReplace() {
    if (!subs_) return;
    auto *dlg = new ReplaceDialog(this, getSelectedRowIdx());
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}

void MainWindow::editRegExp() {
    if (!subs_) return;
    ToolRunner::runRegExpReplace(this);
}

void MainWindow::addNewSubtitle(bool isAfter) {
    if (!subs_) return;
    double curdur = NEW_SUB_DURATION, gap = NEW_SUB_GAP;
    const QList<int> sel = getSelectedRows();
    int row;
    if (isAfter)
        row = sel.isEmpty() ? subs_->size() - 1 : sel.last();
    else
        row = sel.isEmpty() ? -1 : sel.first() - 1;
    const double prevtime = row == -1 ? 0 : subs_->get(row)->getFinishTime().toSeconds();
    ++row;
    double nexttime;
    if (row == subs_->size())
        nexttime = (subs_->size() > 0 ? subs_->get(subs_->size() - 1)->getFinishTime().toSeconds() : 0) + 2 * gap + curdur;
    else
        nexttime = subs_->get(row)->getStartTime().toSeconds();
    const double avail = nexttime - prevtime, requested = curdur + 2 * gap;
    if (avail < requested) {
        curdur *= avail / requested;
        gap *= avail / requested;
    }
    const double center = prevtime + (nexttime - prevtime) / 2;
    const double start = center - curdur / 2;
    auto entry = std::make_shared<SubEntry>(Time(start), Time(start + curdur), QString(QLatin1String("")));
    const int where = addSubEntry(entry);
    setSelectedSub(where, true);
}

void MainWindow::addNewSubtitleAt(double seconds) {
    if (!subs_) return;
    if (seconds < 0) {
        addNewSubtitle(true);
        return;
    }
    double end = seconds + NEW_SUB_DURATION;
    for (int i = 0; i < subs_->size(); ++i) {
        const double next = subs_->get(i)->getStartTime().toSeconds();
        if (next > seconds) {
            end = std::min(end, next);
            break;
        }
    }
    const int where = addSubEntry(std::make_shared<SubEntry>(Time(seconds), Time(end), QString(QLatin1String(""))));
    setSelectedSub(where, true);
}

// The text on one side of the caret moves to the neighbouring subtitle, with
// its formatting, joined by a space. Nothing to move: nothing happens (and no
// undo step).
void MainWindow::splitWith(bool asPrevious) {
    if (!subs_) return;
    const int row = getSelectedRowIdx();
    if (row < 0) return;
    if (asPrevious && row == 0) return;
    if (!asPrevious && row == subs_->size() - 1) return;
    const SubEntryPtr entry = subs_->get(row);
    const QString text = entry->getText();
    const int pos = std::max(0, std::min(subeditor_->caretPosition(), int(text.length())));
    // [from, to) without the white space around it (javaTrim).
    const auto trimmed = [](const QString &t, int from, int to) {
        while (from < to && t[from] <= QLatin1Char(' ')) ++from;
        while (to > from && t[to - 1] <= QLatin1Char(' ')) --to;
        return std::pair<int, int>{from, to - from};
    };
    const auto [leftFrom, leftLength] = trimmed(text, 0, pos);
    const auto [rightFrom, rightLength] = trimmed(text, pos, int(text.length()));
    const auto [movedFrom, movedLength] = asPrevious ? std::pair<int, int>{leftFrom, leftLength} : std::pair<int, int>{rightFrom, rightLength};
    if (movedLength == 0) return;
    const SubEntryPtr other = subs_->get(asPrevious ? row - 1 : row + 1);
    undo_.addUndo(*subs_, asPrevious ? __("Split with previous subtitle") : __("Split with next subtitle"));
    const SubEntry moved = entry->partWithFormatting(movedFrom, movedLength);
    const SubEntry kept = asPrevious ? entry->partWithFormatting(rightFrom, rightLength) : entry->partWithFormatting(leftFrom, leftLength);
    const auto [otherFrom, otherLength] = trimmed(other->getText(), 0, int(other->getText().length()));
    const SubEntry otherPart = other->partWithFormatting(otherFrom, otherLength);
    const QString space = otherPart.getText().isEmpty() ? QString(QLatin1String("")) : QStringLiteral(" ");
    SubEntry joined = asPrevious ? otherPart : moved;
    joined.appendWithFormatting(asPrevious ? moved : otherPart, space);
    entry->setTextWithFormatting(kept);
    other->setTextWithFormatting(joined);
    if (asPrevious) {
        rowHasChanged(row - 1, false);
        displaySubData();
        setSelectedSub(row - 1, true);
    } else {
        rowHasChanged(row + 1, false);
        displaySubData();
        setSelectedSub(row + 1, true);
        subeditor_->setCaretPosition(0);
    }
    rowHasChanged(row, false);
}

void MainWindow::splitInPlace() {
    if (!subs_) return;
    const int row = getSelectedRowIdx();
    if (row < 0) return;
    const SubEntryPtr entry = subs_->get(row);
    const QString text = entry->getText();
    const int pos = subeditor_->caretPosition();
    if (pos <= 0 || pos >= text.length()) return;
    const QString left = javaTrim(text.left(pos)), right = javaTrim(text.mid(pos));
    const double start = entry->getStartTime().toSeconds();
    const double dur = std::max(0.0, entry->getFinishTime().toSeconds() - start);   // Java getDurationTime clamps
    const double split = start + dur * left.length() / double(left.length() + right.length());
    auto second = std::make_shared<SubEntry>(Time(split), entry->getFinishTime(), right);   // Default style, as the Java
    addSubEntry(second);
    entry->setText(left);
    entry->setFinishTime(Time(split));
    tableHasChanged({entry});
}

void MainWindow::goTo(char cmd) {
    if (!subs_ || subs_->isEmpty()) return;
    int row = getSelectedRowIdx();
    switch (cmd) {
        case 'p': --row; break;
        case 'n': ++row; break;
        case 'u': row -= table_->visibleRowCount(); break;
        case 'd': row += table_->visibleRowCount(); break;
        case 't': row = 0; break;
        case 'b': row = subs_->size() - 1; break;
    }
    row = std::max(0, std::min(row, subs_->size() - 1));
    setSelectedSub(row, true);
}

void MainWindow::goToTime() {
    if (!subs_) return;
    TimeSingleSelectionDialog dlg(Time(3600.0), __("Go to the specified time"), __("Into which time moment do you want to go to"), __("Go to subtitle"), this);
    if (dlg.exec() != QDialog::Accepted) return;
    setSelectedSub(subs_->findSubEntry(dlg.getTime().toSeconds(), true), true);
}

void MainWindow::selectAll() {
    if (!subs_) return;
    ignoreTableSelections_ = true;
    table_->selectAll();
    ignoreTableSelections_ = false;
}

void MainWindow::setMark(int mark) {
    if (!subs_) return;
    const QList<SubEntryPtr> sel = getSelectedSubs();
    undo_.addUndo(*subs_, __("Mark subtitles as {0}", SubEntry::markName(mark)));
    for (const SubEntryPtr &e : sel) e->setMark(mark);
    tableHasChanged(sel);
}

void MainWindow::showTableColumn(int col, bool visible) {
    SubtitleTableModel::setVisibleColumn(col, visible);
    for (MainWindow *w : AppContext::windows()) {
        w->columnActs_[col]->setChecked(SubtitleTableModel::isVisibleColumn(col));
        w->columnPopupActs_[col]->setChecked(SubtitleTableModel::isVisibleColumn(col));
        if (w->subs_) w->tableHasChanged(w->getSelectedSubs());
    }
}

void MainWindow::focusToggle() {
    QWidget *fw = QApplication::focusWidget();
    const bool inTime = fw && (fw->inherits("TimeSpinner") || (fw->parentWidget() && fw->parentWidget()->inherits("TimeSpinner")));
    subeditor_->setFocusOnTimeEditor(fw && !inTime);   // nothing focused → the text (Java)
}

void MainWindow::undoRedo(bool isUndo) {
    if (!subs_) return;
    undo_.applyDoCommand(isUndo, getSelectedRows());
    // Nothing selected after it: the editor must not go on showing (and taking
    // the typing for) a subtitle of the document that was replaced.
    if (const SubEntryPtr shown = subeditor_->entry(); shown && getSelectedRows().isEmpty() && subs_->indexOf(shown) < 0)
        subeditor_->clearData();
    // Back to the empty document: the subtitles of its video are offered again.
    if (encodingBar_->offersImport()) showEncodingBar();
}

void MainWindow::sortAll() {
    if (!subs_) return;
    const QList<SubEntryPtr> sel = getSelectedSubs();
    undo_.addUndo(*subs_, __("Sort"));
    subs_->sort(0, std::numeric_limits<double>::max());
    tableHasChanged(sel);
}

void MainWindow::helpUrl(const QString &url) {
    if (!QDesktopServices::openUrl(QUrl(url)))
        Debug::debug(QStringLiteral("Could not open ") + url);
}

// ---- encoding bar ------------------------------------------------------------------------

void MainWindow::reloadFromBar() {
    if (!subs_) return;
    const QString enc = encodingBar_->encoding();
    if (enc.isNull()) return;
    SubFile &sfile = subs_->getSubFile();
    const bool supportsFps = sfile.getFormat() && sfile.getFormat()->supportsFPS();
    const bool changed = enc != sfile.getEncoding() || (supportsFps && sfile.getFPS() != encodingBar_->fps());
    sfile.setEncoding(enc);
    if (supportsFps) sfile.setFPS(encodingBar_->fps());
    Options::rememberEncoding(enc);
    if (subs_->hasLoadedBytes() && !subs_->getLoadedBytes().isEmpty()) {
        sfile.setByteOrderMark(!FileCommunicator::bomEncoding(subs_->getLoadedBytes()).isNull());
        const QString data = FileCommunicator::decodeFrom(subs_->getLoadedBytes(), enc, false);
        if (!data.isNull()) {
            SubFile sf(sfile);
            sf.setFPSForced(supportsFps);   // the bar's FPS, not the one the file declares
            auto fresh = std::make_unique<Subtitles>(sf);
            fresh->populate(sf, data, false);
            fresh->setLoadedBytes(subs_->getLoadedBytes());
            if (!fresh->isEmpty()) {
                // Re-detection may pick another format than the one the user
                // chose on the bar; that choice wins (JAVA_BUGS #15). A format
                // the bar only shows was detected from the old decoding (plain
                // text out of a wrong encoding): the new detection replaces it.
                const SubFormatPtr chosen = barFormatChosen_ ? Availabilities::formats().findFromName(encodingBar_->formatName()) : nullptr;
                SubFile &fs = fresh->getSubFile();
                if (chosen && (!fs.getFormat() || fs.getFormat()->getName() != chosen->getName())) {
                    fs.setFormat(chosen->newInstance());
                    fs.updateFileByType();
                }
                setSubs(std::move(fresh));
                refreshEncodingBar();
                return;
            }
        }
    }
    if (changed) { setUnsaved(true); showInfo(); }
}

// The bar follows the document's encoding, frame rate and format after a
// reload or a save in another format.
void MainWindow::refreshEncodingBar() {
    if (subs_ && !encodingBar_->isHidden())
        encodingBar_->showFor(subs_->getSubFile().getEncoding(), mfile_.get(), subs_.get());
}

void MainWindow::closeEncodingBar() {
    encodingBar_->hide();
    if (subs_) subs_->releaseLoadedBytes();
    tbEncoding_->setChecked(false);
}

// The bar stays (hiding it would shift the whole window): its encoding, FPS
// and format now say how the document is saved, as the file is not read again.
void MainWindow::releaseLoadedBytes() {
    if (subs_) subs_->releaseLoadedBytes();
}

void MainWindow::showEncodingBar() {
    if (!subs_) return;
    encodingBar_->showFor(subs_->getSubFile().getEncoding(), mfile_.get(), subs_.get());
    encodingBar_->show();
    tbEncoding_->setChecked(true);
    updateEmbeddedRow();
}

void MainWindow::toggleEncodingBar() {
    if (!subs_) { tbEncoding_->setChecked(false); return; }
    if (!encodingBar_->isHidden()) closeEncodingBar();
    else showEncodingBar();
}

void MainWindow::applyFormatFromBar(const SubFormatPtr &fmt) {
    if (!subs_ || !fmt) return;
    SubFile &sf = subs_->getSubFile();
    barFormatChosen_ = true;
    if (sf.getFormat() && sf.getFormat()->getName() == fmt->getName()) return;
    sf.setFormat(fmt->newInstance());
    sf.updateFileByType();
    setUnsaved(true);
    showInfo();
}

// ---- preview -----------------------------------------------------------------------------

void MainWindow::enablePreview(bool status) {
    auto visualsUpdate = [this](bool nv) {
        actEnablePreview_->setChecked(nv);
        tbPreview_->setChecked(nv);
        tbPreview_->setIcon(Theme::icon(nv ? QStringLiteral("preview") : QStringLiteral("previewc")));
        tbPreview_->setToolTip((nv ? __("Disable Preview") : __("Enable Preview")) + QStringLiteral("\n") + __("Right mouse click to bring selected row into view"));
        actSnap_->setEnabled(nv);
        actMaxWave_->setEnabled(nv);
        actPlayAudio_->setEnabled(nv);
        actFrameBack_->setEnabled(nv);
        actFrameForward_->setEnabled(nv);
        actMaxVideo_->setEnabled(nv);
        tbOrientation_->setEnabled(nv);
        updatePreviewActions();
    };
    const QPointer<MainWindow> self(this);   // the checks below may run an event loop
    if (status && subs_ && !mfile_->validateMediaFile(subs_.get(), false, this)) {
        if (self) visualsUpdate(false);
        return;
    }
    if (!self) return;
    visualsUpdate(status);
    if (status) {
        resolveAudioStream();
        if (!self) return;
        preview_->updateMediaFile(mfile_.get());   // starts the analysis of its audio
        preview_->setPreviewEnabled(true);
        mfile_->setSelectorEnabled(false);
        preview_->subsHaveChanged(getSelectedRows());
        preview_->show();
        resetPreviewPanels();
    } else {
        setVideoMaximized(false);
        mfile_->setSelectorEnabled(true);
        mfile_->stopPeaks();
        preview_->setPreviewEnabled(false);
        preview_->hide();
    }
    mediaChanged();
}

void MainWindow::setPreviewOrientation(bool horizontal) {
    setVideoMaximized(false);
    AutoSaveOptions::setPreviewOrientation(horizontal);
    splitter_->setOrientation(horizontal ? Qt::Vertical : Qt::Horizontal);
    preview_->setOrientation(horizontal);
    resetPreviewPanels();
    tbOrientation_->setIcon(Theme::icon(horizontal ? QStringLiteral("turndown") : QStringLiteral("turnright")));
}

// Java JSplitPane.resetToPreferredSizes: the panes get their preferred sizes
// (scaled to the room there is), once the layout knows them.
void MainWindow::resetPreviewPanels() {
    QTimer::singleShot(0, this, [this]() {
        const bool vertical = splitter_->orientation() == Qt::Vertical;
        QList<int> sizes;
        for (int i = 0; i < splitter_->count(); ++i) {
            const QSize hint = splitter_->widget(i)->sizeHint();
            sizes.append(std::max(1, vertical ? hint.height() : hint.width()));
        }
        splitter_->setSizes(sizes);
    });
}

void MainWindow::updatePreviewActions() {
    if (!actAnalyse_) return;
    actAnalyse_->setEnabled(preview_->isPreviewEnabled() && preview_->canAnalyseAudio());
}

void MainWindow::setVideoMaximized(bool on) {
    if (on && !preview_->isPreviewEnabled()) on = false;
    if (actMaxVideo_) actMaxVideo_->setChecked(on);
    if (videoMaximized_ == on) return;
    videoMaximized_ = on;
    if (on) {
        focusBeforeVideo_ = QApplication::focusWidget();
        splitterState_ = splitter_->saveState();
        for (QWidget *w : QList<QWidget *>{newsBar_, encodingBox_, subEditBox_, table_})
            if (w->isVisible()) { hiddenForVideo_.append(w); w->hide(); }
#ifdef Q_OS_MACOS
        if (toolbar_->isVisible()) { hiddenForVideo_.append(toolbar_); toolbar_->hide(); }
#else
        // The menu bar lives in the toolbar, and a hidden menu bar takes the
        // shortcuts of its menus along: the toolbar only folds to nothing.
        toolbarMaxHeight_ = toolbar_->maximumHeight();
        toolbar_->setMaximumHeight(0);
#endif
        preview_->setVideoOnly(true);
        if (!videoEscape_) {
            videoEscape_ = new QShortcut(QKeySequence(Qt::Key_Escape), this);
            connect(videoEscape_, &QShortcut::activated, this, [this]() { setVideoMaximized(false); });
            // Escape given to a menu entry too: leaving comes first.
            connect(videoEscape_, &QShortcut::activatedAmbiguously, this, [this]() { setVideoMaximized(false); });
        }
        videoEscape_->setEnabled(true);
    } else {
        videoEscape_->setEnabled(false);
#ifndef Q_OS_MACOS
        toolbar_->setMaximumHeight(toolbarMaxHeight_);
#endif
        preview_->setVideoOnly(false);
        for (QWidget *w : std::as_const(hiddenForVideo_)) w->show();
        hiddenForVideo_.clear();
        splitter_->restoreState(splitterState_);
        if (focusBeforeVideo_ && focusBeforeVideo_->isVisible()) focusBeforeVideo_->setFocus();
        focusBeforeVideo_ = nullptr;
    }
}

void MainWindow::setMaxWaveMenu(bool on) { actMaxWave_->setChecked(on); }

void MainWindow::setSnapMenu(bool on) { actSnap_->setChecked(on); }

void MainWindow::showCelebration() {
    if (celebration_) return;
    celebration_ = new CelebrationPanel(basicPanel_);
    setCentral(celebration_);
    celebration_->start();
}

void MainWindow::stopCelebration() {
    if (!celebration_) return;
    celebration_->stop();
    setCentral(splitter_);
    centerStack_->removeWidget(celebration_);
    celebration_->deleteLater();
    celebration_ = nullptr;
}

void MainWindow::setNewVersionCallback(std::function<void(QWidget *)> cb) {
    if (!videoMaximized_) newsBar_->show();
    else if (!hiddenForVideo_.contains(newsBar_)) hiddenForVideo_.append(newsBar_);   // with the rest
    newsBar_->setMinimumWidth(newsBar_->sizeHint().width());
    if (!newVersionCb_) newVersionCb_ = std::move(cb);
}

// ---- window lifecycle ---------------------------------------------------------------------

void MainWindow::showEvent(QShowEvent *e) {
    QMainWindow::showEvent(e);
    if (!registered_) {
        registered_ = true;
        AppContext::addWindow(this);
        AutoUpdater::attachWindow(this);
        if (AppContext::windows().size() > 1)
            for (MainWindow *w : AppContext::windows()) w->updateToolsAvailability();
    }
    AppContext::updateRecents();
}

// Drops anywhere on the window (toolbar, editor, …) open the files like the table does.
void MainWindow::dragEnterEvent(QDragEnterEvent *e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent *e) {
    const QStringList paths = DroppedFiles::paths(e->mimeData());
    if (paths.isEmpty()) return;
    e->acceptProposedAction();
    openDroppedFiles(paths);
}

// Opened once the drop has returned: reading a video runs an event loop, which
// must not happen inside the platform's drag and drop handling.
void MainWindow::openDroppedFiles(const QStringList &paths) {
    QTimer::singleShot(0, this, [this, paths]() { openFiles(paths, true); });
}

void MainWindow::openFiles(const QStringList &paths, bool fromHere) {
    // The subtitles first: a video given with them is their video.
    QStringList subtitles, videos;
    for (const QString &p : paths) {
        if (!QFileInfo(p).isFile()) continue;   // folders and the like are ignored (Java: isFile)
        (AppMediaFile::isMediaFile(p) ? videos : subtitles).append(p);
    }
    QPointer<MainWindow> target(this);
    for (const QString &p : std::as_const(subtitles)) {
        if (!target) return;
        const SubFile sf(p, SubFile::EXTENSION_GIVEN);
        if (MainWindow *w = fromHere ? target->loadFileFromHere(sf, false) : target->loadFile(sf, false)) target = w;
    }
    for (const QString &p : std::as_const(videos)) {
        if (!target) return;
        if (MainWindow *w = target->newFromVideo(p, true)) target = w;
    }
}

// Port of JublerTheme.setComponentDraggable: the toolbar and the editor's
// style strip (and their labels/panels) drag the window; a press that started
// inside the detached editor dialog is ignored.
void MainWindow::makeDraggable(QWidget *w) {
    w->installEventFilter(this);
    for (QWidget *child : w->findChildren<QWidget *>())
        if (qobject_cast<QLabel *>(child) || child->metaObject() == &QWidget::staticMetaObject) child->installEventFilter(this);
}

// Opens a top-level menu below its toolbar button. From the keyboard the menu
// starts on its first item, as a menu bar does.
void MainWindow::openTopMenu(QMenu *menu, bool keyboard) {
    for (const auto &[m, button] : menuButtons_) {
        if (m != menu) continue;
        button->setDown(true);
        menu->popup(button->mapToGlobal(QPoint(0, button->height())));
        if (!keyboard) return;
        for (QAction *a : menu->actions())
            if (a->isEnabled() && !a->isSeparator() && a->isVisible()) { menu->setActiveAction(a); break; }
        return;
    }
}

// Keyboard and hovering between the top-level menus while one is open, as a
// menu bar does: Left/Right move to the neighbour (Right still opens the
// item's own submenu), the mouse over another menu button switches to it.
bool MainWindow::topMenuEvent(QMenu *menu, QEvent *e) {
    int idx = -1;
    for (int i = 0; i < menuButtons_.size(); ++i)
        if (menuButtons_[i].first == menu) idx = i;
    if (idx < 0 || !menu->isVisible()) return false;
    int to = -1;
    bool keyboard = false;
    if (e->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent *>(e)->key();
        if (key == Qt::Key_Left) to = idx - 1;
        else if (key == Qt::Key_Right && !(menu->activeAction() && menu->activeAction()->menu() && menu->activeAction()->isEnabled())) to = idx + 1;
        keyboard = true;
    } else if (e->type() == QEvent::MouseMove) {
        const QPoint gp = static_cast<QMouseEvent *>(e)->globalPosition().toPoint();
        for (int i = 0; i < menuButtons_.size(); ++i) {
            QToolButton *b = menuButtons_[i].second;
            if (i != idx && b->isVisible() && b->rect().contains(b->mapFromGlobal(gp))) to = i;
        }
    }
    if (to < 0) return false;
    to = (to + int(menuButtons_.size())) % int(menuButtons_.size());
    menu->hide();
    openTopMenu(menuButtons_[to].first, keyboard);
    return true;
}

bool MainWindow::eventFilter(QObject *obj, QEvent *e) {
    if (auto *menu = qobject_cast<QMenu *>(obj); menu && topMenuEvent(menu, e)) return true;
    if (e->type() == QEvent::MouseButtonPress && static_cast<QMouseEvent *>(e)->button() == Qt::LeftButton)
        for (const auto &[menu, button] : menuButtons_)
            if (obj == button) { openTopMenu(menu, false); return true; }
    auto *w = qobject_cast<QWidget *>(obj);
    if (w && e->type() == QEvent::MouseButtonPress) {
        auto *me = static_cast<QMouseEvent *>(e);
        dragIgnored_ = me->button() != Qt::LeftButton || w->window() != this;
        if (!dragIgnored_) dragOffset_ = me->globalPosition().toPoint() - pos();
    } else if (w && e->type() == QEvent::MouseMove && !dragIgnored_) {
        auto *me = static_cast<QMouseEvent *>(e);
        if (me->buttons() & Qt::LeftButton) {
            if (windowHandle() && windowHandle()->startSystemMove()) dragIgnored_ = true;   // Wayland-friendly
            else move(me->globalPosition().toPoint() - dragOffset_);
        }
    }
    return QMainWindow::eventFilter(obj, e);
}

bool MainWindow::event(QEvent *e) {
    if (e->type() == QEvent::WindowActivate)
        AppContext::setCurrentWindow(this);
    return QMainWindow::event(e);
}

void MainWindow::closeEvent(QCloseEvent *e) {
    e->ignore();
    closeWindow(true, false);
}

void MainWindow::closeWindow(bool unsaveCheck, bool keepApplicationAlive) {
    bool confirmed = false;
    const auto isLast = [this]() { return AppContext::windows().size() - (AppContext::windows().contains(this) ? 1 : 0) == 0; };
    if (isUnsaved() && unsaveCheck && !isEmptyContent()) {
        // The platform's own question: Save, Don't Save (Discard), Cancel.
        const QString title = isLast() && !keepApplicationAlive ? __("Quit confirmation") : __("Close window");
        QMessageBox box(QMessageBox::Warning, title, __("Do you want to save the changes to {0}?", documentName()),
                        QMessageBox::Save | QMessageBox::Cancel, this);
#ifdef Q_OS_MACOS
        // NSAlert draws a destructive button's title red on a red tint, which
        // Dark mode makes unreadable: a plain one. A second accepting button
        // keeps the place AppKit gives Don't Save (left of Cancel).
        QAbstractButton *discard = box.addButton(__("Don't Save"), QMessageBox::AcceptRole);
#else
        QAbstractButton *discard = box.addButton(QMessageBox::Discard);
#endif
        box.setInformativeText(__("Your changes will be lost if you don't save them."));
        box.setDefaultButton(QMessageBox::Save);
        box.setEscapeButton(QMessageBox::Cancel);
        box.exec();
        const QAbstractButton *clicked = box.clickedButton();
        if (clicked != discard && clicked != box.button(QMessageBox::Save)) return;   // Cancel, Escape, closed
        if (clicked != discard) {
            const QPointer<MainWindow> self(this);
            if (subs_ && subs_->getSubFile().hasLocation()) fileSave();
            else fileSaveAs();
            if (!self || isUnsaved()) return;   // not saved (cancelled, or an error shown): the window stays
        }
        confirmed = true;
    }
    const bool last = isLast();
    // The quit question comes first: a refused quit must leave the window as it was.
    if (last && !keepApplicationAlive && !AppContext::requestQuit(this, confirmed ? this : nullptr))
        return;
    preview_->setPreviewEnabled(false);
    preview_->release();
    stopCelebration();
    AppContext::removeWindow(this);
    for (MainWindow *w : AppContext::windows())
        if (w->jparent_ == this) w->jparent_ = nullptr;
    if (AppContext::windows().size() == 1) AppContext::windows().first()->updateToolsAvailability();
    AppContext::updateRecents();
    if (AppContext::windows().isEmpty()) {
        if (keepApplicationAlive) {
            AppContext::setWindowPosition(this, true);
            AppContext::jumpWindowPosition(false);
            auto *fresh = new MainWindow();
            fresh->show();
        } else {
            QApplication::exit(0);
        }
    }
    hide();
    deleteLater();
}

void MainWindow::rebuildRecentMenu() {
    recentMenu_->clear();
    if (subs_) {
        recentMenu_->addAction(__("Clone current"), this, [this]() { recentMenuCallback(nullptr); })->setObjectName(IGNORED);
        recentMenu_->addSeparator();
    }
    // Newest first, the open documents too (as the systems' own "Open
    // Recent" menus): choosing one of them brings its window forward.
    QList<SubFile> list;
    for (int i = AppContext::recentFiles().size() - 1; i >= 0; --i)
        list.append(AppContext::recentFiles().at(i));
    if (list.isEmpty()) {
        QAction *a = recentMenu_->addAction(__("-Not any recent items-"));
        a->setObjectName(IGNORED);
        a->setEnabled(false);
        return;
    }
    int counter = 0;
    for (const SubFile &sf : list) {
        ++counter;
        // The subtitles inside a media file: the language (or the stream) tells
        // the entries of one video apart.
        QString label = SystemDependent::displayPath(sf.getSaveFile());
        if (sf.getEmbeddedStream() >= 0)
            label += QStringLiteral(" (%1)").arg(sf.getEmbeddedLanguage().isEmpty() ? QStringLiteral("#%1").arg(sf.getEmbeddedStream())
                                                                                   : sf.getEmbeddedLanguage());
        QAction *a = recentMenu_->addAction(label);
        a->setObjectName(IGNORED);
        if (counter <= 9) a->setShortcut(QKeySequence(Qt::CTRL | (Qt::Key_0 + counter)));
        const SubFile copy = sf;
        connect(a, &QAction::triggered, this, [this, copy]() {
            for (MainWindow *w : AppContext::windows())
                if (const std::optional<SubFile> e = w->recentEntry(); e && *e == copy) {
                    w->setWindowState(w->windowState() & ~Qt::WindowMinimized);
                    w->show();
                    w->raise();
                    w->activateWindow();
                    return;
                }
            recentMenuCallback(&copy);
        });
    }
}
