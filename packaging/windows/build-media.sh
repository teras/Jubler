#!/bin/bash
# (c) 2005-2026 by Panayotis Katsaloulis
# SPDX-License-Identifier: AGPL-3.0-only
# This file is part of Jubler.

# FFmpeg, libplacebo and libmpv for the Windows build, with only what Jubler
# uses. MSYS2's builds carry every encoder, network protocol and filter library
# (x265, aom, SVT-AV1, librsvg, gnutls, VapourSynth with Python, shaderc, ...),
# about half of the installed size; Jubler only plays and decodes local files,
# and draws with OpenGL. The versions are MSYS2's own, so the rest of its
# libraries (libass) match them, and the results are installed over MSYS2's,
# under the same names: the build and deploy.sh then take them as they are.
# Runs in an MSYS2 UCRT64 shell:
#   build-media.sh <ffmpeg version> <libplacebo version> <mpv version>
# (also: PREFIX, DESTDIR, and FFMPEG_EXTRA / MESON_EXTRA for a cross build;
# MEDIA_CACHE: see packaging/media-cache.sh).
set -euo pipefail
. "$(dirname "$0")/../media-cache.sh"

FFMPEG_VERSION=$1
PLACEBO_VERSION=$2
MPV_VERSION=$3
PREFIX=${PREFIX:-$MINGW_PREFIX}
WORK=${WORK:-$PWD/build-media}
JOBS=$(nproc)
STAMP="FFmpeg $FFMPEG_VERSION, libplacebo $PLACEBO_VERSION, mpv $MPV_VERSION"

# Every library built here is there, with all it loads directly on this system
# (Windows' own API sets are resolved by the system, not as files). Not the
# whole tree: deep down, Windows' own DLLs name optional ones that a machine
# may lack and nothing here ever loads.
media_check() {
    local dll missing
    for dll in "$PREFIX"/bin/{avutil,swresample,swscale,avcodec,avformat,avfilter,avdevice}-[0-9]*.dll \
               "$PREFIX"/bin/libplacebo-[0-9]*.dll "$PREFIX"/bin/libmpv-2.dll; do
        [ -f "$dll" ] || { echo "$dll is missing" >&2; return 1; }
        missing=$(ntldd "$dll" 2>/dev/null | grep "not found" | grep -viE '^[[:space:]]*(api|ext)-ms-' || true)
        [ -z "$missing" ] || { echo "$dll needs: $missing" >&2; return 1; }
    done
}
if [ -z "${DESTDIR:-}" ]; then
    media_cache_restore "$STAMP" "$PREFIX" && media_check && exit 0
fi
media_cache_start

mkdir -p "$WORK"
cd "$WORK"

# --- FFmpeg: decoders, demuxers and parsers, nothing that writes or connects ---
# libdav1d for AV1 in software, the Windows hardware decoders, zlib for the
# compressed tracks of Matroska.
# avfilter only with the filters libmpv inserts itself (format conversion,
# deinterlacing, rotation; its speed change is its own scaletempo2, and Jubler
# sets none); avdevice without devices (libmpv needs both libraries).
[ -d "ffmpeg-$FFMPEG_VERSION" ] || curl -fsSL "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz" | tar -xJ
cd "ffmpeg-$FFMPEG_VERSION"
# shellcheck disable=SC2086
./configure --prefix="$PREFIX" --target-os=mingw32 --arch=x86_64 \
    --enable-shared --disable-static --disable-programs --disable-doc --disable-debug \
    --disable-autodetect --disable-network \
    --disable-encoders --disable-muxers --disable-indevs --disable-outdevs \
    --disable-filters --enable-filter=buffer,buffersink,abuffer,abuffersink,format,aformat,null,anull,scale,aresample,bwdif,yadif,rotate,vflip,hflip,transpose \
    --enable-libdav1d --enable-zlib --enable-w32threads \
    --enable-d3d11va --enable-d3d12va --enable-dxva2 \
    ${FFMPEG_EXTRA:-}
# What the preview and the embedded subtitles need is there.
for d in h264 hevc libdav1d vp8 vp9 mpeg2video mpeg4 aac ac3 eac3 dca truehd flac mp3 vorbis opus pcm_s16le \
         subrip ass ssa webvtt movtext text ccaption; do
    grep -q "^#define CONFIG_$(echo "$d" | tr a-z A-Z)_DECODER 1" config_components.h || { echo "error: no $d decoder" >&2; exit 1; }
done
make -j"$JOBS"
make install DESTDIR="${DESTDIR:-}"
media_cache_make
cd "$WORK"

# --- libplacebo: the OpenGL renderer only (no Vulkan, Direct3D 11, shaderc) ----
[ -d "libplacebo-$PLACEBO_VERSION" ] || git clone -q --depth 1 --branch "v$PLACEBO_VERSION" --recurse-submodules \
    --shallow-submodules https://code.videolan.org/videolan/libplacebo.git "libplacebo-$PLACEBO_VERSION"
cd "libplacebo-$PLACEBO_VERSION"
# shellcheck disable=SC2086
meson setup build --prefix="$PREFIX" --buildtype=release ${MESON_EXTRA:-} \
    -Dvulkan=disabled -Dd3d11=disabled -Dglslang=disabled -Dshaderc=disabled -Dlibdovi=disabled \
    -Ddemos=false -Dtests=false -Dbench=false -Dfuzz=false
meson compile -C build
meson install -C build ${DESTDIR:+--destdir "$DESTDIR"}
media_cache_meson "$PREFIX"
cd "$WORK"

# --- libmpv: OpenGL rendering for Qt, the hardware decoders, no scripting -----
[ -d "mpv-$MPV_VERSION" ] || curl -fsSL "https://github.com/mpv-player/mpv/archive/refs/tags/v$MPV_VERSION.tar.gz" | tar -xz
cd "mpv-$MPV_VERSION"
# Outputs and inputs Jubler never uses (terminal pictures, network streams,
# DVD-Audio, screenshots, Xv, sndio), each only if this mpv version has it.
off=
for o in sixel caca libcurl dvda jpeg xv sndio; do
    grep -q "option('$o'" meson.options && off="$off -D$o=disabled"
done
# The D3D11 video filter (hardware decoding) uses d3d11_helpers, but mpv builds
# them only with its own D3D11 or ANGLE output, which Jubler does not need, so
# they are also built whenever D3D hardware decoding is.
sed -i "s/^if features\['d3d11'\] or features\['egl-angle-win32'\] or (features\['vulkan'\] and win32)\$/& or (win32 and get_option('d3d-hwaccel').allowed())/" meson.build
grep -q "^if features\['d3d11'\].*get_option('d3d-hwaccel')" meson.build || { echo "mpv: d3d11_helpers not added for D3D hardware decoding" >&2; exit 1; }
# shellcheck disable=SC2086
meson setup build --prefix="$PREFIX" --buildtype=release ${MESON_EXTRA:-} $off \
    -Dlibmpv=true -Dcplayer=false -Dtests=false -Dmanpage-build=disabled -Dhtml-build=disabled \
    -Dlua=disabled -Djavascript=disabled -Dvapoursynth=disabled -Drubberband=disabled \
    -Dlibarchive=disabled -Dlibbluray=disabled -Ddvdnav=disabled -Dcdda=disabled -Dzimg=disabled \
    -Dvulkan=disabled -Dshaderc=disabled -Dspirv-cross=disabled -Dd3d11=disabled \
    -Degl-angle=disabled -Degl-angle-lib=disabled -Degl-angle-win32=disabled -Dvaapi=disabled
meson compile -C build
meson install -C build ${DESTDIR:+--destdir "$DESTDIR"}
media_cache_meson "$PREFIX"

# MSYS2's meson writes the prefix in the .pc files as a Windows path
# (D:/a/.../ucrt64); MSYS2's own packages, and what the build expects with the
# MSYS2 root as pkg-config sysroot, have it as /ucrt64.
if [ -z "${DESTDIR:-}" ] && command -v cygpath >/dev/null; then
    win=$(cygpath -m "$PREFIX")
    for root in "" ${MEDIA_CACHE:+"$MEDIA_CACHE/root"}; do
        sed -i "s|$win|$PREFIX|g" "$root$PREFIX"/lib/pkgconfig/{libplacebo,mpv}.pc
    done
fi

[ -n "${DESTDIR:-}" ] || media_check
media_cache_done "$STAMP"
