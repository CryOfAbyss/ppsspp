// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#pragma once

namespace UI {
class ViewGroup;
}

class ControlMapper;

// PPSSPP Classic fork (Stage 3.3): per-game custom touch overlay for
// Midnight Club: L.A. Remix. Returns true when the currently booted game
// is one of the known L.A. Remix disc IDs (ULUS10383 / ULES01144 /
// ULJS00180, as reported by paramSFO's DISC_ID, which has no dash).
bool IsMCLARemixGame();

// Creates the custom touch-control root view for L.A. Remix, as a
// drop-in replacement for CreatePadLayout (UI/GamepadEmu.h). Signature
// mirrors CreatePadLayout's, minus the TouchControlConfig (positions
// are fixed defaults in v1).
UI::ViewGroup *CreateMCLAOverlay(float xres, float yres, bool *pause, ControlMapper *controlMapper);
