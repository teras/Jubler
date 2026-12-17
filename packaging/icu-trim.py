#!/usr/bin/env python3
# (c) 2005-2026 by Panayotis Katsaloulis
# SPDX-License-Identifier: AGPL-3.0-only
# This file is part of Jubler.

"""ICU's data library with only what Qt uses, for the packages.

Qt takes from ICU the converters (QStringConverter: the 8-bit and the CJK
charsets), collation (QCollator), case mapping, normalization and the locale
data these resolve through. Its locale names, formats, time zones and text
boundaries are Qt's own, so the localized names of languages, regions,
currencies, units and zones, transliteration, spelled-out numbers and ICU's
break iterators (about 60% of the data) are left out.

The data is read from the data library the package would carry (whichever ICU
version that is), rewritten without those items (ICU's common data format: a
table of contents of names and offsets, then the items) and written out as an
assembly file that defines the same symbol, for the platform's compiler to
turn into a library of the same name:
    icu-trim.py <libicudata> <work dir> <elf|pe|macho>
prints the path of the assembly file.
"""

import os
import re
import struct
import sys

# The trees of the data that Qt never reaches.
DROP = ('brkitr/', 'curr/', 'lang/', 'rbnf/', 'region/', 'translit/', 'unit/', 'zone/')


def find_data(blob):
    """Offset of ICU's common data in a library: its header, then 'CmnD'."""
    for m in re.finditer(rb'\xda\x27', blob):
        start = m.start() - 2
        if start >= 0 and blob[start + 12:start + 16] == b'CmnD':
            return start
    sys.exit('error: no ICU common data in the library')


def align16(n):
    return (n + 15) & ~15


def item_end(blob, offset, name, limit):
    """Where an item ends. Items run up to the next one; the last runs up to
    the end of the data, which the library does not record: for a resource
    bundle (the last item is a locale's) its own size, else the library's end."""
    if name.endswith('.res'):
        header = struct.unpack_from('<H', blob, offset)[0]
        data = offset + header
        top = struct.unpack_from('<I', blob, data + 4 + 4 * 3)[0]   # URES_INDEX_BUNDLE_TOP, in 32-bit units
        end = data + 4 * top
        if offset < end <= limit:
            return end
    return limit


def trim(blob, start):
    """The common data without the dropped items: (data, package, kept, total)."""
    header = struct.unpack_from('<H', blob, start)[0]
    toc = start + header
    count = struct.unpack_from('<I', blob, toc)[0]
    entries = [struct.unpack_from('<II', blob, toc + 4 + 8 * i) for i in range(count)]
    names = [blob[toc + n:blob.index(b'\0', toc + n)].decode() for n, _ in entries]
    package = names[0].split('/', 1)[0]
    items = []
    for i, (name, (_, data)) in enumerate(zip(names, entries)):
        begin = toc + data
        end = toc + entries[i + 1][1] if i + 1 < count else item_end(blob, begin, name, len(blob))
        items.append((name, blob[begin:end]))
    kept = [(n, d) for n, d in items if not n.split('/', 1)[1].startswith(DROP)]
    # The same header, then the table of contents, the names and the items,
    # each item 16-byte aligned; offsets count from the table of contents.
    table = 4 + 8 * len(kept)
    name_area = b''.join(n.encode() + b'\0' for n, _ in kept)
    out = bytearray(blob[start:toc])
    offsets, pos, at = [], table, table + len(name_area)
    for n, d in kept:
        at = align16(header + at) - header
        offsets.append((pos, at))
        pos += len(n) + 1
        at += len(d)
    out += struct.pack('<I', len(kept))
    for n_off, d_off in offsets:
        out += struct.pack('<II', n_off, d_off)
    out += name_area
    for (n, d), (_, d_off) in zip(kept, offsets):
        out += b'\0' * (header + d_off - len(out))
        out += d
    return bytes(out), package, [n for n, _ in kept], len(items)


def main():
    lib, work, fmt = sys.argv[1:4]
    os.makedirs(work, exist_ok=True)
    blob = open(lib, 'rb').read()
    start = find_data(blob)
    data, package, kept, total = trim(blob, start)
    if not kept or len(kept) == total or not any(n.endswith('.cnv') for n in kept):
        sys.exit('error: the trimmed data is not what was asked for')
    trimmed = os.path.join(work, package + '.dat')
    with open(trimmed, 'wb') as f:
        f.write(data)
    # The symbol the library defines: icudt<version>_dat.
    version = re.search(rb'icudt(\d+)_dat', blob)
    if not version:
        sys.exit('error: no icudt<version>_dat symbol name in the library')
    symbol = 'icudt%s_dat' % version.group(1).decode()
    section = {'elf': '.section .rodata', 'pe': '.section .rdata,"dr"', 'macho': '.section __TEXT,__const'}[fmt]
    if fmt == 'macho':
        symbol = '_' + symbol
    asm = os.path.join(work, 'icudata.S')
    # The assembler reads backslashes as escapes: Windows paths with slashes.
    incbin = os.path.abspath(trimmed).replace('\\', '/')
    with open(asm, 'w') as f:
        f.write(f'{section}\n.globl {symbol}\n.balign 16\n{symbol}:\n.incbin "{incbin}"\n')
        if fmt == 'pe':
            f.write(f'.section .drectve\n.ascii " -export:{symbol},data"\n')
        if fmt == 'elf':
            f.write('.section .note.GNU-stack,"",@progbits\n')
    print(f'{total} items -> {len(kept)}, {len(data) / 1048576:.1f} MB', file=sys.stderr)
    print(asm)


if __name__ == '__main__':
    main()
