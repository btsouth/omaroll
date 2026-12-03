# Roadmap

Omaroll is the photo, video and screenshot library for Omarchy. It sits beside
Omarchy's own apps rather than replacing them: Omarchy's viewer (Omaview from
4.6, imv before) opens a file you double-click and its document viewer reads PDFs, while Omaroll finds files again,
organizes them, makes a quick correction and shares the result. Its own viewer
serves the library. Discovery stays read-only and core use stays offline.

See [project status](STATUS.md) for the latest release and current work.

## Current priorities

- Make the library the reason to install Omaroll: navigation, search,
  selection, organization and clear feedback, with controls that work in
  narrow windows and both themes. The viewer gets fixes, not a race with
  Omaview for features.
- Hand work to Omarchy's own tools where one exists (Omacut, Omasnap, Omaview,
  Papers, `omarchy-transcode`) and follow them as Omarchy changes.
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
- **Taking over Omarchy's defaults.** Omaroll no longer asks to become the app
  that opens pictures and videos; `omaroll --set-default` stays for people who
  want it.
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
