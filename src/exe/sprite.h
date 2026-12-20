// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
// The drawn virtual cursor (arrow + name label + click ripple), shared by the live overlay window and `shot`.
#pragma once
#include <windows.h>
#include <objidl.h>
#include <algorithm>
using std::min;   // gdiplus.h wants these two (NOMINMAX is set project-wide)
using std::max;
#include <gdiplus.h>
#include <string>

namespace vcursor {

struct Sprite {
    std::wstring name;
    unsigned rgb = 0x2E86DE;     // label / outline colour, 0xRRGGBB
    bool pressed = false;        // a button is held: ring around the tip
    double ripple = -1;          // 0..1 click animation progress, <0 = none
};

constexpr int kSpritePad = 44;   // room around the tip for the ripple

// Canvas size needed for this sprite; the tip sits at (kSpritePad, kSpritePad).
SIZE spriteSize(const std::wstring& name);
// Draws the sprite with its tip at (tipX, tipY) on g.
void drawSprite(Gdiplus::Graphics& g, float tipX, float tipY, const Sprite& s);

} // namespace vcursor
