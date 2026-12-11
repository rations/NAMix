#!/bin/sh
# Import the Neural Amp Modeler's MIT-licensed art into the NAMix bundle
# resource set. Dev-host only (needs ImageMagick); the committed files under
# ../resources/img are what ship — no end user ever runs this.
#
# Two kinds of asset, handled differently:
#
#   * The ten ICONS are copied as the original .svg files, verbatim. They are
#     rasterised at runtime, at exactly the size the layout asks for, by the
#     same NanoSVG rasteriser the original plugin renders them with — so the
#     glyph shapes match by construction and stay resolution-independent.
#
#   * The seven RASTER LAYERS carry the panel's visual identity (textured
#     backdrop, line overlay, knob face, file-row / meter / input-level
#     backgrounds, switch handle) and have no vector source. Each is imported
#     at all three of the original's resolutions -- <name>.png, <name>@2x.png
#     and <name>@3x.png -- because the editor chooses among them by the
#     screen's scale exactly as the original does, and places the art by the
#     chosen file's own size (the files are not exact multiples of each other).
#     They are converted to PNG32 because Cairo reads PNG only; Background is
#     a .jpg upstream, and is decoded once here, losslessly from then on.
#
# Everything else — knob pointers and arcs, meter fills, switch state, text —
# is drawn in code, exactly as the original does.
set -eu
cd "$(dirname "$0")"
. ./geometry.sh

OUT=../resources/img
mkdir -p "$OUT"

# ImageMagick 7 renamed `convert` to `magick`; accept either.
if command -v magick >/dev/null 2>&1; then
    IM="magick"
elif command -v convert >/dev/null 2>&1; then
    IM="convert"
else
    echo "ImageMagick not found (install imagemagick)" >&2
    exit 1
fi

[ -d "$NAM_UPSTREAM" ] || {
    echo "Upstream art not found at: $NAM_UPSTREAM" >&2
    echo "Set NAM_UPSTREAM=<path to NeuralAmpModeler/resources/img>" >&2
    exit 1
}

raster() { # raster <upstream-basename> : the 1x, @2x and @3x files
    for suffix in "" "@2x" "@3x"; do
        if [ -f "$NAM_UPSTREAM/$1$suffix.png" ]; then
            s="$NAM_UPSTREAM/$1$suffix.png"
        elif [ -f "$NAM_UPSTREAM/$1$suffix.jpg" ]; then
            s="$NAM_UPSTREAM/$1$suffix.jpg"
        else
            echo "MISSING: $1$suffix (looked in $NAM_UPSTREAM)" >&2
            exit 1
        fi
        "$IM" "$s" -strip PNG32:"$OUT/$1$suffix.png"
        echo "  $1$suffix.png  <-  $(basename "$s")"
    done
}

icon() { # icon <upstream-basename> : copy the original SVG verbatim
    s="$NAM_UPSTREAM/$1.svg"
    [ -f "$s" ] || { echo "MISSING SVG: $1" >&2; exit 1; }
    cp -- "$s" "$OUT/$1.svg"
    echo "  $1.svg  <-  $1.svg (verbatim)"
}

echo "Importing NAM art from: $NAM_UPSTREAM"

echo "Raster layers (1x, @2x and @3x, -> PNG32):"
raster Background
raster Lines
raster KnobBackground
raster FileBackground
raster MeterBackground
raster SlideSwitchHandle
raster InputLevelBackground

echo "Icons (original SVG, rasterised at runtime):"
icon ArrowLeft
icon ArrowRight
icon Cross
icon File
icon Gear
icon Globe
icon IRIconOff
icon IRIconOn
icon ModelIcon
icon SlimmableIcon

echo "Done -> $OUT"
