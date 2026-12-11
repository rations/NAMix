// ImageCache implementation. See image.h.

#include "image.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace NAMix
{

//------------------------------------------------------------------------
ImageCache::~ImageCache()
{
    for (auto &entry : mCache)
        if (entry.second)
            cairo_surface_destroy(entry.second);
}

//------------------------------------------------------------------------
cairo_surface_t *ImageCache::get(const char *name)
{
    return load(name, true);
}

cairo_surface_t *ImageCache::load(const std::string &key, bool warn)
{
    auto it = mCache.find(key);
    if (it != mCache.end())
        return it->second; // may be null: a previous failure, already warned

    const std::string path = mDir + "/img/" + key + ".png";
    cairo_surface_t *surface = cairo_image_surface_create_from_png(path.c_str());
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        if (warn)
            fprintf(stderr, "NAMix: missing art %s (flat fallback)\n", path.c_str());
        cairo_surface_destroy(surface);
        surface = nullptr;
    }

    mCache[key] = surface;
    return surface;
}

//------------------------------------------------------------------------
// The original rounds its screen scale UP to pick a file and, if that file is
// missing, walks the others in IGraphics::SearchImageResource's order: the
// largest scale next, then downwards, skipping the one already tried.
Bitmap ImageCache::bitmap(const char *name, float scale)
{
    constexpr int kMaxScale = 3; // the original's MAX_IMG_SCALE
    const int target = std::clamp(static_cast<int>(std::ceil(scale - 1e-4f)), 1, kMaxScale);
    int order[kMaxScale] = {};
    int n = 0;
    for (int s = target; s > 0 && n < kMaxScale;) {
        order[n++] = s;
        if (s == target && target != kMaxScale)
            s = kMaxScale;
        else if (s == target + 1)
            s = target - 1;
        else
            --s;
    }

    for (int i = 0; i < n; ++i) {
        const int s = order[i];
        const std::string file =
            s == 1 ? std::string(name) : std::string(name) + "@" + std::to_string(s) + "x";
        cairo_surface_t *surface = load(file, false);
        if (!surface)
            continue;
        Bitmap b;
        b.surface = surface;
        b.scale = s;
        b.w = cairo_image_surface_get_width(surface) / s;
        b.h = cairo_image_surface_get_height(surface) / s;
        return b;
    }
    // Every frame asks again, so the warning is given once per name.
    if (mWarned.insert(name).second)
        fprintf(stderr, "NAMix: missing art %s/img/%s.png (flat fallback)\n", mDir.c_str(), name);
    return Bitmap();
}

} // namespace NAMix
