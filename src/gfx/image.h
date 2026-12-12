// ImageCache — the seven raster art layers, loaded from the bundle as PNG.
//
// Cairo reads PNG natively (cairo_image_surface_create_from_png), so nothing
// links libpng directly. Each layer ships at the three resolutions the original
// plug-in ships it at -- <name>.png, <name>@2x.png and <name>@3x.png, imported
// by gui/import_assets.sh -- and bitmap() chooses among them exactly as the
// original's IGraphics::LoadBitmap does: the file for the requested scale if it
// exists, else the nearest one that does. The original's files are not exact
// multiples of each other (Lines is 594x396 at 1x but 1206x804 at @2x), and
// since its controls place art by the chosen file's own size, so does this.
//
// Every load is checked: a missing or corrupt file yields a null surface, one
// warning, and a cached null so the warning does not repeat every frame. Null
// surfaces are silently skipped by the Canvas image calls, so the panel falls
// back to its flat-colour drawing instead of failing.

#pragma once

#include "canvas.h"

#include <cairo/cairo.h>

#include <map>
#include <set>
#include <string>

namespace NAMix
{

//------------------------------------------------------------------------
class ImageCache
{
public:
    ImageCache() = default;
    ~ImageCache();

    ImageCache(const ImageCache &) = delete;
    ImageCache &operator=(const ImageCache &) = delete;

    // Layers are loaded from <resourceDir>/img/<name>.png.
    void setResourceDir(const std::string &resourceDir)
    {
        mDir = resourceDir;
    }

    // Returns a surface owned by the cache — never destroy it — or null.
    // The 1x file.
    cairo_surface_t *get(const char *name);

    // The layer for drawing at `scale` device pixels per layout unit: the file
    // for ceil(scale), capped at @3x, or the closest scale that exists. An
    // empty Bitmap if none of the three loads.
    Bitmap bitmap(const char *name, float scale);

private:
    // One file, by its exact name: "Lines" or "Lines@2x". Cached, null on failure.
    cairo_surface_t *load(const std::string &file, bool warn);

    std::string mDir;
    std::map<std::string, cairo_surface_t *> mCache; // null entry = load failed
    std::set<std::string> mWarned;                   // names bitmap() found no file for
};

} // namespace NAMix
