# Omaroll development notes

Consult [current status](docs/STATUS.md) for planning or release work. Check the
latest published release when preparing publication, not on every edit.
PLAN.md is a historical design record, not the current work queue.

## Build and validate

```sh
cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/release -j4
# tests for what you changed
bash tests/run-isolated.sh build/release ctest --test-dir build/release -R <name> --output-on-failure
```

The `build-and-test` job in `.github/workflows/ci.yml` runs the full `ctest` suite
and `tests/run-opengl.sh` on every pull request. Run them locally
(`bash tests/run-isolated.sh build/release`, then
`bash tests/run-isolated.sh build/release bash tests/run-opengl.sh build/release`)
when CI can't, or when chasing a CI failure.

Local checks require `bubblewrap`. Keep media tests, benchmarks and renders in
this sandbox. Blocking PulseAudio alone does not block native PipeWire.
Do not expose desktop audio, notification or clipboard services to tests.
Use [validation](tests/README.md) for sanitizer and acceptance requirements.

A deterministic render writes inside the sandbox's writable build directory:

```sh
bash tests/run-isolated.sh build/release build/release/omaroll \
  --render "$PWD/build/release/grid.png" --render-view grid
```

Use the OpenGL runner to verify video pixels. Do not drive the active desktop
for automated checks. Explicit physical desktop acceptance is a separate gate.

## Identity

- Preserve the app ID `io.github.tsouth89.omaroll`. The account rename did not
  change desktop, AppStream or compositor identifiers.

## Implementation rules

- C++20, Qt 6.8 or newer, Qt Quick, CMake/Ninja; MIT license.
- Check the installed Omarchy helpers and source before adding a feature.
  Annotation uses the configured editor, conversion/resize uses
  `omarchy-transcode` where suitable, and sharing uses the existing actions.
- Discovery is read-only. Explicit rename/Trash actions need their existing
  confirmations and organization updates. Image corrections save copies.
- Preserve media opacity and the app's Hyprland opacity opt-out. Theme colors,
  alpha, corner radius and font come from the existing theme integration.
- Thumbnails account for device pixel ratio. Test light/dark themes and narrow
  windows when changing layout; keep expensive work off the GUI thread.
- Headless frame submission does not prove physical audio or Wayland
  presentation.
