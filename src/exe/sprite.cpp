// SPDX-License-Identifier: GPL-3.0-only
// see LICENSE (additional term on the name)
#include "sprite.h"
#include <cmath>

using namespace Gdiplus;

namespace vcursor {

static const wchar_t* kFont = L"Segoe UI";
static const float kFontPx = 12.f;

static Color rgbColor(unsigned rgb, BYTE a) { return Color(a, (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF); }

static float labelWidth(const std::wstring& name)
{
    Bitmap bmp(1, 1, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    Font font(kFont, kFontPx, FontStyleBold, UnitPixel);
    RectF box;
    g.MeasureString(name.c_str(), (INT)name.size(), &font, PointF(0, 0), StringFormat::GenericTypographic(), &box);
    return box.Width + 14.f;
}

SIZE spriteSize(const std::wstring& name)
{
    int w = kSpritePad + std::max(14 + (int)std::ceil(labelWidth(name)) + 6, 20);
    int h = kSpritePad + 22 + 20 + 6;
    return SIZE{ w, h };
}

void drawSprite(Graphics& g, float x, float y, const Sprite& s)
{
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);

    if (s.ripple >= 0 && s.ripple <= 1) {   // click ripple: ring grows and fades
        float r = 8.f + 32.f * (float)s.ripple;
        BYTE a = (BYTE)(210 * (1.0 - s.ripple));
        Pen p(rgbColor(s.rgb, a), 3.f);
        g.DrawEllipse(&p, x - r, y - r, 2 * r, 2 * r);
    }
    if (s.pressed) {
        SolidBrush b(rgbColor(s.rgb, 70));
        g.FillEllipse(&b, x - 13.f, y - 13.f, 26.f, 26.f);
        Pen p(rgbColor(s.rgb, 200), 2.f);
        g.DrawEllipse(&p, x - 13.f, y - 13.f, 26.f, 26.f);
    }

    // arrow (outline in the cursor's colour, white inside, like a system cursor you can tell apart)
    PointF arrow[] = { { x, y }, { x, y + 18 }, { x + 4.2f, y + 14 }, { x + 7.4f, y + 21.5f }, { x + 10.2f, y + 20.2f },
                       { x + 7.2f, y + 13 }, { x + 12.6f, y + 13 } };
    SolidBrush fill(Color(255, 255, 255, 255));
    g.FillPolygon(&fill, arrow, 7);
    Pen outline(rgbColor(s.rgb, 255), 2.f);
    outline.SetLineJoin(LineJoinRound);
    g.DrawPolygon(&outline, arrow, 7);

    // name label
    if (!s.name.empty()) {
        float lw = labelWidth(s.name);
        float lx = x + 14.f, ly = y + 22.f, lh = 20.f;
        GraphicsPath path;
        float d = 8.f;
        path.AddArc(lx, ly, d, d, 180, 90);
        path.AddArc(lx + lw - d, ly, d, d, 270, 90);
        path.AddArc(lx + lw - d, ly + lh - d, d, d, 0, 90);
        path.AddArc(lx, ly + lh - d, d, d, 90, 90);
        path.CloseFigure();
        SolidBrush bg(rgbColor(s.rgb, 235));
        g.FillPath(&bg, &path);
        Font font(kFont, kFontPx, FontStyleBold, UnitPixel);
        SolidBrush fg(Color(255, 255, 255, 255));
        StringFormat sf(StringFormat::GenericTypographic());
        g.DrawString(s.name.c_str(), (INT)s.name.size(), &font, PointF(lx + 7.f, ly + 2.5f), &sf, &fg);
    }
}

} // namespace vcursor
