# Roadmap

Omaroll should cover everyday media viewing and organization on Omarchy:
open files quickly, find them again, make a quick correction, and share the
result. Discovery stays read-only and core use stays offline.

See [project status](STATUS.md) for the latest release and current work.

## Current priorities

- Refine the quick viewer and library together: navigation, search, selection,
  clear feedback, and controls that work in narrow windows and both themes.
- Use the [continuous-input comparison](performance/2026-10-03-gallery-loading/README.md)
  when evaluating gallery scheduling. Preserve cached navigation and distinguish
  submitted frames from desktop presentation and physical audio.
- Improve desktop integration and reliability from reproducible problems and
  user feedback. Preserve originals and keep specialist editing in the
  existing tools.
- Very large pictures in formats other than JPEG still decode whole when
  zoomed in, since their decoders cannot read part of a picture.

Shipped work is in the [changelog](../CHANGELOG.md).

## Open questions

- **Physical desktop gates.** Installed field acceptance and Wayland/GPU
  presentation numbers and regression budgets need the real Omarchy session.
  Headless runs cannot close them.

## Out of scope

Considered for 1.8.0 and left out; revisit only with a fresh decision:

- **Writing XMP sidecars.** Keywords, ratings and descriptions in XMP, IPTC
  and `.xmp` sidecars are read; writing them back would go against the
  read-only organization policy, and the versioned JSON backup already covers
  portability.
- **Video chapters, play queue and loop.** The viewer plays video; these
  additional controls are outside the current scope.
- **Subtitle styling and a separate track picker.** Tracks are already named
  and the default rendering is readable.
- **Offline Places from EXIF GPS.** Needs a bundled geodata table.
- **A PDF reader in Omaroll.** PDFs are read in the document viewer (Papers on
  Omarchy); Omaroll lists, previews and searches them.
- **A duplicate/similar review flow.** Provided by the filters, Keep selected
  and compare.
- **Target-monitor fullscreen.** Hyprland owns window placement.

## Reliability, scale and adoption

- Maintain the animated-image, video-track, subtitle and rendered-pixel checks
  already running in CI. Local tests stay audio-isolated.
- Extend the benchmarks with warm navigation and 50k mixed libraries where
  they can run headless; the Wayland presentation and GPU memory numbers need
  the desktop.
- Omaroll is in [Omarchy's package repository](https://github.com/omacom/omarchy-pkgs/pull/295),
  on edge first and on rc and stable as Omarchy promotes them.

Installation by default and MIME defaults are separate upstream decisions. Advanced editing remains available through Omarchy's
existing tools.

Report concrete missing workflows and reproducible problems in
[GitHub issues](https://github.com/btsouth/omaroll/issues).
