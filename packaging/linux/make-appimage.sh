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
# FFmpeg, libplacebo and libmpv rebuilt with only what Jubler uses, over Arch's
# (the AppImage carries what they load: Arch's full builds bring in encoders,
# network and scripting libraries, Vulkan and its shader compilers).
pacman -S --noconfirm --needed meson nasm ffnvcodec-headers
WORK=$PWD/build-media sh packaging/linux/build-media.sh

# The version given, not git describe: the container has no git when actions/checkout runs,
# so the checkout is a plain archive without tags.
cmake -S . -B build-appimage -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
      -DJUBLER_VERSION_STRING="$VERSION"
cmake --build build-appimage
cmake --install build-appimage

# ICU's data with only what Qt uses (packaging/icu-trim.py), in place of the
# library under the same name.
icudata=$(readlink -f /usr/lib/libicudata.so)
soname=$(objdump -p "$icudata" | awk '/SONAME/ { print $2 }')
asm=$(python3 packaging/icu-trim.py "$icudata" build-icu elf)
cc -shared -nostdlib -Wl,-soname,"$soname" -o build-icu/libicudata.so "$asm"
cp build-icu/libicudata.so "$icudata"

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
# Qt's GTK 3 theme plugin is carried, GTK itself is not: on GNOME and the other
# GTK desktops it uses the desktop's own GTK for their look and dialogs, and
# without GTK Qt's own look and dialogs remain. KDE's theme is not carried, so
# there the dialogs come through the desktop portal (see main.cpp), whose
# theme must be present.
[ -e AppDir/lib/qt6/plugins/platformthemes/libqxdgdesktopportal.so ] || { echo "error: no portal platform theme" >&2; exit 1; }
# Data copied along that a playing client never reads: other programs' files
# (Guile, Bison, Vim, tc) and ALSA's hardware profiles (UCM, topology), which
# the sound services use, not an application playing through them.
rm -rf AppDir/share/guile AppDir/share/bison AppDir/share/vim AppDir/share/tc \
       AppDir/share/alsa/ucm2 AppDir/share/alsa/topology
quick-sharun --make-appimage
quick-sharun --test "./dist/$OUTNAME"
