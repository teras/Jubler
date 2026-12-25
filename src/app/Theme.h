/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QSize>

#include <QCursor>
#include <QFont>
#include <QIcon>
#include <QImage>
#include <QPixmap>
#include <QString>

#include <functional>

class QLabel;
class QObject;

// Icon loading with the Java `IconStatus` filters, port of `Theme`.
namespace Theme {

// DARK: the Java DarkIconFilter of the tri-state style buttons ("unspecified").
enum class IconStatus { NORMAL, PRESSED, ROLLOVER, ERROR, MONOCHROME, SELECTED_PEN, PINK, YELLOW, CYAN, DARK };

// Base size the Java build rendered icons at (Qt applies the UI scale).
int iconSize();
// The size an SVG icon declares (its width/height), as the Java shows it by default.
// `font` changed by the Java's deriveFont(size + javaPixels): the Java's sizes
// are pixels at 96 dpi, the port keeps points (0.75 pt a pixel) so that the
// desktop's font DPI setting still applies.
QFont adjustFont(QFont font, double javaPixels);
QSize naturalSize(const QString &name, double factor = 1.0);   // × the Java's loadIcon factor
// An icon by resource name ("bold" → :/icons/bold.svg) with an optional
// status filter. Drawn when shown, with the palette of
// that moment, so it follows a change between Light and Dark.
QIcon icon(const QString &name, IconStatus status = IconStatus::NORMAL);
QPixmap pixmap(const QString &name, int size, IconStatus status = IconStatus::NORMAL);
QImage filtered(const QImage &src, IconStatus status);
// True when the palette is dark (window background luminance).
bool isDark();
// `fn` runs whenever the application palette changes (the system switching
// between Light and Dark while Jubler runs), for as long as `context` lives:
// for colours and pixmaps worked out from the palette once.
void onPaletteChange(QObject *context, std::function<void()> fn);
// The label shows `pixmap(name, width, status)`, drawn again when the palette changes.
void setLabelPixmap(QLabel *label, const QString &name, int width, IconStatus status = IconStatus::NORMAL);
// Apply the "Theme variation" preference (0 AUTO, 1 LIGHT, 2 DARK) once,
// before the first window: through Qt's colour scheme where the platform
// supports it, otherwise with an explicit light/dark palette.
void applyVariation(int variation);
// The application logo in several sizes.
QIcon logo();
// The windows' icon: on Linux the icon theme's entry named after the desktop file, so the
// compositor is given an icon name (drawn at any size) instead of fixed-size pixels; the logo
// when the theme has none.
QIcon windowIcon();
// The pointer while the application waits. On macOS Qt draws it from an image
// with a colour profile, and Qt 6.11.0-6.11.1 crash handing such an image to
// the system (QTBUG-147602): the same image, without the profile.
QCursor waitCursor();
// The cursor of a shape. On macOS, Qt 6.11.0-6.11.1 draw some shapes (the move cursor)
// from an image with a colour profile and crash handing it to the system (QTBUG-147602):
// those come from the same image without its profile.
QCursor cursor(Qt::CursorShape shape);

}  // namespace Theme
