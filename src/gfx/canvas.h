// Canvas — the drawing surface the editor paints through.
//
// This is a thin, deliberately small wrapper over Cairo that exposes exactly
// the primitives the panel needs, named so the panel code reads the same way
// it does in the sibling Haiku port (which paints through a BView). Keeping
// the surface this narrow is what makes the two implementations comparable
// line for line.
//
// Two conventions are pinned down HERE, once, so no drawing code has to think
// about them:
//
//   * Rect is {x, y, w, h} with EXCLUSIVE edges — a Rect{10, 75, 30, 200}
//     covers x in [10, 40) and y in [75, 275), i.e. exactly 30x200 pixels.
//     This matches the original plug-in's IRECT semantics and the constants in
//     namgeometry.h. (Be's BRect is inclusive on both edges, so a rect built
//     as BRect(x, y, x+w, y+h) there is one pixel wider and taller than the
//     geometry says. Use Rect::fromLTRB() when porting such a construction so
//     the extra pixel does not silently come along.)
//
//   * Arc angles use the KNOB convention: degrees, 0 = straight up, positive =
//     clockwise. strokeArc() converts to Cairo's radians-clockwise-from-east
//     internally.
//
// Colours are 0xRRGGBB (as in namgeometry.h) plus an optional 0..255 alpha.

#pragma once

#include <cairo/cairo.h>

#include <cstdint>
#include <string>

namespace NAMix
{

class FontStack;
struct IRect;

//------------------------------------------------------------------------
struct Rect {
    float x = 0, y = 0, w = 0, h = 0;

    constexpr Rect() = default;
    constexpr Rect(float ax, float ay, float aw, float ah) : x(ax), y(ay), w(aw), h(ah)
    {
    }

    // Build from left/top/right/bottom with EXCLUSIVE right/bottom.
    static constexpr Rect fromLTRB(float l, float t, float r, float b)
    {
        return Rect(l, t, r - l, b - t);
    }

    constexpr float left() const
    {
        return x;
    }
    constexpr float top() const
    {
        return y;
    }
    constexpr float right() const
    {
        return x + w;
    }
    constexpr float bottom() const
    {
        return y + h;
    }
    constexpr float centerX() const
    {
        return x + w * 0.5f;
    }
    constexpr float centerY() const
    {
        return y + h * 0.5f;
    }

    constexpr bool contains(float px, float py) const
    {
        return px >= x && px < x + w && py >= y && py < y + h;
    }

    constexpr Rect inset(float d) const
    {
        return Rect(x + d, y + d, w - 2 * d, h - 2 * d);
    }
};

//------------------------------------------------------------------------
// Which of the two bundled faces subsequent text uses. Sizes are set
// separately, mirroring SetFont/SetFontSize.
enum class Font { Body, Title };

//------------------------------------------------------------------------
// A colour as the original plug-in holds one (iPlug2's IColor): four 0..255
// integers, alpha first. Kept as integers rather than floats because the
// original derives its whole palette by integer arithmetic on them --
// WithOpacity(0.3f) is alpha 76, not 76.5 -- and the panel is meant to come
// out on the same values.
struct Color {
    int A = 255, R = 0, G = 0, B = 0;

    constexpr Color() = default;
    constexpr Color(int a, int r, int g, int b) : A(a), R(r), G(g), B(b)
    {
    }

    // IColor::WithOpacity: replaces the alpha, truncating.
    Color withOpacity(float alpha) const;
    // IColor::WithContrast: adds int(c * 255) to each colour channel, clipped.
    Color withContrast(float c) const;
};

//------------------------------------------------------------------------
// Text placement, as the original's IText describes it.
enum class Align { Near, Center, Far };
enum class VAlign { Top, Middle, Bottom };

struct TextStyle {
    float size = 14.0f; // the original's DEFAULT_TEXT_SIZE
    Color color = Color(255, 0, 0, 0);
    Font font = Font::Body;
    Align align = Align::Center;
    VAlign valign = VAlign::Middle;

    TextStyle withColor(const Color &c) const
    {
        TextStyle t = *this;
        t.color = c;
        return t;
    }
    TextStyle withAlign(Align a) const
    {
        TextStyle t = *this;
        t.align = a;
        return t;
    }
    TextStyle withVAlign(VAlign v) const
    {
        TextStyle t = *this;
        t.valign = v;
        return t;
    }
};

//------------------------------------------------------------------------
// A raster art layer at the resolution it was loaded at. `w` and `h` are its
// size in LAYOUT units -- pixels divided by the scale of the file it came from,
// truncated -- which is what the original's IBitmap::W()/H() report and what
// its controls position the art by. The surface is owned by the ImageCache.
struct Bitmap {
    cairo_surface_t *surface = nullptr;
    int w = 0, h = 0;
    int scale = 1;

    explicit operator bool() const
    {
        return surface != nullptr;
    }
};

//------------------------------------------------------------------------
class Canvas
{
public:
    // Does not take ownership of either argument; both must outlive the Canvas.
    //
    // `width` and `height` are in layout units. `scale` is how many device
    // pixels one layout unit covers: the Canvas applies it to `cr` itself, so
    // every coordinate below is a layout coordinate. The text and image calls
    // also need it on its own, because the original snaps glyphs to whole
    // DEVICE pixels and picks its art files by it.
    Canvas(cairo_t *cr, const FontStack *fonts, float width, float height, float scale = 1.0f);

    Rect bounds() const
    {
        return Rect(0, 0, mWidth, mHeight);
    }
    cairo_t *cr() const
    {
        return mCr;
    }
    float scale() const
    {
        return mScale;
    }

    //--- the original's primitives ------------------------------------
    // Each is the IGraphics call of the same name, with its geometry: rects
    // are IRECTs, angles are degrees with 0 straight up and clockwise
    // positive, lines and frames are stroked ON the given path (a 1 px line
    // at an integer coordinate covers two half pixels, as it does there).
    // `blend` is the original's IBlend weight: it multiplies the colour's
    // alpha, and is how a disabled control is greyed.
    void fillRect(const Color &c, const IRect &r, float blend = 1.0f);
    void fillRoundRect(const Color &c, const IRect &r, float radius, float blend = 1.0f);
    void drawRoundRect(const Color &c, const IRect &r, float radius, float thickness,
                       float blend = 1.0f);
    void fillEllipse(const Color &c, const IRect &r, float blend = 1.0f);
    void drawEllipse(const Color &c, const IRect &r, float thickness, float blend = 1.0f);
    void fillCircle(const Color &c, float cx, float cy, float r, float blend = 1.0f);
    void drawCircle(const Color &c, float cx, float cy, float r, float thickness,
                    float blend = 1.0f);
    void drawArc(const Color &c, float cx, float cy, float r, float a1, float a2, float thickness,
                 float blend = 1.0f);
    void drawLine(const Color &c, float x1, float y1, float x2, float y2, float thickness = 1.0f,
                  float blend = 1.0f);
    // IGraphics::DrawGrid: vertical lines every gridH from L (exclusive) and
    // horizontal ones every gridV from T, stroked as one path.
    void drawGrid(const Color &c, const IRect &r, float gridH, float gridV, float thickness = 1.0f,
                  float blend = 1.0f);
    void fillTriangle(const Color &c, float x1, float y1, float x2, float y2, float x3, float y3,
                      float blend = 1.0f);
    // A circle of radius `r` filled with the original's two-colour radial
    // pattern: `inner` at the centre fading to transparent at `outerRadius`.
    void fillCircleRadial(float cx, float cy, float r, const Color &inner, float outerRadius,
                          float blend = 1.0f);

    // Text, placed the way the original's NanoVG backend places it: the size
    // is the font's ascent-to-descent height, the baseline comes from the
    // vertical alignment, every glyph advance is rounded to a whole device
    // pixel, and each glyph lands on a whole device pixel.
    void drawText(const TextStyle &t, const char *str, const IRect &r, float blend = 1.0f);
    // IGraphics::MeasureText into an empty rect: the text's box relative to
    // the alignment point, so W() is its width and H() its line height.
    IRect measureText(const TextStyle &t, const char *str) const;

    // IGraphics::DrawBitmap: the art at its own size with its top-left at
    // r's, clipped to r.
    void drawBitmap(const Bitmap &b, const IRect &r, float blend = 1.0f);
    // IGraphics::DrawFittedBitmap: the art stretched to r.
    void drawFittedBitmap(const Bitmap &b, const IRect &r, float blend = 1.0f);

    // Paint a surface already rendered at device resolution, its top-left at
    // the given DEVICE pixel. For the SVG cache, which rasterises in device
    // space so that icons stay sharp at every scale.
    void drawDeviceSurface(cairo_surface_t *s, int deviceX, int deviceY, float blend = 1.0f);

    // Clip to a layout rect until the matching popClip().
    void pushClip(const IRect &r);

    //--- state ---------------------------------------------------------
    void setColor(uint32_t rgb, int alpha = 255);
    void setPenSize(float px);

    //--- shapes --------------------------------------------------------
    void fillRect(const Rect &r);
    void fillRoundRect(const Rect &r, float radius);
    void strokeRoundRect(const Rect &r, float radius);
    void strokeLine(float x0, float y0, float x1, float y1);
    void fillEllipse(const Rect &r);
    void fillEllipse(float cx, float cy, float rx, float ry);
    void strokeEllipse(float cx, float cy, float rx, float ry);

    // Knob convention: degrees, 0 = up, positive = clockwise. Sets the colour
    // and pen size itself and restores the pen size afterwards, matching how
    // the panel calls it.
    void strokeArc(float cx, float cy, float radius, double a0Deg, double a1Deg, float pen,
                   uint32_t rgb);

    //--- images --------------------------------------------------------
    // Scale `image` to fill `dest`, alpha-composited. No-op when null, so a
    // failed art load degrades to whatever was drawn underneath.
    void drawImage(cairo_surface_t *image, const Rect &dest);
    // Draw at its own pixel size, centred on (cx, cy).
    void drawImageCentered(cairo_surface_t *image, float cx, float cy);

    //--- text ----------------------------------------------------------
    void setFont(Font f);
    void setFontSize(float px);
    // x, y is the baseline origin of the first glyph (as BView::DrawString).
    void drawString(const char *text, float x, float y);
    float stringWidth(const char *text) const;
    // Truncate with an ellipsis until it fits maxW at the current font.
    std::string clipToWidth(const std::string &s, float maxW) const;

    //--- clipping ------------------------------------------------------
    void pushClip(const Rect &r);
    void popClip();

private:
    void applyFont() const;
    void setSource(const Color &c, float blend) const;

    // One line of text laid out the way the original's font stash lays it out,
    // in DEVICE pixels relative to the pen's starting point: each glyph's
    // origin, the total advance, and the horizontal extent of the glyph
    // quads. Selects the face and size into mCr in device space; the caller
    // brackets it with cairo_save/cairo_restore.
    struct TextRun;
    bool layoutText(const TextStyle &t, const char *str, TextRun &run) const;

    cairo_t *mCr = nullptr;
    const FontStack *mFonts = nullptr;
    float mWidth = 0, mHeight = 0;
    float mScale = 1.0f;
    Font mFont = Font::Body;
    float mFontSize = 12.0f;
};

} // namespace NAMix
