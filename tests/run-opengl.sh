#!/usr/bin/env bash
set -euo pipefail

# Needs no display of its own: every suite and render below starts a private
# Xvfb.
# The demo and UI suite create disposable profiles and media libraries.
build_dir=$(realpath "${1:-build/release}")
output_dir="$build_dir/opengl-renders"
checks="$(cd "$(dirname "$0")" && pwd)"
fixtures="$checks/fixtures/themes"
mkdir -p "$output_dir"
export QT_QPA_PLATFORM=offscreen QT_QPA_PLATFORMTHEME= QT_IM_MODULE=compose
export QT_QUICK_BACKEND=rhi QSG_RHI_BACKEND=opengl LIBGL_ALWAYS_SOFTWARE=1
export OMAROLL_REQUIRE_OPENGL=1
export QT_AUDIO_BACKEND=pulseaudio PULSE_SERVER=unix:/nonexistent PIPEWIRE_REMOTE=omaroll-no-audio

# Separate processes with their own scratch profiles, so they can overlap.
# The limits only catch a hang. The emulated aarch64 runner already needs
# about 100 s for the viewer suite under ctest, and more with software GL.
#
# The suites and renders run on xcb, each on a private Xvfb display of its own,
# not on offscreen: Qt 6.12.1's offscreen platform draws only a 100x100 corner
# of each window on GLX, leaving the rest of every grab undefined. xcb on Xvfb
# takes the same Mesa OpenGL path users get on X11, and xvfb-run -a keeps them
# off any real desktop even when this script runs outside CI.
# Each starts its search for a free display at its own number, so parallel
# xvfb-run calls cannot race for the same one.
xvfb() { # first-display command...
  local display="$1"
  shift
  env -u WAYLAND_DISPLAY QT_QPA_PLATFORM=xcb OMAROLL_TEST_QPA_PLATFORM=xcb \
    OMAROLL_RENDER_PLATFORM=xcb \
    xvfb-run -a -n "$display" -s "-screen 0 1920x1200x24" "$@"
}
xvfb 120 timeout 360 "$build_dir/omaroll_ui_tests" &
ui_tests=$!
xvfb 160 timeout 360 "$build_dir/omaroll_viewer_tests" &
viewer_tests=$!
suites_failed=0
wait "$ui_tests" || suites_failed=1
wait "$viewer_tests" || suites_failed=1
(( suites_failed == 0 ))

# Every render is its own process under a disposable profile, so it draws with
# the fixture's palette rather than whatever theme this machine happens to use.
# The profile is also what keeps the renders identical in CI, where no theme is
# installed at all. Each render gets a profile of its own, so they can run side
# by side: most of a render is deliberate settling, not work.
render() { # display theme view size [text-size]
  local display="$1" theme="$2" view="$3" size="$4" text="${5:-}"
  local name="$theme-$view-$size${text:+-text$text}"
  local profile="$build_dir/render-profile/$name"
  rm -rf -- "$profile"
  mkdir -p "$profile/.local/state/omarchy"
  cp -r "$fixtures/$theme" "$profile/.local/state/omarchy/current"
  # Omarchy's text size, as `omarchy display text size` writes it.
  if [[ -n "$text" ]]; then
    mkdir -p "$profile/.config/omarchy"
    printf '[font]\nbase-size = %s\n' "$text" >"$profile/.config/omarchy/shell.toml"
  fi
  local png="$output_dir/$name.png"
  rm -f -- "$png"
  HOME="$profile" xvfb "$display" timeout 60 "$build_dir/omaroll" --render "$png" \
    --render-view "$view" --render-size "$size" >"$profile/render.log" 2>&1 || {
    echo "render failed: $name" >&2
    cat "$profile/render.log" >&2
    return 1
  }
  "$checks/check-render.sh" "$png" "$size"
}

# Every view in the dark palette. The light palette then re-renders the surfaces
# that carry the most chrome, where a light background changes what is readable.
# The smallest window the app allows, where the chrome has the least room, gets
# the views that collided there, and a document in both palettes.
renders=()
for view in grid grid-filenames detail document video slideshow matte corrections compare export rename ocr duplicates browser sidebar settings editors pins context-menu selection-menu viewer viewer-video viewer-info viewer-menu viewer-help; do
  renders+=("dark $view 1280x820")
done
for view in grid grid-filenames detail document corrections compare duplicates browser sidebar settings editors pins context-menu selection-menu viewer viewer-info viewer-menu viewer-help; do
  renders+=("light $view 1280x820")
done
for view in grid grid-filenames detail video ocr document corrections editors pins context-menu selection-menu viewer viewer-video; do
  renders+=("dark $view 560x420")
done
for view in grid grid-filenames detail settings browser pins selection-menu document; do
  renders+=("light $view 560x420")
done
renders+=("dark settings 560x420" "dark browser 560x420")
renders+=("dark viewer-help 320x240" "light viewer-help 320x240")
renders+=("dark viewer-info 320x240" "light viewer-info 320x240")
# Omarchy's largest text size, where rows and bars must grow rather than clip,
# and its smallest.
for view in grid detail video context-menu settings browser viewer viewer-menu; do
  renders+=("dark $view 1280x820 20")
done
for view in grid detail selection-menu viewer-video; do
  renders+=("light $view 560x420 20")
done
for view in editors export rename settings; do
  renders+=("dark $view 560x420 20")
done
renders+=("dark viewer-help 320x240 20" "dark grid 1280x820 9")

jobs="${OMAROLL_RENDER_JOBS:-$(( $(nproc) * 3 ))}"
failed=0
running=0
display=200
for spec in "${renders[@]}"; do
  # shellcheck disable=SC2086
  render "$display" $spec &
  display=$((display + 1))
  running=$((running + 1))
  if (( running >= jobs )); then
    wait -n || failed=1
    running=$((running - 1))
  fi
done
while (( running > 0 )); do
  wait -n || failed=1
  running=$((running - 1))
done
(( failed == 0 ))
echo "rendered ${#renders[@]} views"
