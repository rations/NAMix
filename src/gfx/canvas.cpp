// Canvas implementation. See canvas.h for the rect and angle conventions.

#include "canvas.h"
#include "fontstack.h"
#include "irect.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace NAMix
{

namespace
{

constexpr double kPi = 3.14159265358979323846;

// Append a rounded-rect path. Cairo has no primitive for it; four arcs joined
// by the straight edges is the standard construction.
void roundRectPath(cairo_t *cr, const Rect &r, float radius)
{
    const double maxR = std::min(r.w, r.h) * 0.5;
    const double rad = std::min(static_cast<double>(radius), maxR);
    if (rad <= 0.0) {
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
        return;
    }
    const double l = r.left(), t = r.top(), rt = r.right(), b = r.bottom();
    cairo_new_sub_path(cr);
    cairo_arc(cr, rt - rad, t + rad, rad, -0.5 * kPi, 0.0); // top-right
    cairo_arc(cr, rt - rad, b - rad, rad, 0.0, 0.5 * kPi);  // bottom-right
    cairo_arc(cr, l + rad, b - rad, rad, 0.5 * kPi, kPi);   // bottom-left
    cairo_arc(cr, l + rad, t + rad, rad, kPi, 1.5 * kPi);   // top-left
    cairo_close_path(cr);
}

// The original's PathRoundRect: four corner arcs joined by the edges. Unlike
// roundRectPath above the radius is NOT clamped to the rect, because the
// original does not clamp it either.
void iRoundRectPath(cairo_t *cr, const IRect &r, float radius)
{
    cairo_new_path(cr);
    if (radius <= 0.0f) {
        cairo_rectangle(cr, r.L, r.T, r.W(), r.H());
        return;
    }
    const double rad = radius;
    cairo_move_to(cr, r.L, r.T + rad);
    cairo_arc(cr, r.L + rad, r.T + rad, rad, kPi, 1.5 * kPi);
    cairo_arc(cr, r.R - rad, r.T + rad, rad, -0.5 * kPi, 0.0);
    cairo_arc(cr, r.R - rad, r.B - rad, rad, 0.0, 0.5 * kPi);
    cairo_arc(cr, r.L + rad, r.B - rad, rad, 0.5 * kPi, kPi);
    cairo_close_path(cr);
}

// The original's PathEllipse on a rect: a unit circle under a scale, with the
// transform dropped again before the path is filled or stroked, so a stroke
// keeps its own width.
void iEllipsePath(cairo_t *cr, float cx, float cy, float rx, float ry)
{
    cairo_new_path(cr);
    if (rx <= 0.0f || ry <= 0.0f)
        return;
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_scale(cr, rx, ry);
    cairo_arc(cr, 0.0, 0.0, 1.0, -0.5 * kPi, 1.5 * kPi);
    cairo_close_path(cr);
    cairo_restore(cr);
}

int clip255(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

} // namespace

//------------------------------------------------------------------------
Color Color::withOpacity(float alpha) const
{
    Color c = *this;
    c.A = static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
    return c;
}

Color Color::withContrast(float amount) const
{
    const int mod = static_cast<int>(amount * 255.0f);
    return Color(A, clip255(R + mod), clip255(G + mod), clip255(B + mod));
}

//------------------------------------------------------------------------
Canvas::Canvas(cairo_t *cr, const FontStack *fonts, float width, float height, float scale)
    : mCr(cr), mFonts(fonts), mWidth(width), mHeight(height), mScale(scale > 0.0f ? scale : 1.0f)
{
    cairo_set_line_cap(mCr, CAIRO_LINE_CAP_BUTT);
    cairo_set_line_join(mCr, CAIRO_LINE_JOIN_MITER);
    if (mScale != 1.0f)
        cairo_scale(mCr, mScale, mScale);
    applyFont();
}

//------------------------------------------------------------------------
void Canvas::setSource(const Color &c, float blend) const
{
    cairo_set_source_rgba(mCr, c.R / 255.0, c.G / 255.0, c.B / 255.0,
                          static_cast<double>(blend) * c.A / 255.0);
}

void Canvas::fillRect(const Color &c, const IRect &r, float blend)
{
    cairo_new_path(mCr);
    cairo_rectangle(mCr, r.L, r.T, r.W(), r.H());
    setSource(c, blend);
    cairo_fill(mCr);
}

void Canvas::fillRoundRect(const Color &c, const IRect &r, float radius, float blend)
{
    iRoundRectPath(mCr, r, radius);
    setSource(c, blend);
    cairo_fill(mCr);
}

void Canvas::drawRoundRect(const Color &c, const IRect &r, float radius, float thickness,
                           float blend)
{
    iRoundRectPath(mCr, r, radius);
    setSource(c, blend);
    cairo_set_line_width(mCr, thickness);
    cairo_stroke(mCr);
}

void Canvas::fillEllipse(const Color &c, const IRect &r, float blend)
{
    iEllipsePath(mCr, r.MW(), r.MH(), r.W() / 2.0f, r.H() / 2.0f);
    setSource(c, blend);
    cairo_fill(mCr);
}

void Canvas::drawEllipse(const Color &c, const IRect &r, float thickness, float blend)
{
    iEllipsePath(mCr, r.MW(), r.MH(), r.W() / 2.0f, r.H() / 2.0f);
    setSource(c, blend);
    cairo_set_line_width(mCr, thickness);
    cairo_stroke(mCr);
}

void Canvas::fillCircle(const Color &c, float cx, float cy, float r, float blend)
{
    iEllipsePath(mCr, cx, cy, r, r);
    setSource(c, blend);
    cairo_fill(mCr);
}

void Canvas::drawCircle(const Color &c, float cx, float cy, float r, float thickness, float blend)
{
    iEllipsePath(mCr, cx, cy, r, r);
    setSource(c, blend);
    cairo_set_line_width(mCr, thickness);
    cairo_stroke(mCr);
}

// The original's PathArc: degrees, 0 straight up, swept clockwise from a1 to
// a2 (NanoVG's nvgArc with NVG_CW, which -- like cairo_arc -- always sweeps
// forwards and treats an equal pair as nothing to draw).
void Canvas::drawArc(const Color &c, float cx, float cy, float r, float a1, float a2,
                     float thickness, float blend)
{
    cairo_new_path(mCr);
    if (r <= 0.0f || a1 == a2)
        return;
    const double s = (a1 - 90.0) * kPi / 180.0, e = (a2 - 90.0) * kPi / 180.0;
    cairo_arc(mCr, cx, cy, r, s, e);
    setSource(c, blend);
    cairo_set_line_width(mCr, thickness);
    cairo_stroke(mCr);
}

void Canvas::drawLine(const Color &c, float x1, float y1, float x2, float y2, float thickness,
                      float blend)
{
    cairo_new_path(mCr);
    cairo_move_to(mCr, x1, y1);
    cairo_line_to(mCr, x2, y2);
    setSource(c, blend);
    cairo_set_line_width(mCr, thickness);
    cairo_stroke(mCr);
}

void Canvas::drawGrid(const Color &c, const IRect &r, float gridH, float gridV, float thickness,
                      float blend)
{
    cairo_new_path(mCr);
    if (gridH > 1.0f)
        for (float x = r.L + gridH; x < r.R; x += gridH) {
            cairo_move_to(mCr, x, r.T);
            cairo_line_to(mCr, x, r.B);
        }
    if (gridV > 1.0f)
        for (float y = r.T + gridV; y < r.B; y += gridV) {
            cairo_move_to(mCr, r.L, y);
            cairo_line_to(mCr, r.R, y);
        }
    setSource(c, blend);
    cairo_set_line_width(mCr, thickness);
    cairo_stroke(mCr);
}

void Canvas::fillTriangle(const Color &c, float x1, float y1, float x2, float y2, float x3,
                          float y3, float blend)
{
    cairo_new_path(mCr);
    cairo_move_to(mCr, x1, y1);
    cairo_line_to(mCr, x2, y2);
    cairo_line_to(mCr, x3, y3);
    cairo_close_path(mCr);
    setSource(c, blend);
    cairo_fill(mCr);
}

// NanoVG's radial gradient takes only the first and last stops: an inner
// colour at radius 0 and an outer one at the pattern's radius, interpolated
// between premultiplied -- which is how cairo interpolates too.
void Canvas::fillCircleRadial(float cx, float cy, float r, const Color &inner, float outerRadius,
                              float blend)
{
    iEllipsePath(mCr, cx, cy, r, r);
    cairo_pattern_t *p = cairo_pattern_create_radial(cx, cy, 0.0, cx, cy, outerRadius);
    cairo_pattern_add_color_stop_rgba(p, 0.0, inner.R / 255.0, inner.G / 255.0, inner.B / 255.0,
                                      static_cast<double>(blend) * inner.A / 255.0);
    cairo_pattern_add_color_stop_rgba(p, 1.0, 0.0, 0.0, 0.0, 0.0);
    cairo_set_source(mCr, p);
    cairo_fill(mCr);
    cairo_pattern_destroy(p);
}

//------------------------------------------------------------------------
// Text
//------------------------------------------------------------------------
struct Canvas::TextRun {
    std::vector<cairo_glyph_t> glyphs; // origins relative to the pen's start, device px
    double advance = 0.0;              // sum of the rounded advances
    double inkMin = 0.0, inkMax = 0.0; // extent of the glyph quads
    double size = 0.0;                 // pixel height, device px
    const FontMetrics *metrics = nullptr;
};

// The original's text goes through NanoVG's font stash, and every rounding
// below is one it makes (fontstash.h, fons__getGlyph and fons__getQuad):
//   * the size is held as tenths of a pixel, truncated;
//   * a glyph's advance is stored as truncated tenths of a pixel and then
//     rounded to a whole pixel, so the pen only ever moves in whole pixels;
//   * a glyph's bitmap is rendered at a whole-pixel origin, so the glyph
//     lands on floor(pen) -- applied by the caller, which knows the start;
//   * a glyph's quad extends one pixel either side of its ink box.
// Hinting is off and the glyphs are greyscale-antialiased, as stb_truetype
// draws them. The face has no kerning table, so no kerning applies.
bool Canvas::layoutText(const TextStyle &t, const char *str, TextRun &run) const
{
    if (!str || !*str || !mFonts)
        return false;
    const bool title = t.font == Font::Title;
    cairo_font_face_t *face = title ? mFonts->title() : mFonts->body();
    if (!face)
        return false;
    run.metrics = title ? &mFonts->titleMetrics() : &mFonts->bodyMetrics();
    run.size = std::floor(static_cast<double>(t.size) * mScale * 10.0) / 10.0;
    if (run.size <= 0.0)
        return false;

    cairo_identity_matrix(mCr);
    cairo_set_font_face(mCr, face);
    cairo_set_font_size(mCr, run.size * run.metrics->emPerHeight);
    cairo_font_options_t *options = cairo_font_options_create();
    cairo_font_options_set_hint_style(options, CAIRO_HINT_STYLE_NONE);
    cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_OFF);
    cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);
    cairo_set_font_options(mCr, options);
    cairo_font_options_destroy(options);

    cairo_scaled_font_t *font = cairo_get_scaled_font(mCr);
    if (cairo_scaled_font_status(font) != CAIRO_STATUS_SUCCESS)
        return false;
    cairo_glyph_t *glyphs = nullptr;
    int count = 0;
    if (cairo_scaled_font_text_to_glyphs(font, 0.0, 0.0, str, -1, &glyphs, &count, nullptr, nullptr,
                                         nullptr) != CAIRO_STATUS_SUCCESS) {
        if (glyphs)
            cairo_glyph_free(glyphs);
        return false;
    }

    double pen = 0.0;
    bool first = true;
    run.glyphs.reserve(static_cast<size_t>(count));
    for (int i = 0; i < count; ++i) {
        cairo_glyph_t g = glyphs[i];
        g.x = 0.0;
        g.y = 0.0;
        cairo_text_extents_t e;
        cairo_scaled_font_glyph_extents(font, &g, 1, &e);
        const double left = pen + std::floor(e.x_bearing) - 1.0;
        const double right = pen + std::ceil(e.x_bearing + e.width) + 1.0;
        if (first) {
            run.inkMin = std::min(0.0, left);
            run.inkMax = std::max(0.0, right);
            first = false;
        } else {
            run.inkMin = std::min(run.inkMin, left);
            run.inkMax = std::max(run.inkMax, right);
        }
        g.x = pen;
        run.glyphs.push_back(g);
        const double tenths = std::trunc(e.x_advance * 10.0);
        pen += std::floor(tenths / 10.0 + 0.5);
    }
    cairo_glyph_free(glyphs);
    run.advance = pen;
    return true;
}

IRect Canvas::measureText(const TextStyle &t, const char *str) const
{
    cairo_save(mCr);
    TextRun run;
    const bool ok = layoutText(t, str, run);
    cairo_restore(mCr);
    if (!ok)
        return IRect();

    double minX = run.inkMin, maxX = run.inkMax;
    if (t.align == Align::Center) {
        minX -= run.advance * 0.5;
        maxX -= run.advance * 0.5;
    } else if (t.align == Align::Far) {
        minX -= run.advance;
        maxX -= run.advance;
    }
    const FontMetrics &m = *run.metrics;
    double y = 0.0;
    if (t.valign == VAlign::Top)
        y = m.ascender * run.size;
    else if (t.valign == VAlign::Middle)
        y = (m.ascender + m.descender) / 2.0 * run.size;
    else
        y = m.descender * run.size;
    const double minY = y - m.ascender * run.size;
    const double maxY = minY + m.lineHeight * run.size;
    const double s = mScale;
    return IRect(static_cast<float>(minX / s), static_cast<float>(minY / s),
                 static_cast<float>(maxX / s), static_cast<float>(maxY / s));
}

void Canvas::drawText(const TextStyle &t, const char *str, const IRect &r, float blend)
{
    cairo_save(mCr);
    TextRun run;
    if (!layoutText(t, str, run) || run.glyphs.empty()) {
        cairo_restore(mCr);
        return;
    }
    const double s = mScale;
    double x = 0.0;
    if (t.align == Align::Near)
        x = r.L * s;
    else if (t.align == Align::Center)
        x = r.MW() * s - run.advance * 0.5;
    else
        x = r.R * s - run.advance;

    const FontMetrics &m = *run.metrics;
    double y = 0.0;
    if (t.valign == VAlign::Top)
        y = r.T * s + m.ascender * run.size;
    else if (t.valign == VAlign::Middle)
        y = r.MH() * s + (m.ascender + m.descender) / 2.0 * run.size;
    else
        y = r.B * s + m.descender * run.size;

    const double ox = std::floor(x), oy = std::floor(y);
    for (cairo_glyph_t &g : run.glyphs) {
        g.x += ox;
        g.y = oy;
    }
    setSource(t.color, blend);
    cairo_show_glyphs(mCr, run.glyphs.data(), static_cast<int>(run.glyphs.size()));
    cairo_new_path(mCr);
    cairo_restore(mCr);
}

//------------------------------------------------------------------------
// Bitmaps
//------------------------------------------------------------------------
namespace
{
// Paint the whole of `b` stretched over the layout box (x, y, w, h). The
// original's image pattern spans the bitmap's TRUNCATED layout size, so an
// @2x file with an odd pixel count is squeezed by that last half pixel there
// too.
void paintBitmapBox(cairo_t *cr, const Bitmap &b, double x, double y, double w, double h,
                    float blend)
{
    const int pw = cairo_image_surface_get_width(b.surface);
    const int ph = cairo_image_surface_get_height(b.surface);
    if (pw <= 0 || ph <= 0 || w <= 0.0 || h <= 0.0)
        return;
    cairo_translate(cr, x, y);
    cairo_scale(cr, w / pw, h / ph);
    cairo_set_source_surface(cr, b.surface, 0.0, 0.0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
    cairo_paint_with_alpha(cr, blend);
}
} // namespace

void Canvas::drawBitmap(const Bitmap &b, const IRect &r, float blend)
{
    if (!b)
        return;
    cairo_save(mCr);
    cairo_new_path(mCr);
    cairo_rectangle(mCr, r.L, r.T, r.W(), r.H());
    cairo_clip(mCr);
    // Clipped to the art's own box as well: outside it the original's image
    // pattern is transparent.
    cairo_rectangle(mCr, r.L, r.T, b.w, b.h);
    cairo_clip(mCr);
    paintBitmapBox(mCr, b, r.L, r.T, b.w, b.h, blend);
    cairo_restore(mCr);
}

void Canvas::drawFittedBitmap(const Bitmap &b, const IRect &r, float blend)
{
    if (!b)
        return;
    cairo_save(mCr);
    cairo_new_path(mCr);
    cairo_rectangle(mCr, r.L, r.T, r.W(), r.H());
    cairo_clip(mCr);
    paintBitmapBox(mCr, b, r.L, r.T, r.W(), r.H(), blend);
    cairo_restore(mCr);
}

void Canvas::drawDeviceSurface(cairo_surface_t *s, int deviceX, int deviceY, float blend)
{
    if (!s)
        return;
    cairo_save(mCr);
    cairo_identity_matrix(mCr);
    cairo_set_source_surface(mCr, s, deviceX, deviceY);
    cairo_paint_with_alpha(mCr, blend);
    cairo_restore(mCr);
}

void Canvas::pushClip(const IRect &r)
{
    cairo_save(mCr);
    cairo_new_path(mCr);
    cairo_rectangle(mCr, r.L, r.T, r.W(), r.H());
    cairo_clip(mCr);
}

//------------------------------------------------------------------------
void Canvas::setColor(uint32_t rgb, int alpha)
{
    cairo_set_source_rgba(mCr, ((rgb >> 16) & 0xff) / 255.0, ((rgb >> 8) & 0xff) / 255.0,
                          (rgb & 0xff) / 255.0, alpha / 255.0);
}

void Canvas::setPenSize(float px)
{
    cairo_set_line_width(mCr, px);
}

//------------------------------------------------------------------------
void Canvas::fillRect(const Rect &r)
{
    cairo_rectangle(mCr, r.x, r.y, r.w, r.h);
    cairo_fill(mCr);
}

void Canvas::fillRoundRect(const Rect &r, float radius)
{
    roundRectPath(mCr, r, radius);
    cairo_fill(mCr);
}

void Canvas::strokeRoundRect(const Rect &r, float radius)
{
    // Half-pixel offset so a 1px stroke lands ON the boundary rather than
    // straddling two pixel rows.
    roundRectPath(mCr, Rect(r.x + 0.5f, r.y + 0.5f, r.w - 1.0f, r.h - 1.0f), radius);
    cairo_stroke(mCr);
}

void Canvas::strokeLine(float x0, float y0, float x1, float y1)
{
    cairo_move_to(mCr, x0, y0);
    cairo_line_to(mCr, x1, y1);
    cairo_stroke(mCr);
}

void Canvas::fillEllipse(const Rect &r)
{
    fillEllipse(r.centerX(), r.centerY(), r.w * 0.5f, r.h * 0.5f);
}

void Canvas::fillEllipse(float cx, float cy, float rx, float ry)
{
    if (rx <= 0.0f || ry <= 0.0f)
        return;
    cairo_save(mCr);
    cairo_translate(mCr, cx, cy);
    cairo_scale(mCr, rx, ry);
    cairo_arc(mCr, 0.0, 0.0, 1.0, 0.0, 2.0 * kPi);
    cairo_restore(mCr); // restore before filling: keeps the pen circular
    cairo_fill(mCr);
}

void Canvas::strokeEllipse(float cx, float cy, float rx, float ry)
{
    if (rx <= 0.0f || ry <= 0.0f)
        return;
    cairo_save(mCr);
    cairo_translate(mCr, cx, cy);
    cairo_scale(mCr, rx, ry);
    cairo_arc(mCr, 0.0, 0.0, 1.0, 0.0, 2.0 * kPi);
    cairo_restore(mCr);
    cairo_stroke(mCr);
}

//------------------------------------------------------------------------
// Knob convention -> Cairo. Knob angles are degrees with 0 straight up and
// positive clockwise; Cairo's cairo_arc takes radians measured clockwise from
// east in a y-down space. An angle A therefore maps to (A - 90) degrees, and
// because both conventions run clockwise the sweep direction is preserved —
// cairo_arc always goes in increasing-angle (clockwise) order, which is what
// a0 < a1 means here too.
void Canvas::strokeArc(float cx, float cy, float radius, double a0Deg, double a1Deg, float pen,
                       uint32_t rgb)
{
    if (radius <= 0.0f)
        return;
    setColor(rgb);
    setPenSize(pen);
    const double a0 = (a0Deg - 90.0) * kPi / 180.0;
    const double a1 = (a1Deg - 90.0) * kPi / 180.0;
    cairo_new_sub_path(mCr);
    if (a1 >= a0)
        cairo_arc(mCr, cx, cy, radius, a0, a1);
    else
        cairo_arc_negative(mCr, cx, cy, radius, a0, a1);
    cairo_stroke(mCr);
    setPenSize(1.0f);
}

//------------------------------------------------------------------------
void Canvas::drawImage(cairo_surface_t *image, const Rect &dest)
{
    if (!image || dest.w <= 0.0f || dest.h <= 0.0f)
        return;
    const int iw = cairo_image_surface_get_width(image);
    const int ih = cairo_image_surface_get_height(image);
    if (iw <= 0 || ih <= 0)
        return;

    cairo_save(mCr);
    cairo_translate(mCr, dest.x, dest.y);
    cairo_scale(mCr, dest.w / static_cast<double>(iw), dest.h / static_cast<double>(ih));
    cairo_set_source_surface(mCr, image, 0.0, 0.0);
    // GOOD filtering: the raster layers are imported at @2x and drawn down to
    // 1x, so the downscale quality is visible on every panel edge.
    cairo_pattern_set_filter(cairo_get_source(mCr), CAIRO_FILTER_GOOD);
    cairo_rectangle(mCr, 0.0, 0.0, iw, ih);
    cairo_fill(mCr);
    cairo_restore(mCr);
}

void Canvas::drawImageCentered(cairo_surface_t *image, float cx, float cy)
{
    if (!image)
        return;
    const float w = static_cast<float>(cairo_image_surface_get_width(image));
    const float h = static_cast<float>(cairo_image_surface_get_height(image));
    drawImage(image, Rect(cx - w * 0.5f, cy - h * 0.5f, w, h));
}

//------------------------------------------------------------------------
void Canvas::applyFont() const
{
    if (mFonts) {
        cairo_font_face_t *face = (mFont == Font::Title) ? mFonts->title() : mFonts->body();
        if (face)
            cairo_set_font_face(mCr, face);
    }
    cairo_set_font_size(mCr, mFontSize);
}

void Canvas::setFont(Font f)
{
    mFont = f;
    applyFont();
}

void Canvas::setFontSize(float px)
{
    mFontSize = px;
    cairo_set_font_size(mCr, px);
}

void Canvas::drawString(const char *text, float x, float y)
{
    if (!text || !*text)
        return;
    cairo_move_to(mCr, x, y);
    cairo_show_text(mCr, text);
    cairo_new_path(mCr); // show_text leaves the current point set
}

float Canvas::stringWidth(const char *text) const
{
    if (!text || !*text)
        return 0.0f;
    cairo_text_extents_t ext;
    cairo_text_extents(mCr, text, &ext);
    // x_advance, not width: this is where the next glyph would start, which is
    // what centring and truncation need.
    return static_cast<float>(ext.x_advance);
}

std::string Canvas::clipToWidth(const std::string &s, float maxW) const
{
    if (stringWidth(s.c_str()) <= maxW)
        return s;

    // Trim whole UTF-8 characters off the end until the string plus an
    // ellipsis fits. Cutting mid-sequence would emit a replacement glyph.
    std::string cut = s;
    while (!cut.empty()) {
        // Step back over one UTF-8 character.
        size_t n = cut.size() - 1;
        while (n > 0 && (static_cast<unsigned char>(cut[n]) & 0xC0) == 0x80)
            --n;
        cut.resize(n);
        if (cut.empty())
            break;
        const std::string candidate = cut + "\xE2\x80\xA6"; // U+2026 HORIZONTAL ELLIPSIS
        if (stringWidth(candidate.c_str()) <= maxW)
            return candidate;
    }
    return std::string();
}

//------------------------------------------------------------------------
void Canvas::pushClip(const Rect &r)
{
    cairo_save(mCr);
    cairo_rectangle(mCr, r.x, r.y, r.w, r.h);
    cairo_clip(mCr);
}

void Canvas::popClip()
{
    cairo_restore(mCr);
    // cairo_restore also rolls back the font selection made before the save.
    applyFont();
}

} // namespace NAMix
