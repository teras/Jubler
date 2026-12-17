#!/bin/sh
# (c) 2005-2026 by Panayotis Katsaloulis
# SPDX-License-Identifier: AGPL-3.0-only
# This file is part of Jubler.

# FFmpeg, libplacebo and libmpv for the AppImage, with only what Jubler uses.
# Arch's builds carry every encoder, network protocol and filter library (x264,
# libvpx, gnutls, zmq, openmpt, LuaJIT, jack, rubberband, Vulkan with shaderc
# and glslang, ...); Jubler only plays and decodes local files, and draws with
# OpenGL. The versions are Arch's own, so the rest of its libraries (libass)
# match them, and the results are installed over Arch's, under the same names.
# Runs in the Arch container of make-appimage.sh: build-media.sh
# (MEDIA_CACHE: see packaging/media-cache.sh).
set -eu
. "$(dirname "$0")/../media-cache.sh"

WORK=${WORK:-$PWD/build-media}
JOBS=$(nproc)
FFMPEG_VERSION=$(sed -n 's/^#define FFMPEG_VERSION "n\{0,1\}\([0-9.]*\).*/\1/p' /usr/include/libavutil/ffversion.h)
PLACEBO_VERSION=$(pkg-config --modversion libplacebo)
MPV_VERSION=$(pacman -Q mpv | cut -d' ' -f2 | sed 's/^[0-9]*://; s/-[0-9.]*$//')
STAMP="FFmpeg $FFMPEG_VERSION, libplacebo $PLACEBO_VERSION, mpv $MPV_VERSION"
echo "$STAMP"

# Every library built here loads, with all it needs on this system.
media_check() {
    for lib in avutil swresample swscale avcodec avformat avfilter avdevice placebo mpv; do
        python3 -c 'import ctypes, sys; ctypes.CDLL(sys.argv[1])' "/usr/lib/lib$lib.so" \
            || { echo "/usr/lib/lib$lib.so does not load" >&2; return 1; }
    done
}
media_cache_restore "$STAMP" /usr && media_check && exit 0
media_cache_start

mkdir -p "$WORK"
cd "$WORK"

# --- FFmpeg: decoders, demuxers and parsers, nothing that writes or connects ---
# libdav1d for AV1 in software, VA-API and NVDEC for the hardware (NVDEC loads
# the driver's library when used), zlib for the compressed tracks of Matroska.
# avfilter only with the filters libmpv inserts itself (format conversion,
# deinterlacing, rotation; its speed change is its own scaletempo2, and Jubler
# sets none); avdevice without devices (libmpv needs both libraries).
[ -d "ffmpeg-$FFMPEG_VERSION" ] || curl -fsSL "https://ffmpeg.org/releases/ffmpeg-$FFMPEG_VERSION.tar.xz" | tar -xJ
cd "ffmpeg-$FFMPEG_VERSION"
./configure --prefix=/usr \
    --enable-shared --disable-static --disable-programs --disable-doc --disable-debug \
    --disable-autodetect --disable-network \
    --disable-encoders --disable-muxers --disable-indevs --disable-outdevs \
    --disable-filters --enable-filter=buffer,buffersink,abuffer,abuffersink,format,aformat,null,anull,scale,aresample,bwdif,yadif,rotate,vflip,hflip,transpose,scale_vaapi,deinterlace_vaapi \
    --enable-libdav1d --enable-zlib --enable-pthreads \
    --enable-vaapi --enable-libdrm --enable-ffnvcodec --enable-nvdec
# What the preview and the embedded subtitles need is there.
for d in h264 hevc libdav1d vp8 vp9 mpeg2video mpeg4 aac ac3 eac3 dca truehd flac mp3 vorbis opus pcm_s16le \
         subrip ass ssa webvtt movtext text ccaption; do
    grep -q "^#define CONFIG_$(echo "$d" | tr a-z A-Z)_DECODER 1" config_components.h || { echo "error: no $d decoder" >&2; exit 1; }
done
make -j"$JOBS"
make install
media_cache_make
cd "$WORK"

# --- libplacebo: the OpenGL renderer only (no Vulkan, shaderc, glslang) --------
[ -d "libplacebo-$PLACEBO_VERSION" ] || git clone -q --depth 1 --branch "v$PLACEBO_VERSION" --recurse-submodules \
    --shallow-submodules https://code.videolan.org/videolan/libplacebo.git "libplacebo-$PLACEBO_VERSION"
cd "libplacebo-$PLACEBO_VERSION"
meson setup build --prefix=/usr --buildtype=release \
    -Dvulkan=disabled -Dglslang=disabled -Dshaderc=disabled -Dlibdovi=disabled \
    -Ddemos=false -Dtests=false -Dbench=false -Dfuzz=false
meson compile -C build
meson install -C build
media_cache_meson /usr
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
# shellcheck disable=SC2086
meson setup build --prefix=/usr --buildtype=release $off \
    -Dlibmpv=true -Dcplayer=false -Dtests=false -Dmanpage-build=disabled -Dhtml-build=disabled \
    -Dlua=disabled -Djavascript=disabled -Dvapoursynth=disabled -Drubberband=disabled \
    -Dlibarchive=disabled -Dlibbluray=disabled -Ddvdnav=disabled -Dcdda=disabled -Dzimg=disabled \
    -Dvulkan=disabled -Dshaderc=disabled -Dspirv-cross=disabled \
    -Djack=disabled -Dopenal=disabled -Dsdl2-audio=disabled -Dsdl2-video=disabled -Dsdl2-gamepad=disabled
meson compile -C build
meson install -C build
media_cache_meson /usr

media_check
media_cache_done "$STAMP"
