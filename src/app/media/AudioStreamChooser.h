/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

class AppMediaFile;
class QWidget;
struct AudioStreamInfo;

// Which audio stream of the audio source (the video, or the separate audio
// file) is heard, drawn as the waveform and given to the external tools.
namespace AudioStreamChooser {

// The audio source has not been looked at yet: with a single stream nothing is
// asked; with several, the choice remembered for this very file is taken, and
// a new or changed file asks (preselecting the language chosen last).
void resolve(AppMediaFile *media, QWidget *parent);

// The user picked `stream` (selector, preview): used and remembered.
void choose(AppMediaFile *media, const AudioStreamInfo &stream);

}  // namespace AudioStreamChooser
