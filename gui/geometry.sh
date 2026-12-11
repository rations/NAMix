# Canvas size, art source and palette for the NAMix editor art. Sourced by
# import_assets.sh. Values are layout (1x) pixels; the art is imported at 1x,
# @2x and @3x as the original ships it.
#
# The editor's own layout is computed in src/namview.cpp with the original
# plug-in's IRECT arithmetic (src/gfx/irect.h), not from constants here.
# The raster layers are the plugin's own MIT-licensed art; the ten icons ship
# as the original SVGs and are rasterised at runtime. Knob pointers/arcs, meter
# fills and switch handles are drawn in code, exactly as the original does.

# Editor canvas.
WIN_W=600
WIN_H=400

# Upstream art source (MIT, Steven Atkinson). Override with NAM_UPSTREAM=... .
: "${NAM_UPSTREAM:=/home/human/third_party/NeuralAmpModelerPlugin/NeuralAmpModeler/resources/img}"

# Palette (from the original Colors.h).
BG_COLOR="#1D1A1F"    # raisin-black backdrop
AZURE="#5085E8"       # theme accent (knob pointer, meter fill, switch-on)
TEXT_COLOR="#F2F2F2"  # near-white labels
DIM_COLOR="#A2B2BF"   # cadet blue (empty / disabled text)
PEAK_COLOR="#FF3B30"  # meter peak marker
