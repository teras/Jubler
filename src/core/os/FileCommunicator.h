/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <QByteArray>
#include <QString>
#include <memory>

class Subtitles;
class SubFile;
class MediaFile;
class SubFormat;

// File I/O for subtitles, port of the Java `FileCommunicator`: raw read,
// charset detection/decoding, safe save with error messages, extension
// stripping, last-directory preference.
namespace FileCommunicator {

// The whole file, or a null array when unreadable (read exactly once).
QByteArray loadRawBytes(const QString &path);
// Decoded text of the file (see detectAndDecode), or null on failure.
QString load(SubFile &sfile, bool debug = false);
// Detect the encoding of `bytes` and decode: BOM → UTF-16/32 without BOM →
// strict UTF-8 → the CJK default (strict) → the 8-bit default (relaxed).
// Records the encoding, whether a BOM was there and whether lines end with a
// bare LF in `sfile`. Null when
// nothing decodes or the bytes are binary.
QString detectAndDecode(SubFile &sfile, const QByteArray &bytes, bool debug);
// Decode with a named charset. Malformed input fails; unmappable characters
// fail when `strict`, become U+FFFD otherwise. Line endings are normalised
// to '\n', a final newline is guaranteed and one extra '\n' appended. A BOM
// is stripped. Null on failure (unknown charset, malformed, empty).
QString decodeFrom(const QByteArray &bytes, const QString &encoding, bool strict);
// Line endings to '\n' and exactly two trailing newlines: what every parser
// expects of its input, whatever the text came from. Idempotent.
QString prepareForParsing(QString text);
// The BOM-declared encoding or null: "UTF-8", "UTF-16" (big-endian, written
// back with its mark), "UTF-16LE", "X-UTF-32BE-BOM", "X-UTF-32LE-BOM".
QString bomEncoding(const QByteArray &bytes);
// UTF-16 or UTF-32 without a byte-order mark, told by where the zero bytes of
// the (mostly ASCII) text fall: "UTF-16LE", "UTF-16BE", "UTF-32LE",
// "UTF-32BE", or null.
QString unmarkedUnicodeEncoding(const QByteArray &bytes);
// Not text in any encoding: zero bytes or many control characters outside a
// UTF-16/UTF-32 layout (a video, an audio file, an image).
bool looksBinary(const QByteArray &bytes);
// Nothing but white space (and a BOM): no subtitles, whatever the format.
bool isBlank(const QByteArray &raw);
// Why the raw bytes of `path` give no subtitles before any parsing: the file
// could not be read, it is blank, or no charset decodes it.
enum class LoadFailure { Unreadable, Empty, Binary, Encoding };
LoadFailure loadFailure(const QString &path, const QByteArray &raw);

// The format a document is saved in under `path`: the one its extension
// names (`selected` when it has that extension as well, since several formats
// share "txt" and "sub"); for no or an unknown extension `selected`, and then
// `appendExtension` is set.
std::shared_ptr<SubFormat> formatForSaving(const QString &path, const std::shared_ptr<SubFormat> &selected, bool &appendExtension);

// Write the document. Returns null on success or the (translated) error
// message. The write is atomic: the original is only replaced by a
// completely written file.
QString save(const Subtitles &subs, const SubFile &sfile, const MediaFile *media);

QString stripFileFromSubExtension(const QString &path);
QString stripFileFromExtension(const QString &path);
QString getDefaultDirPath();
void setDefaultDir(const QString &dir);
void deleteRecursive(const QString &dir);

}  // namespace FileCommunicator
