// panelrender — render the editor offline to a PNG.
//
// It draws the plug-in's own editor class (NamEditorView) through the same
// code path a host window paints, but into an image surface: no X server, no
// host, no window. That makes it the reference shot to set beside the original
// plug-in's panel, and a quick check of the art and fonts a build will load.
//
// Usage: panelrender <output.png> [resource-dir] [scale]
//   resource-dir  where img/ and fonts/ live; defaults to the usual runtime
//                 resolution (NAMIX_RESOURCE_DIR, the bundle layout, or an
//                 executable-relative dir). Pass "" to keep the default and
//                 still give a scale.
//   scale         device pixels per layout unit, 0.5 to 4 (default 1). Art is
//                 chosen by the screen scale, so 2 renders the @2x set.

#include "namcontroller.h"
#include "namview.h"
#include "platform/respath.h"

#include <cairo.h>

#include <cstdio>
#include <cstdlib>
#include <string>

using namespace Steinberg;
using namespace NAMix;

namespace
{

// The editor with its offscreen entry points opened up. onAttached() is what
// loads the fonts and art; nothing in it touches a window.
class OfflineView : public NamEditorView
{
public:
    using NamEditorView::NamEditorView;

    bool render(const char *path, float scale)
    {
        // The screen scale picks the bitmap set, exactly as in a host.
        setContentScaleFactor(scale);
        onAttached();

        const int w = static_cast<int>(kWidth * scale + 0.5f);
        const int h = static_cast<int>(kHeight * scale + 0.5f);
        cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
        if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
            fprintf(stderr, "panelrender: cannot create a %dx%d surface\n", w, h);
            cairo_surface_destroy(surface);
            return false;
        }
        cairo_t *cr = cairo_create(surface);
        drawPanel(cr, scale);
        const cairo_status_t drawn = cairo_status(cr);
        cairo_destroy(cr);
        cairo_surface_flush(surface);

        bool ok = drawn == CAIRO_STATUS_SUCCESS;
        if (!ok)
            fprintf(stderr, "panelrender: drawing failed: %s\n", cairo_status_to_string(drawn));
        const cairo_status_t written = cairo_surface_write_to_png(surface, path);
        if (written != CAIRO_STATUS_SUCCESS) {
            fprintf(stderr, "panelrender: cannot write %s: %s\n", path,
                    cairo_status_to_string(written));
            ok = false;
        }
        cairo_surface_destroy(surface);
        onRemoved();
        return ok;
    }
};

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 4) {
        fprintf(stderr, "usage: %s <output.png> [resource-dir] [scale]\n", argv[0]);
        return 2;
    }
    if (argc >= 3 && argv[2][0] != '\0')
        setResourceDirOverride(argv[2]);

    float scale = 1.0f;
    if (argc == 4) {
        char *end = nullptr;
        scale = std::strtof(argv[3], &end);
        if (!end || *end != '\0' || !(scale >= 0.5f && scale <= 4.0f)) {
            fprintf(stderr, "panelrender: scale must be a number from 0.5 to 4\n");
            return 2;
        }
    }

    if (resourceDir().empty())
        fprintf(stderr, "panelrender: no resource directory found; art and fonts fall back\n");

    IPtr<NamController> controller = owned(new NamController);
    if (controller->initialize(nullptr) != kResultOk) {
        fprintf(stderr, "panelrender: the controller failed to initialise\n");
        return 1;
    }
    bool ok = false;
    {
        IPtr<OfflineView> view = owned(new OfflineView(controller));
        ok = view->render(argv[1], scale);
    }
    controller->terminate();
    if (ok)
        printf("%s\n", argv[1]);
    return ok ? 0 : 1;
}
