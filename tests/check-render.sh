#!/usr/bin/env bash
set -euo pipefail

# Checks a --render PNG: its format and size, and that the window was drawn all
# the way to its far corner.
# Usage: check-render.sh <file.png> <width>x<height>
png="$1" size="$2"
if [[ "$(magick identify -format '%m %wx%h' "$png")" != "PNG $size" ]]; then
  echo "render has the wrong format or size: $png" >&2
  exit 1
fi

# Qt 6.12.1's offscreen platform on GLX draws only the top-left 100x100 of a
# window and leaves the rest transparent, which a format and size check cannot
# see. Every view paints its background and chrome over the whole window, so
# the bottom-right quarter, well clear of that corner, must hold more than one
# colour and no fully transparent pixel.
width="${size%x*}" height="${size#*x}"
read -r colours alpha < <(magick "$png" \
  -crop "$((width / 2))x$((height / 2))+$((width / 2))+$((height / 2))" +repage -alpha set \
  -format '%k %[fx:minima.a]\n' info:)
if (( colours < 2 )) || ! awk -v alpha="$alpha" 'BEGIN { exit !(alpha > 0) }'; then
  echo "render is blank or unfinished in its bottom-right quarter" \
    "($colours colours, least alpha $alpha): $png" >&2
  exit 1
fi
