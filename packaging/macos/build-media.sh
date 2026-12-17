#!/bin/bash
# (c) 2005-2026 by Panayotis Katsaloulis
# SPDX-License-Identifier: AGPL-3.0-only
# This file is part of Jubler.

# FFmpeg, libplacebo and libmpv for the macOS bundle, with only what Jubler
# uses. conda-forge's builds carry every encoder, network protocol and filter
# library (x265, aom, SVT-AV1, librsvg, OpenVINO, shaderc, ...), about half of
# what the bundle loads; Jubler only plays and decodes local files, and draws
# with OpenGL. The versions are the environment's own, so the rest of its
# libraries (libass) match them, and the results are installed over them,
# under the same names.
# Runs inside the conda-forge environment (make-dmg.sh): build-media.sh <prefix>
# (MEDIA_CACHE: see packaging/media-cache.sh).
set -euo pipefail
. "$(dirname "$0")/../media-cache.sh"

PREFIX=$1
WORK=${WORK:-$PWD/build-media}
JOBS=$(sysctl -n hw.ncpu)
FFMPEG_VERSION=$(sed -n 's/^#define FFMPEG_VERSION "n\{0,1\}\([0-9.]*\).*/\1/p' "$PREFIX/include/libavutil/ffversion.h")
PLACEBO_VERSION=$(PKG_CONFIG_LIBDIR=$PREFIX/lib/pkgconfig pkg-config --modversion libplacebo)
MPV_VERSION=$(basename "$(ls "$PREFIX"/conda-meta/mpv-[0-9]*.json)" .json | cut -d- -f2)
[ -n "$FFMPEG_VERSION" ] && [ -n "$PLACEBO_VERSION" ] && [ -n "$MPV_VERSION" ] || { echo "error: no FFmpeg, libplacebo or mpv in $PREFIX" >&2; exit 1; }
export PKG_CONFIG_LIBDIR=$PREFIX/lib/pkgconfig
STAMP="FFmpeg $FFMPEG_VERSION, libplacebo $PLACEBO_VERSION, mpv $MPV_VERSION, macOS ${MACOSX_DEPLOYMENT_TARGET:-}"

# Every library built here loads (dyld refuses a broken one, or one without
# all it needs, at once).
media_check() {
    local lib
    for lib in "$PREFIX"/lib/lib{avutil,swresample,swscale,avcodec,avformat,avfilter,avdevice,placebo,mpv}.dylib; do
        python3 -c 'import ctypes, sys; ctypes.CDLL(sys.argv[1])' "$lib" || { echo "$lib does not load" >&2; return 1; }
    done
}
media_cache_restore "$STAMP" "$PREFIX" && media_check && exit 0
media_cache_start

mkdir -p "$WORK"
cd "$WORK"

# --- FFmpeg: decoders, demuxers and parsers, nothing that writes or connects ---
# libdav1d for AV1 in software, VideoToolbox and AudioToolbox for the hardware,
# zlib for the compressed tracks of Matroska.
# avfilter only with the filters libmpv inserts itself (format conversion,
# deinterlacing, rotation; its speed change is its own scaletempo2, and Jubler
# sets none); avdevice without devices (libmpv needs both libraries).
[ -d "ffmpeg-$FFMPEG_VERSION" ] || curl -fsSL "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz" | tar -xJ
cd "ffmpeg-$FFMPEG_VERSION"
# conda-forge's linker writes some of the small libraries broken when it uses
# chained fixups (libswresample on Intel, libavfilter with few filters on Apple
# silicon: dyld refuses them); the classic format loads everywhere.
./configure --prefix="$PREFIX" --cc="${CC:-clang}" --extra-ldflags=-Wl,-no_fixup_chains \
    --enable-shared --disable-static --disable-programs --disable-doc --disable-debug \
    --disable-autodetect --disable-network \
    --disable-encoders --disable-muxers --disable-indevs --disable-outdevs \
    --disable-filters --enable-filter=buffer,buffersink,abuffer,abuffersink,format,aformat,null,anull,scale,aresample,bwdif,yadif,rotate,vflip,hflip,transpose \
    --enable-libdav1d --enable-zlib --enable-pthreads \
    --enable-videotoolbox --enable-audiotoolbox
# What the preview and the embedded subtitles need is there.
for d in h264 hevc libdav1d vp8 vp9 mpeg2video mpeg4 aac ac3 eac3 dca truehd flac mp3 vorbis opus pcm_s16le \
         subrip ass ssa webvtt movtext text ccaption; do
    grep -q "^#define CONFIG_$(echo "$d" | tr a-z A-Z)_DECODER 1" config_components.h || { echo "error: no $d decoder" >&2; exit 1; }
done
make -j"$JOBS"
make install
media_cache_make
cd "$WORK"

# --- libplacebo: the OpenGL renderer only (no Vulkan, shaderc) ----------------
[ -d "libplacebo-$PLACEBO_VERSION" ] || git clone -q --depth 1 --branch "v$PLACEBO_VERSION" --recurse-submodules \
    --shallow-submodules https://code.videolan.org/videolan/libplacebo.git "libplacebo-$PLACEBO_VERSION"
cd "libplacebo-$PLACEBO_VERSION"
meson setup build --prefix="$PREFIX" --libdir=lib --buildtype=release \
    -Dvulkan=disabled -Dglslang=disabled -Dshaderc=disabled -Dlibdovi=disabled \
    -Ddemos=false -Dtests=false -Dbench=false -Dfuzz=false
meson compile -C build
meson install -C build
media_cache_meson "$PREFIX"
cd "$WORK"

# --- libmpv: OpenGL rendering for Qt, the hardware decoders, no scripting -----
[ -d "mpv-$MPV_VERSION" ] || curl -fsSL "https://github.com/mpv-player/mpv/archive/refs/tags/v$MPV_VERSION.tar.gz" | tar -xz
cd "mpv-$MPV_VERSION"
# CoreAudio names a chosen output device through cfstr_from_cstr, whose source
# (osdep/utils-mac.c, CoreFoundation only) mpv builds only with Cocoa: without
# it the symbol stays undefined until a device is chosen. Built with CoreAudio.
grep -q "'audio/out/ao_coreaudio_utils.c', 'osdep/utils-mac.c'" meson.build \
    || sed -i '' "s|'audio/out/ao_coreaudio_utils.c')|'audio/out/ao_coreaudio_utils.c', 'osdep/utils-mac.c')|" meson.build
grep -q "'osdep/utils-mac.c')" meson.build || { echo "error: could not add osdep/utils-mac.c to mpv's build" >&2; exit 1; }
# Outputs and inputs Jubler never uses (terminal pictures, network streams,
# DVD-Audio, screenshots, Xv, sndio), each only if this mpv version has it.
off=
for o in sixel caca libcurl dvda jpeg xv sndio; do
    grep -q "option('$o'" meson.options && off="$off -D$o=disabled"
done
# shellcheck disable=SC2086
meson setup build --prefix="$PREFIX" --libdir=lib --buildtype=release $off \
    -Dlibmpv=true -Dcplayer=false -Dtests=false -Dmanpage-build=disabled -Dhtml-build=disabled \
    -Dlua=disabled -Djavascript=disabled -Dvapoursynth=disabled -Drubberband=disabled \
    -Dlibarchive=disabled -Dlibbluray=disabled -Ddvdnav=disabled -Dcdda=disabled -Dzimg=disabled \
    -Dvulkan=disabled -Dshaderc=disabled -Dspirv-cross=disabled \
    -Dcocoa=disabled -Dswift-build=disabled -Dmacos-11-3-features=disabled -Dmacos-11-features=disabled \
    -Dmacos-12-features=disabled
meson compile -C build
meson install -C build
media_cache_meson "$PREFIX"

media_check
media_cache_done "$STAMP"
