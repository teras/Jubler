/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "app/Theme.h"

#include <QApplication>
#include <QColorSpace>
#include <QFile>
#include <QHash>
#include <QIconEngine>
#include <QLabel>
#include <QPainter>
#include <QTimer>
#include <QPalette>
#include <QProxyStyle>
#include <QStyle>
#include <QStyleHints>
#include <QStyleOption>
#include <QSvgRenderer>


namespace Theme {

int iconSize() {
    return 20;
}

QFont adjustFont(QFont font, double javaPixels) {
    if (font.pointSizeF() > 0)
        font.setPointSizeF(font.pointSizeF() + javaPixels * 0.75);
    else
        font.setPixelSize(qRound(font.pixelSize() + javaPixels));
    return font;
}

QSize naturalSize(const QString &name, double factor) {
    const QSvgRenderer r(QStringLiteral(":/icons/%1.svg").arg(name));
    const QSize n = r.isValid() ? r.defaultSize() : QSize(iconSize(), iconSize());
    return QSize(qRound(n.width() * factor), qRound(n.height() * factor));
}

bool isDark() {
    const QColor bg = QApplication::palette().color(QPalette::Window);
    return bg.lightness() < 128;
}

namespace {
QPalette darkPalette() {
    QPalette p;
    const QColor window(0x35, 0x35, 0x35), base(0x2A, 0x2A, 0x2A), text(0xE6, 0xE6, 0xE6), disabled(0x80, 0x80, 0x80);
    p.setColor(QPalette::Window, window);
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, base);
    p.setColor(QPalette::AlternateBase, window);
    p.setColor(QPalette::ToolTipBase, base);
    p.setColor(QPalette::ToolTipText, text);
    p.setColor(QPalette::PlaceholderText, disabled);
    p.setColor(QPalette::Text, text);
    p.setColor(QPalette::Button, window);
    p.setColor(QPalette::ButtonText, text);
    p.setColor(QPalette::BrightText, Qt::red);
    p.setColor(QPalette::Light, QColor(0x4A, 0x4A, 0x4A));
    p.setColor(QPalette::Midlight, QColor(0x40, 0x40, 0x40));
    p.setColor(QPalette::Mid, QColor(0x25, 0x25, 0x25));
    p.setColor(QPalette::Dark, QColor(0x20, 0x20, 0x20));
    p.setColor(QPalette::Shadow, Qt::black);
    p.setColor(QPalette::Link, QColor(0x5A, 0xA9, 0xE6));
    p.setColor(QPalette::Highlight, QColor(0x2A, 0x82, 0xDA));
    p.setColor(QPalette::HighlightedText, Qt::white);
    for (QPalette::ColorRole r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, r, disabled);
    return p;
}

// Fill colours of the icon art that are too dark to read on a dark palette,
// with the lighter shade of the same hue drawn instead.
const std::pair<const char *, const char *> DARK_SUBSTITUTES[] = {
    {"#3f51b5", "#7986cb"},   // Material Indigo 500 → 300: arrows, film strip, scissors
};

// The SVG source, themed: `currentColor` (the parts drawn as text, such as the
// ▼ of drop-down buttons or a lock's shackle) becomes `ink`, and on a dark
// palette the DARK_SUBSTITUTES apply.
QByteArray themedSvg(const QString &name, const QColor &ink) {
    static QHash<QString, QByteArray> sources;
    auto it = sources.find(name);
    if (it == sources.end()) {
        QFile f(QStringLiteral(":/icons/%1.svg").arg(name));
        it = sources.insert(name, f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray());
    }
    QByteArray svg = *it;
    svg.replace("currentColor", ink.name().toLatin1());
    if (isDark())
        for (const auto &[from, to] : DARK_SUBSTITUTES) {
            svg.replace(from, to);
            svg.replace(QByteArray(from).toUpper(), to);
        }
    return svg;
}

QColor inkColor(QPalette::ColorGroup group = QPalette::Active) {
    return QApplication::palette().color(group, QPalette::ButtonText);
}

// `width` wide, as tall as the SVG's own aspect ratio makes it (flags are 20×15).
QImage render(const QString &name, int width, const QColor &ink = inkColor()) {
    QSvgRenderer r(themedSvg(name, ink));
    const QSize natural = r.isValid() ? r.defaultSize() : QSize(1, 1);
    const int height = natural.width() > 0 ? qMax(1, qRound(width * double(natural.height()) / natural.width())) : width;
    QImage img(width, height, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    if (!r.isValid()) {
        // Missing icon: a neutral placeholder rather than a crash.
        QPainter p(&img);
        p.setPen(QPen(Qt::gray, 2));
        p.drawRect(2, 2, width - 4, height - 4);
        return img;
    }
    QPainter p(&img);
    r.render(&p);
    return img;
}

bool usesInk(const QString &name) {
    return themedSvg(name, Qt::black) != themedSvg(name, Qt::white);
}

int clamp255(double v) { return v < 0 ? 0 : (v > 255 ? 255 : int(v)); }
}  // namespace

QImage filtered(const QImage &srcIn, IconStatus status) {
    if (status == IconStatus::NORMAL)
        return srcIn;
    QImage src = srcIn.convertToFormat(QImage::Format_ARGB32);
    if (status == IconStatus::SELECTED_PEN) {
        const QImage dot = render(QStringLiteral("pendot"), src.width() / 2).convertToFormat(QImage::Format_ARGB32);
        for (int y = 0; y < dot.height() && y < src.height(); ++y)
            for (int x = 0; x < dot.width() && x < src.width(); ++x)
                if (qAlpha(dot.pixel(x, y)))
                    src.setPixel(x, y, dot.pixel(x, y));
        return src;
    }
    for (int y = 0; y < src.height(); ++y) {
        QRgb *line = reinterpret_cast<QRgb *>(src.scanLine(y));
        for (int x = 0; x < src.width(); ++x) {
            const QRgb px = line[x];
            const int a = qAlpha(px), r = qRed(px), g = qGreen(px), b = qBlue(px);
            int nr = r, ng = g, nb = b;
            switch (status) {
                case IconStatus::PRESSED: nr = clamp255(r * 0.7); ng = clamp255(g * 0.7); nb = clamp255(b * 0.7); break;
                case IconStatus::ROLLOVER: nr = clamp255(r * 1.3); ng = clamp255(g * 1.3); nb = clamp255(b * 1.3); break;
                case IconStatus::ERROR: {
                    const double avg = (r + g + b) / (3.0 * 255);
                    nr = clamp255(255 * avg); ng = clamp255(40 * avg); nb = clamp255(40 * avg);
                    break;
                }
                case IconStatus::MONOCHROME: {
                    const int gray = clamp255(0.4 * r + 0.7 * g + 0.2 * b);
                    nr = ng = nb = gray;
                    break;
                }
                case IconStatus::PINK: nr = clamp255(r * 255 / 255.0); ng = clamp255(g * 175 / 255.0); nb = clamp255(b * 175 / 255.0); break;
                case IconStatus::YELLOW: nb = 0; break;
                case IconStatus::DARK: {
                    const int medhalf = (r + g + b) / 7;
                    nr = int(r * 0.3) + medhalf;
                    ng = int(g * 0.3) + medhalf;
                    nb = int(b * 0.3) + medhalf;
                    break;
                }
                case IconStatus::CYAN: nr = 0; break;
                default: break;
            }
            line[x] = qRgba(nr, ng, nb, a);
        }
    }
    return src;
}

// Rendered at the screen's pixel ratio (sharp on HiDPI); `size` is the width in
// logical pixels.
QPixmap pixmap(const QString &name, int size, IconStatus status) {
    static QHash<QString, QPixmap> cache;
    const qreal dpr = qApp ? qApp->devicePixelRatio() : 1.0;
    const QString key = QStringLiteral("%1/%2/%3/%4/%5/%6").arg(name).arg(size).arg(int(status)).arg(dpr).arg(inkColor().name()).arg(isDark());
    auto it = cache.find(key);
    if (it != cache.end())
        return *it;
    QPixmap pm = QPixmap::fromImage(filtered(render(name, qRound(size * dpr)), status));
    pm.setDevicePixelRatio(dpr);
    cache.insert(key, pm);
    return pm;
}

namespace {
QPixmap rawPixmap(const QString &name, int width, IconStatus status, const QColor &ink) {
    static QHash<QString, QPixmap> cache;
    const QString key = QStringLiteral("%1/%2/%3/%4/%5").arg(name).arg(width).arg(int(status)).arg(ink.name()).arg(isDark());
    auto it = cache.find(key);
    if (it != cache.end())
        return *it;
    QPixmap pm = QPixmap::fromImage(filtered(render(name, width, ink), status));
    cache.insert(key, pm);
    return pm;
}
}  // namespace

namespace {
// Icons drawn with `currentColor` get their own disabled pixmaps in the
// palette's disabled text colour: Qt's generated disabled pixmap keeps a black
// ▼ nearly black on a light palette and makes a light one vanish on a dark one.
// Every pixmap is drawn when asked for, with the palette of that moment.
class ThemedIconEngine : public QIconEngine {
public:
    ThemedIconEngine(const QString &name, IconStatus status) : name_(name), status_(status) {}

    QIconEngine *clone() const override { return new ThemedIconEngine(name_, status_); }
    QString key() const override { return QStringLiteral("JublerThemedIcon"); }

    // The SVG's aspect ratio, fitted into `size`.
    QSize actualSize(const QSize &size, QIcon::Mode, QIcon::State) override {
        const QSize natural = naturalSize(name_);
        if (natural.isEmpty() || size.isEmpty()) return size;
        return natural.scaled(size, Qt::KeepAspectRatio);
    }

    QList<QSize> availableSizes(QIcon::Mode mode, QIcon::State state) override {
        QList<QSize> sizes;
        for (int base : {16, 18, 20, 22, 24, 28, 32, 36, 40, 48, 56, 64, 72, 96, 128})
            sizes.append(actualSize(QSize(base, base), mode, state));
        return sizes;
    }

    QPixmap pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state) override { return scaledPixmap(size, mode, state, 1.0); }

    QPixmap scaledPixmap(const QSize &size, QIcon::Mode mode, QIcon::State state, qreal scale) override {
        const int width = qMax(1, qRound(actualSize(size, mode, state).width() * scale));
        QPixmap pm;
        if (mode != QIcon::Disabled) {
            pm = rawPixmap(name_, width, status_, inkColor());   // also when checked: the Java kept the colours
        } else if (usesInk(name_)) {
            pm = rawPixmap(name_, width, status_, inkColor(QPalette::Disabled));
        } else {
            QStyleOption opt;
            opt.palette = QApplication::palette();
            pm = QApplication::style()->generatedIconPixmap(QIcon::Disabled, rawPixmap(name_, width, status_, inkColor()), &opt);
        }
        pm.setDevicePixelRatio(scale);
        return pm;
    }

    void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode, QIcon::State state) override {
        const qreal scale = painter->device() ? painter->device()->devicePixelRatio() : 1.0;
        const QPixmap pm = scaledPixmap(rect.size(), mode, state, scale);
        QRect target(QPoint(0, 0), pm.deviceIndependentSize().toSize());
        target.moveCenter(rect.center());
        painter->drawPixmap(target, pm);
    }

private:
    QString name_;
    IconStatus status_;
};

// Sends paletteChanged() once for every burst of application palette changes
// (a switch of the system's scheme comes as a palette change and a theme change).
class PaletteWatcher : public QObject {
    Q_OBJECT
public:
    static PaletteWatcher *instance() {
        static PaletteWatcher *watcher = new PaletteWatcher(qApp);
        return watcher;
    }

signals:
    void paletteChanged();

protected:
    bool eventFilter(QObject *watched, QEvent *e) override {
        if (watched == qApp && (e->type() == QEvent::ApplicationPaletteChange || e->type() == QEvent::ThemeChange))
            schedule();
        return false;
    }

private:
    explicit PaletteWatcher(QObject *parent) : QObject(parent) {
        qApp->installEventFilter(this);
        connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, this, &PaletteWatcher::schedule);
    }

    void schedule() {
        if (pending_) return;
        pending_ = true;
        // After Qt has applied the new palette everywhere.
        QTimer::singleShot(0, this, [this]() {
            pending_ = false;
            emit paletteChanged();
        });
    }

    bool pending_ = false;
};
}  // namespace

QIcon icon(const QString &name, IconStatus status) {
    return QIcon(new ThemedIconEngine(name, status));
}

void onPaletteChange(QObject *context, std::function<void()> fn) {
    QObject::connect(PaletteWatcher::instance(), &PaletteWatcher::paletteChanged, context, std::move(fn));
}

void setLabelPixmap(QLabel *label, const QString &name, int width, IconStatus status) {
    label->setPixmap(pixmap(name, width, status));
    onPaletteChange(label, [label, name, width, status]() { label->setPixmap(pixmap(name, width, status)); });
}

namespace {
// A monochrome icon drawn in a near black (the generic icon theme's ⊘ of
// Cancel/No, ✓ of Apply, × of Close, the floppy of Save) vanishes on the dark
// palette: it is redrawn in the palette's text colour, alpha kept. Coloured
// icons (the green OK, the red Discard) stay as they are.
QIcon inkedIfDarkMonochrome(const QIcon &src) {
    if (src.isNull())
        return src;
    QIcon out;
    for (int size : {16, 22, 24, 32, 48, 64}) {
        const QImage img = src.pixmap(size, size).toImage().convertToFormat(QImage::Format_ARGB32);
        long lightness = 0, opaque = 0;
        bool coloured = false;
        for (int y = 0; y < img.height() && !coloured; ++y)
            for (int x = 0; x < img.width(); ++x) {
                const QColor c = QColor::fromRgba(img.pixel(x, y));
                if (c.alpha() < 64) continue;
                if (c.hslSaturation() > 48) { coloured = true; break; }
                lightness += c.lightness();
                ++opaque;
            }
        if (coloured || opaque == 0 || lightness / opaque > 100)
            return src;
        for (QPalette::ColorGroup group : {QPalette::Active, QPalette::Disabled}) {
            const QRgb ink = inkColor(group).rgb();
            QImage recoloured = img;
            for (int y = 0; y < recoloured.height(); ++y) {
                QRgb *line = reinterpret_cast<QRgb *>(recoloured.scanLine(y));
                for (int x = 0; x < recoloured.width(); ++x)
                    line[x] = qRgba(qRed(ink), qGreen(ink), qBlue(ink), qAlpha(line[x]));
            }
            out.addPixmap(QPixmap::fromImage(recoloured), group == QPalette::Active ? QIcon::Normal : QIcon::Disabled);
        }
    }
    return out;
}

// Fusion on the explicit dark palette: its radio outline is the window colour
// darkened, almost invisible on the dark window, so a ring in a muted text
// colour is drawn over it; the dialog buttons' dark monochrome icons are
// recoloured (see inkedIfDarkMonochrome).
class DarkFusionStyle : public QProxyStyle {
public:
    DarkFusionStyle() : QProxyStyle(QStringLiteral("Fusion")) {}

    QIcon standardIcon(StandardPixmap sp, const QStyleOption *opt, const QWidget *widget) const override {
        const QIcon base = QProxyStyle::standardIcon(sp, opt, widget);
        switch (sp) {
            case SP_DialogOkButton: case SP_DialogCancelButton: case SP_DialogHelpButton: case SP_DialogOpenButton:
            case SP_DialogSaveButton: case SP_DialogCloseButton: case SP_DialogApplyButton: case SP_DialogResetButton:
            case SP_DialogDiscardButton: case SP_DialogYesButton: case SP_DialogNoButton: case SP_DialogAbortButton:
            case SP_DialogRetryButton: case SP_DialogIgnoreButton: case SP_DialogSaveAllButton:
            case SP_DialogYesToAllButton: case SP_DialogNoToAllButton: case SP_RestoreDefaultsButton:
                return inkedIfDarkMonochrome(base);
            default:
                return base;
        }
    }

    void drawPrimitive(PrimitiveElement pe, const QStyleOption *opt, QPainter *p, const QWidget *widget) const override {
        QProxyStyle::drawPrimitive(pe, opt, p, widget);
        if (pe != PE_IndicatorRadioButton)
            return;
        // Fusion's own circle geometry, so the ring lies on its outline.
        const QPointF center = opt->rect.center() + QPoint(1, 1);
        const qreal radius = (opt->rect.width() + (opt->rect.width() + 1) % 2) / 2.0 - 1;
        QColor ring = opt->palette.color(QPalette::Text);
        ring.setAlpha(opt->state & State_Enabled ? 150 : 70);
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        p->setPen(QPen(ring, 1));
        p->setBrush(Qt::NoBrush);
        p->drawEllipse(center, radius - 0.5, radius - 0.5);
        p->restore();
    }
};
}  // namespace

void applyVariation(int variation) {
    if (variation != 1 && variation != 2)
        return;  // AUTO keeps the platform scheme
    const bool dark = variation == 2;
    const Qt::ColorScheme wanted = dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light;
    QGuiApplication::styleHints()->setColorScheme(wanted);
    if (QGuiApplication::styleHints()->colorScheme() == wanted && isDark() == dark)
        return;
    // The platform theme ignored the request (e.g. KDE, whose style reads the
    // desktop colour scheme itself): Fusion with an explicit palette.
    if (dark) QApplication::setStyle(new DarkFusionStyle());
    else QApplication::setStyle(QStringLiteral("Fusion"));
    QApplication::setPalette(dark ? darkPalette() : QApplication::style()->standardPalette());
}

QIcon logo() {
    QIcon ic;
    QSvgRenderer r(QStringLiteral(":/logo/logo.svg"));
    for (int size : {16, 32, 48, 64, 128, 256}) {
        QImage img(size, size, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        QPainter p(&img);
        r.render(&p);
        ic.addPixmap(QPixmap::fromImage(img));
    }
    return ic;
}

QIcon windowIcon() {
#ifdef Q_OS_LINUX
    return QIcon::fromTheme(QGuiApplication::desktopFileName(), logo());
#else
    return logo();
#endif
}

QCursor waitCursor() { return cursor(Qt::WaitCursor); }

QCursor cursor(Qt::CursorShape shape) {
#ifdef Q_OS_MACOS
    // Qt's own images for these shapes (qcocoacursor.mm), with their hot spots.
    const char *name = nullptr;
    int hx = -1, hy = -1;
    if (shape == Qt::WaitCursor || shape == Qt::BusyCursor) name = "spincursor.png";
    else if (shape == Qt::SizeAllCursor) { name = "sizeallcursor.png"; hx = 8; hy = 8; }
    if (name) {
        QImage img(QStringLiteral(":/qt-project.org/mac/cursors/images/") + QLatin1String(name));
        if (!img.isNull()) {
            img.setColorSpace(QColorSpace());
            return QCursor(QPixmap::fromImage(img), hx, hy);
        }
        // Without Qt's image, a system cursor rather than the crashing path.
        return QCursor(shape == Qt::SizeAllCursor ? Qt::ClosedHandCursor : Qt::ArrowCursor);
    }
#endif
    return QCursor(shape);
}

}  // namespace Theme

#include "Theme.moc"
