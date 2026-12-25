/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#include "core/os/FileCommunicator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include "core/os/Charsets.h"
#include <algorithm>
#include <stdexcept>

#include "core/formats/SubFormat.h"
#include "core/i18n/I18N.h"
#include "core/options/Options.h"
#include "core/options/Prefs.h"
#include "core/os/Debug.h"
#include "core/os/SystemDependent.h"
#include "core/subs/SubFile.h"
#include "core/subs/Subtitles.h"

namespace FileCommunicator {

QByteArray loadRawBytes(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    return f.readAll();
}

namespace {
int bomLength(const QByteArray &bytes) {
    const auto *b = reinterpret_cast<const unsigned char *>(bytes.constData());
    const qsizetype n = bytes.size();
    if (n >= 4 && ((b[0] == 0xFF && b[1] == 0xFE && b[2] == 0 && b[3] == 0) || (b[0] == 0 && b[1] == 0 && b[2] == 0xFE && b[3] == 0xFF))) return 4;
    if (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) return 3;
    if (n >= 2 && ((b[0] == 0xFE && b[1] == 0xFF) || (b[0] == 0xFF && b[1] == 0xFE))) return 2;
    return 0;
}

constexpr qsizetype SAMPLE = 64 * 1024;   // enough to tell, cheap on a large file
}  // namespace

QString bomEncoding(const QByteArray &bytes) {
    const auto *b = reinterpret_cast<const unsigned char *>(bytes.constData());
    switch (bomLength(bytes)) {
        case 4: return b[0] == 0xFF ? QStringLiteral("X-UTF-32LE-BOM") : QStringLiteral("X-UTF-32BE-BOM");
        case 3: return QStringLiteral("UTF-8");
        // "UTF-16" is big-endian with a mark (Java), so it writes the file back
        // as it was; a little-endian file is kept so with its mark added.
        case 2: return b[0] == 0xFE ? QStringLiteral("UTF-16") : QStringLiteral("UTF-16LE");
        default: return QString();
    }
}

QString unmarkedUnicodeEncoding(const QByteArray &bytes) {
    if (bomLength(bytes)) return QString();
    const auto *b = reinterpret_cast<const unsigned char *>(bytes.constData());
    const qsizetype n = std::min(bytes.size(), SAMPLE);
    if (n < 4) return QString();
    qsizetype zero[4] = {0, 0, 0, 0};
    for (qsizetype i = 0; i < n; ++i)
        if (!b[i]) ++zero[i % 4];
    const double quads = double(n / 4);
    // UTF-32: the two high bytes of every BMP character are zero, the lowest one almost never.
    if (zero[2] >= quads * 0.95 && zero[3] >= quads * 0.95 && zero[0] < quads * 0.05) return QStringLiteral("UTF-32LE");
    if (zero[0] >= quads * 0.95 && zero[1] >= quads * 0.95 && zero[3] < quads * 0.05) return QStringLiteral("UTF-32BE");
    // UTF-16: digits, time stamps and punctuation (ASCII) give zero high bytes
    // on one side only, even in a text of another script.
    const double pairs = double(n / 2);
    const qsizetype even = zero[0] + zero[2], odd = zero[1] + zero[3];
    if (odd >= pairs * 0.2 && even < pairs * 0.02) return QStringLiteral("UTF-16LE");
    if (even >= pairs * 0.2 && odd < pairs * 0.02) return QStringLiteral("UTF-16BE");
    return QString();
}

bool looksBinary(const QByteArray &bytes) {
    if (bomLength(bytes) || !unmarkedUnicodeEncoding(bytes).isNull()) return false;
    const qsizetype n = std::min(bytes.size(), SAMPLE);
    qsizetype controls = 0;
    for (qsizetype i = 0; i < n; ++i) {
        const uchar c = uchar(bytes.at(i));
        if (c == 0) return true;
        // Tab, line feed, vertical tab, form feed, carriage return, DOS end of file, escape.
        if (c < 0x20 && c != 0x09 && c != 0x0A && c != 0x0B && c != 0x0C && c != 0x0D && c != 0x1A && c != 0x1B) ++controls;
    }
    return controls * 50 > n;   // over 2 %
}

bool isBlank(const QByteArray &raw) {
    QByteArray rest = raw.mid(bomLength(raw));
    rest.replace('\0', QByteArray());   // UTF-16 white space is its ASCII byte and a zero
    return rest.trimmed().isEmpty();
}

LoadFailure loadFailure(const QString &path, const QByteArray &raw) {
    const QFileInfo info(path);
    if (raw.isNull() && (!info.isFile() || !info.isReadable()))
        return LoadFailure::Unreadable;
    if (isBlank(raw)) return LoadFailure::Empty;
    return looksBinary(raw) ? LoadFailure::Binary : LoadFailure::Encoding;
}

SubFormatPtr formatForSaving(const QString &path, const SubFormatPtr &selected, bool &appendExtension) {
    const QString ext = QFileInfo(path).suffix();
    appendExtension = false;
    if (!ext.isEmpty()) {
        if (selected && selected->getExtension().compare(ext, Qt::CaseInsensitive) == 0)
            return selected;
        if (SubFormatPtr byExt = Availabilities::formats().findFromExtension(ext))
            return byExt;
    }
    appendExtension = true;
    return selected;
}

namespace {
// decodeFrom() before prepareForParsing(): the file's own line endings intact.
QString decodeRaw(const QByteArray &bytesIn, const QString &encoding, bool strict) {
    bool error = false;
    QString text = Charsets::decode(bytesIn, encoding, &error);
    if (text.isNull())
        return QString();   // unknown charset
    // Malformed and unmappable input are reported alike. A single-byte charset
    // has no malformed sequences, so there an error is an unmappable byte,
    // which the relaxed pass keeps as U+FFFD; in a multi-byte charset it is
    // malformed input, which fails in both modes.
    if (error && (strict || !Options::isSingleByteCharset(encoding)))
        return QString();
    if (text.startsWith(QChar(0xFEFF)))
        text.remove(0, 1);
    if (text.isEmpty())
        return QString();
    return text;
}

// The first line terminator is a bare LF.
bool usesLFLineEnds(const QString &text) {
    const int nl = text.indexOf(QLatin1Char('\n'));
    return nl >= 0 && (nl == 0 || text.at(nl - 1) != QLatin1Char('\r'));
}
}  // namespace

QString decodeFrom(const QByteArray &bytesIn, const QString &encoding, bool strict) {
    const QString text = decodeRaw(bytesIn, encoding, strict);
    return text.isNull() ? text : prepareForParsing(text);
}

QString prepareForParsing(QString text) {
    // A line terminator is how a text file separates lines, never part of what
    // a line says: CRLF and a lone CR become '\n' so no '\r' ever reaches a
    // subtitle (it is invisible in the editor, but libass draws it in the
    // preview as a missing glyph). Then a final newline is guaranteed and one
    // more added for the block-based parsers.
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    if (!text.endsWith(QLatin1String("\n\n")))   // already prepared: nothing to add
        text += text.endsWith(QLatin1Char('\n')) ? QStringLiteral("\n") : QStringLiteral("\n\n");
    return text;
}

QString detectAndDecode(SubFile &sfile, const QByteArray &bytes, bool debug) {
    if (bytes.isNull() || looksBinary(bytes))
        return QString();
    struct Step { QString label, encoding; bool strict; };
    QList<Step> steps;
    const QString bom = bomEncoding(bytes);
    if (!bom.isNull())
        steps.append({QStringLiteral("BOM: ") + bom, bom, false});
    if (const QString unmarked = unmarkedUnicodeEncoding(bytes); !unmarked.isNull())
        steps.append({QStringLiteral("unmarked Unicode: ") + unmarked, unmarked, true});
    steps.append({QStringLiteral("UTF-8"), QStringLiteral("UTF-8"), true});
    const QString cjk = Options::getDefaultEncodingCjk();
    if (!cjk.isEmpty())
        steps.append({QStringLiteral("CJK: ") + cjk, cjk, true});
    // An ISO-8859-1 floor reads bytes 0x80–0x9F as control characters, where
    // a file almost always means windows-1252 (’ “ ” … œ €): then it is that.
    QString floor = Options::getDefaultEncoding8bit();
    if (Options::isLatin1Charset(floor)
            && std::any_of(bytes.begin(), bytes.end(), [](char c) { return uchar(c) >= 0x80 && uchar(c) <= 0x9F; }))
        floor = QStringLiteral("windows-1252");
    steps.append({QStringLiteral("8-bit floor: ") + floor, floor, false});
    for (const Step &s : steps) {
        const QString text = decodeRaw(bytes, s.encoding, s.strict);
        if (!text.isNull()) {
            sfile.setEncoding(s.encoding);
            sfile.setByteOrderMark(s.encoding == bom);
            sfile.setLFLineEnds(usesLFLineEnds(text));
            if (debug)
                Debug::debug(QStringLiteral("Decoded with ") + s.label);
            return prepareForParsing(text);
        }
    }
    return QString();
}

QString load(SubFile &sfile, bool debug) {
    return detectAndDecode(sfile, loadRawBytes(sfile.getSaveFile()), debug);
}

QString save(const Subtitles &subs, const SubFile &sfile, const MediaFile *media) {
    const QString outfile = sfile.getSaveFile();
    const QFileInfo info(outfile);
    if (!SystemDependent::canWrite(info.absolutePath()) || (info.exists() && !SystemDependent::canWrite(outfile)))
        return __("File {0} is unwritable", outfile);
    SubFormatPtr format = sfile.getFormat();
    if (!format)
        return __("Error while saving file {0}.", outfile);
    format = format->newInstance();
    format->updateFormat(sfile);
    SubFormat::SaveError error;
    if (!format->produce(subs, outfile, media, error)) {
        if (error.kind == SubFormat::SaveError::Encoding) return error.message;
        return __("Input/Ouput error while saving file {0}.", outfile) + QLatin1String(" : \n") + error.message;
    }
    return QString();
}

QString stripFileFromSubExtension(const QString &path) {
    const QString lower = path.toLower();
    const AvailSubFormats &formats = Availabilities::formats();
    for (int i = 0; i < formats.size(); ++i) {
        const QString ext = QLatin1Char('.') + formats.get(i)->getExtension().toLower();
        if (lower.endsWith(ext))
            return path.left(lower.length() - ext.length());
    }
    return path;
}

QString stripFileFromExtension(const QString &path) {
    const int pos = path.lastIndexOf(QLatin1Char('.'));
    return pos > 0 ? path.left(pos) : path;
}

// Qt's own form, with '/' on every system; a folder remembered by the Java
// Jubler on Windows has backslashes. Shown to the user through displayPath.
QString getDefaultDirPath() {
    QString c = QDir::fromNativeSeparators(Prefs::getString(QStringLiteral("system.lastdirpath"), QDir::homePath() + QLatin1Char('/')));
    if (!c.endsWith(QLatin1Char('/')))
        c += QLatin1Char('/');
    return c;
}

void setDefaultDir(const QString &dir) {
    if (!QFileInfo(dir).isDir())
        throw std::invalid_argument(__("File {0} is not a directory", dir).toStdString());
    Prefs::set(QStringLiteral("system.lastdirpath"), QDir::fromNativeSeparators(dir) + QLatin1Char('/'));
}

void deleteRecursive(const QString &dir) {
    QFileInfo fi(dir);
    if (!fi.exists()) return;
    if (fi.isDir())
        QDir(dir).removeRecursively();
    else
        QFile::remove(dir);
}

}  // namespace FileCommunicator
