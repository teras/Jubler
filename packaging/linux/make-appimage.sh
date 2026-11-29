#!/bin/sh
# (c) 2005-2026 by Panayotis Katsaloulis
# SPDX-License-Identifier: AGPL-3.0-only
# This file is part of Jubler.

# The Linux AppImage: built on Arch Linux (current Qt and mpv) and made portable
# with quick-sharun, which bundles every library including the C library, so it
# runs on any distribution. The graphics drivers (OpenGL, Vulkan, VA-API) are not
# bundled: the system's are used, those that match its kernel and its card.
# Runs in the pkgforge-dev Arch container prepared by anylinux-setup-action
# (quick-sharun on the PATH): make-appimage.sh <version>
set -eu

VERSION=$1
ARCH=$(uname -m)
export ARCH VERSION

pacman -Syu --noconfirm --needed git base-devel cmake ninja pkgconf python \
    qt6-base qt6-svg qt6-tools qt6-translations qt6-wayland mpv ffmpeg hunspell openssl zlib
# FFmpeg without its encoders and the decoders Jubler never meets (lost: the
# JPEG XL and SVG cover art of audio files). It must be the build of the FFmpeg
# that mpv was linked with, and still decode what the preview and the embedded
# subtitles need; otherwise the build stops here.
get-debloated-pkgs ffmpeg-mini
repo_ffmpeg=$(pacman -Si ffmpeg | sed -n 's/^Version *: //p' | head -n 1)
mini_ffmpeg=$(pacman -Q ffmpeg | cut -d' ' -f2)
if [ "$repo_ffmpeg" != "$mini_ffmpeg" ]; then
    echo "error: ffmpeg-mini is $mini_ffmpeg but Arch's ffmpeg is $repo_ffmpeg (not rebuilt yet?)" >&2
    exit 1
fi
decoders=$(ffmpeg -hide_banner -decoders | awk '{ print $2 }')
for d in h264 hevc libdav1d vp8 vp9 mpeg2video mpeg4 aac ac3 eac3 dca truehd flac mp3 vorbis opus pcm_s16le \
         subrip ass ssa webvtt mov_text text cc_dec; do
    echo "$decoders" | grep -qx "$d" || { echo "error: ffmpeg-mini has no $d decoder" >&2; exit 1; }
done

cmake -S . -B build-appimage -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
cmake --build build-appimage
cmake --install build-appimage

export OUTPATH=./dist
export OUTNAME="Jubler-$VERSION-$ARCH.AppImage"
export DESKTOP=/usr/share/applications/com.panayotis.jubler.desktop
export ICON=/usr/share/icons/hicolor/scalable/apps/com.panayotis.jubler.svg

# The compositor side of Qt Wayland (what a Wayland server embeds) is of no use
# to a client and pulls Qt Quick and Qml with it; quick-sharun copies every
# plugins/wayland-* directory, so this one goes first.
rm -rf /usr/lib/qt6/plugins/wayland-graphics-integration-server

export USE_HOST_DRIVERS=1
quick-sharun /usr/bin/jubler
# Qt's GTK 3 theme stays (GNOME and the other GTK desktops get their look and
# dialogs from it); KDE's theme is not carried, so there the dialogs come
# through the desktop portal (see main.cpp), whose theme must be present.
[ -e AppDir/lib/qt6/plugins/platformthemes/libqxdgdesktopportal.so ] || { echo "error: no portal platform theme" >&2; exit 1; }
quick-sharun --make-appimage
quick-sharun --test "./dist/$OUTNAME"
