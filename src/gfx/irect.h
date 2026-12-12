// IRect — the original plug-in's rectangle arithmetic, so its layout code can
// be carried over call for call.
//
// The original lays its panel out with iPlug2's IRECT: a float rectangle held
// as left/top/right/bottom, cut up by GetPadded, GetFromTop, GetGridCell and
// friends. Every method here has the semantics of the IRECT method of the same
// name (iPlug2, IGraphics/IGraphicsStructs.h), so a line such as
//
//     contentArea.GetFromBottom(2 * fileHeight).GetFromTop(fileHeight)
//
// becomes contentArea.fromBottom(2 * fileHeight).fromTop(fileHeight) here and
// lands on exactly the same pixels. Only the names are shortened; none of the
// arithmetic is changed. Edges are exclusive on the right and bottom, as
// IRECT's are and as Canvas's Rect is.

#pragma once

#include "canvas.h"

#include <algorithm>

namespace NAMix
{

enum class Dir { Horizontal, Vertical };

struct IRect {
    float L = 0, T = 0, R = 0, B = 0;

    constexpr IRect() = default;
    constexpr IRect(float l, float t, float r, float b) : L(l), T(t), R(r), B(b)
    {
    }

    constexpr float W() const
    {
        return R - L;
    }
    constexpr float H() const
    {
        return B - T;
    }
    constexpr float MW() const
    {
        return 0.5f * (L + R);
    }
    constexpr float MH() const
    {
        return 0.5f * (T + B);
    }
    constexpr bool empty() const
    {
        return L == 0 && T == 0 && R == 0 && B == 0;
    }
    // IRECT::Contains: inclusive of the left/top edges, exclusive of the
    // right/bottom ones.
    constexpr bool contains(float x, float y) const
    {
        return x >= L && x < R && y >= T && y < B;
    }
    Rect rect() const
    {
        return Rect(L, T, W(), H());
    }

    IRect padded(float p) const
    {
        return IRect(L - p, T - p, R + p, B + p);
    }
    IRect padded(float l, float t, float r, float b) const
    {
        return IRect(L - l, T - t, R + r, B + b);
    }
    IRect hPadded(float p) const
    {
        return IRect(L - p, T, R + p, B);
    }
    IRect vPadded(float p) const
    {
        return IRect(L, T - p, R, B + p);
    }
    IRect midHPadded(float p) const
    {
        return IRect(MW() - p, T, MW() + p, B);
    }
    IRect midVPadded(float p) const
    {
        return IRect(L, MH() - p, R, MH() + p);
    }
    IRect fromTop(float a) const
    {
        return IRect(L, T, R, T + a);
    }
    IRect fromBottom(float a) const
    {
        return IRect(L, B - a, R, B);
    }
    IRect fromLeft(float a) const
    {
        return IRect(L, T, L + a, B);
    }
    IRect fromRight(float a) const
    {
        return IRect(R - a, T, R, B);
    }
    IRect fromTRHC(float w, float h) const
    {
        return IRect(R - w, T, R, T + h);
    }
    IRect fromBRHC(float w, float h) const
    {
        return IRect(R - w, B - h, R, B);
    }
    IRect reducedFromTop(float a) const
    {
        return IRect(L, T + a, R, B);
    }
    IRect reducedFromBottom(float a) const
    {
        return IRect(L, T, R, B - a);
    }
    IRect reducedFromLeft(float a) const
    {
        return IRect(L + a, T, R, B);
    }
    IRect reducedFromRight(float a) const
    {
        return IRect(L, T, R - a, B);
    }
    // IRECT::ReduceFromLeft / ReduceFromRight: cut a strip off this rect and
    // return it.
    IRect reduceFromLeft(float a)
    {
        const IRect r = fromLeft(a);
        L += a;
        return r;
    }
    IRect reduceFromRight(float a)
    {
        const IRect r = fromRight(a);
        R -= a;
        return r;
    }
    IRect translated(float x, float y) const
    {
        return IRect(L + x, T + y, R + x, B + y);
    }
    IRect hShifted(float x) const
    {
        return translated(x, 0.0f);
    }
    IRect vShifted(float y) const
    {
        return translated(0.0f, y);
    }
    IRect scaledAboutCentre(float s) const
    {
        const float x = MW(), y = MH(), hw = W() / 2.0f, hh = H() / 2.0f;
        return IRect(x - hw * s, y - hh * s, x + hw * s, y + hh * s);
    }
    // IRECT::GetCentredInside(w, h): at least 1 wide; h <= 0 makes a square.
    IRect centredInside(float w, float h = 0.0f) const
    {
        w = std::max(w, 1.0f);
        if (h <= 0.0f)
            h = w;
        const float l = MW() - w / 2.0f, t = MH() - h / 2.0f;
        return IRect(l, t, l + w, t + h);
    }
    IRect subRectVertical(int n, int i) const
    {
        const float h = H() / static_cast<float>(n), t = h * static_cast<float>(i);
        return IRect(L, T + t, R, T + t + h);
    }
    IRect subRectHorizontal(int n, int i) const
    {
        const float w = W() / static_cast<float>(n), l = w * static_cast<float>(i);
        return IRect(L + l, T, L + l + w, B);
    }
    IRect subRect(Dir d, int n, int i) const
    {
        return d == Dir::Vertical ? subRectVertical(n, i) : subRectHorizontal(n, i);
    }
    IRect gridCell(int row, int col, int nRows, int nCols) const
    {
        return subRectVertical(nRows, row).subRectHorizontal(nCols, col);
    }
    // IRECT::FracRectVertical(frac, fromTop = false): the bottom `frac` of it.
    IRect fracRectVertical(float frac) const
    {
        const float h = H() * frac;
        return IRect(L, B - h, R, B);
    }
    // IRECT::LinearInterpolateBetween.
    static IRect lerp(const IRect &a, const IRect &b, float t)
    {
        return IRect(a.L + (b.L - a.L) * t, a.T + (b.T - a.T) * t, a.R + (b.R - a.R) * t,
                     a.B + (b.B - a.B) * t);
    }
};

} // namespace NAMix
