#!/bin/sh
# Render admin/Assets/logo.svg into admin/Assets/AppIcon.icns (needs rsvg-convert).
set -eu
cd "$(dirname "$0")/.."
set_dir="$(mktemp -d)/AppIcon.iconset"
mkdir -p "$set_dir"
for size in 16 32 128 256 512; do
  rsvg-convert -w "$size" -h "$size" admin/Assets/logo.svg -o "$set_dir/icon_${size}x${size}.png"
  double=$((size * 2))
  rsvg-convert -w "$double" -h "$double" admin/Assets/logo.svg -o "$set_dir/icon_${size}x${size}@2x.png"
done
iconutil -c icns "$set_dir" -o admin/Assets/AppIcon.icns
echo admin/Assets/AppIcon.icns
