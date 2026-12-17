#!/bin/bash
# (c) 2005-2026 by Panayotis Katsaloulis
# SPDX-License-Identifier: AGPL-3.0-only
# This file is part of Jubler.

# Collects jubler.exe and everything it loads into one folder, for the
# installer. Runs in an MSYS2 UCRT64 shell: deploy.sh <build dir> <target dir>
set -euo pipefail

build=$1
out=$2
prefix=${MINGW_PREFIX:-/ucrt64}

rm -rf "$out"
mkdir -p "$out"
cp "$build/jubler.exe" "$out/"

# Qt: its libraries, the plugins the modules need (platform, styles, image
# formats, the SVG icon engine, TLS) and Qt's own translations.
windeployqt6 --release --no-compiler-runtime --no-system-d3d-compiler --no-opengl-sw "$out/jubler.exe"

# Everything else: libmpv and FFmpeg, hunspell, OpenSSL, and the libraries all
# of them load in turn (windeployqt does not follow non-Qt dependencies). ntldd -R
# follows the whole tree, so the executable and the plugins are read once, and
# then only what that added. System DLLs stay out.
dependencies() {   # the /ucrt64/bin libraries the given files load, recursively
    ntldd -R "$@" 2>/dev/null | awk '{print $3}' | tr '\\' '/' \
        | while IFS= read -r p; do [ -n "$p" ] && cygpath -u "$p"; done \
        | grep -i "^$prefix/bin/" | sort -u
}
mapfile -t scan < <(find "$out" -type f \( -iname '*.exe' -o -path "$out/*/*.dll" \))
while [ "${#scan[@]}" -gt 0 ]; do
    added=()
    while IFS= read -r dll; do
        name=$(basename "$dll")
        if [ ! -e "$out/$name" ]; then
            cp "$dll" "$out/"
            added+=("$out/$name")
        fi
    done < <(dependencies "${scan[@]}")
    scan=("${added[@]}")
done

# The build keeps the symbols in the executable; the libraries come stripped.
strip "$out/jubler.exe"

# ICU's data with only what Qt uses (packaging/icu-trim.py), in place of the
# library under the same name. A data-only DLL: an entry point that does nothing.
icudata=$(find "$out" -maxdepth 1 -name 'libicudt*.dll' | head -n 1)
work=$(mktemp -d)
asm=$(python3 "$(dirname "$0")/../icu-trim.py" "$icudata" "$work" pe)
printf 'int __stdcall DllEntry(void *h, unsigned r, void *p) { (void) h; (void) r; (void) p; return 1; }\n' > "$work/entry.c"
gcc -shared -nostdlib -Wl,-e,DllEntry -o "$icudata" "$asm" "$work/entry.c"
rm -rf "$work"

echo "Deployed $(find "$out" -type f | wc -l) files into $out"
