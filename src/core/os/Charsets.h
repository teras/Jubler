/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QByteArray>
#include <QString>
#include <QStringList>

// The charsets subtitle files are written in: the Qt/ICU converters, plus
// built-in tables (generated from the Java runtime) for the ones ICU lacks
// but subtitles still use (ISO-8859-16, x-SJIS_0213), and the UTF-32 "with
// BOM" charsets. The other Java-only charsets (classic Mac OS, EBCDIC and
// IBM/Solaris variants, Johab) are not offered.
namespace Charsets {

bool isSupported(const QString &name);
// The runtime name to show and store (the Java name for built-in tables).
QString canonicalName(const QString &name);
// Qt's codecs and the built-in ones, sorted case-insensitively.
QStringList availableNames();
// Every character takes one byte (Java: encoder maxBytesPerChar == 1).
bool isSingleByte(const QString &name);

// Null for an unknown charset. Malformed or unmappable input becomes U+FFFD
// and sets `*error`.
QString decode(const QByteArray &bytes, const QString &name, bool *error = nullptr);

enum class EncodeStatus { Ok, UnknownCharset, Unmappable };
// As the Java: "UTF-16" is written big-endian with a byte-order mark, "UTF-32"
// big-endian without one (without a mark both are read big-endian). An unmappable character becomes '?' and reports Unmappable.
QByteArray encode(const QString &text, const QString &name, EncodeStatus *status = nullptr);
// The byte-order mark to put before text encoded with `name` (UTF-8,
// UTF-16LE/BE, UTF-32LE/BE); empty for the other charsets and for those whose
// encoder writes its own ("UTF-16", the "-BOM" ones).
QByteArray byteOrderMark(const QString &name);

}  // namespace Charsets
