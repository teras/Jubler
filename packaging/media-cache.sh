# (c) 2005-2026 by Panayotis Katsaloulis
# SPDX-License-Identifier: AGPL-3.0-only
# This file is part of Jubler.

# What build-media.sh installs, kept between CI runs (sourced by each
# platform's build-media.sh). With MEDIA_CACHE set, every install also goes
# under $MEDIA_CACHE/root, and $MEDIA_CACHE/stamp names the versions it was
# built from; a later run with the same versions copies it over the prefix
# instead of building, as long as the libraries still load on that system.
# After a build, $MEDIA_CACHE.rebuilt tells the workflow to save it.
# Without MEDIA_CACHE everything is built as before.

# media_cache_restore <stamp> <prefix>: the cached files over the prefix, if
# they were built from these versions.
media_cache_restore() {
    [ -n "${MEDIA_CACHE:-}" ] && [ -f "$MEDIA_CACHE/stamp" ] && [ -d "$MEDIA_CACHE/root$2" ] || return 1
    [ "$(cat "$MEDIA_CACHE/stamp")" = "$1" ] || { echo "media cache: built from $(cat "$MEDIA_CACHE/stamp"), now $1"; return 1; }
    cp -a "$MEDIA_CACHE/root$2/." "$2/"
    echo "media cache: $1"
}

# media_cache_start: before a build, an empty cache to fill.
media_cache_start() {
    [ -n "${MEDIA_CACHE:-}" ] || return 0
    rm -rf "${MEDIA_CACHE:?}/root" "${MEDIA_CACHE:?}/stamp" "${MEDIA_CACHE:?}.rebuilt"
    mkdir -p "$MEDIA_CACHE/root"
}

# media_cache_make: after "make install", the same into the cache.
media_cache_make() {
    [ -n "${MEDIA_CACHE:-}" ] || return 0
    make install DESTDIR="$MEDIA_CACHE/root" >/dev/null
}

# media_cache_meson <prefix>: after "meson install", the same into the cache.
media_cache_meson() {
    [ -n "${MEDIA_CACHE:-}" ] || return 0
    meson install -C build --destdir "$MEDIA_CACHE/root" >/dev/null
    # MSYS2's meson sees the prefix as a Windows path (D:/a/.../ucrt64) and puts
    # it under the destination without the drive; make puts it as /ucrt64.
    command -v cygpath >/dev/null || return 0
    win=$(cygpath -m "$1")
    rel=${win#?:/}
    if [ "$rel" != "${1#/}" ] && [ -d "$MEDIA_CACHE/root/$rel" ]; then
        mkdir -p "$MEDIA_CACHE/root$1"
        cp -a "$MEDIA_CACHE/root/$rel/." "$MEDIA_CACHE/root$1/"
        rm -rf "${MEDIA_CACHE:?}/root/${rel%%/*}"
    fi
}

# media_cache_done <stamp>: the cache is complete, and to be saved.
media_cache_done() {
    [ -n "${MEDIA_CACHE:-}" ] || return 0
    printf '%s\n' "$1" > "$MEDIA_CACHE/stamp"
    : > "$MEDIA_CACHE.rebuilt"
}
