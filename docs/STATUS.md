# Project status

## Latest release

[Omaroll 1.21.1](https://github.com/btsouth/omaroll/releases/tag/v1.21.1), dated
9 December 2026. See the [changelog](../CHANGELOG.md#1211) for what it includes.

The release provides x86_64 and aarch64 Arch packages, a source archive and
PKGBUILD, with checksums and signed build provenance. Installation and
verification commands are in the [README](../README.md#install-or-update).

## Current work

Version 1.21.1 fixes the 1.21.0 indexing main-thread CPU regression, reads
JPEG, WebP, TIFF, MP4, MOV, MKV and WebM metadata in-process with `magick` and
`ffprobe` fallbacks, speeds up library scanning and folder filtering,
parallelizes duplicate and similarity scans, and cuts idle theme polling work.
It was built and tested in CI against Omarchy stable, Arch and aarch64 with
ASan/UBSan, TSan, fuzzing and offscreen renders, and measured on a 10,000-file
benchmark library; physical desktop presentation and audio were not re-checked.

Version 1.20.1 fixes two security issues, keeps pictures saved over by an
editor in their albums and tags, and fixes keyboard and delete bugs. Version
1.20.0 put albums, tags and dates in the sidebar, added Jump to date
and a date scrubber, and let tags and albums be edited from the preview, the
viewer and Organize, with undo. It was checked on a real Omarchy desktop with
AMD graphics, and every menu, popup and sheet was opened in an isolated
desktop in dark and light themes. Not checked: dragging a file out to another
app, speaker output, a second monitor and other display scales.

Version 1.19.1 fixes menus, tooltips, the PDF preview's find controls and
video details. The fixes came from the 1.19.0 check on a real Omarchy desktop
and from opening every menu, popup and sheet in an isolated desktop, in dark
and light themes and a narrow window. 4K playback was measured on AMD
graphics: frames go from the decoder to the screen without a copy, at the
same CPU cost as mpv. On NVIDIA Qt 6.12 still copies each frame.

Version 1.19.0 redesigns the library and viewer: date sections, file-manager
selection, search fields and combined filters, sort, rename, move and copy in
the viewer, undo for Trash and automatic backups of your organization. It reads
keywords, ratings and captions from XMP, IPTC and `.xmp` sidecars without
writing them, reviews duplicates and similar pictures in sets, and uses about
half the CPU it did for 4K playback with hardware decoding. It was built and
tested in CI and in local containers, including the sanitizer build and the
OpenGL renders.

Version 1.18.0 adds frame stepping, names audio and subtitle tracks by their
language, and brings deep zoom for very large JPEGs to the library's preview
and the compare view, which also stops decoding large pictures whole. It was
built and tested against Omarchy stable (Qt 6.11.2) and current Arch (Qt 6.12)
in CI and in local containers.

Version 1.17.0 starts video playback without waiting for the thumbnail,
converts wide-gamut photos to sRGB, and zooms into very large JPEGs in the
viewer by decoding only the part on screen. Hardware video decoding stays the
default; the video startup note records the comparison with software
decoding. On Omarchy stable the first decoded frame moved from about 254 to
157 ms in a software-rendered container. Deep zoom memory was measured in an
isolated desktop on the graphics card.

Version 1.16.1 opens photos larger than the screen from a copy the size of the
screen, preloads both neighbours as copies and returns freed pictures to the
system. Its memory and quality measurements ran in an isolated desktop that
renders in software, not on a physical graphics card.

Version 1.16.0 adds aarch64 packages. They are built and tested on Arch Linux
ARM in CI, the same way as x86_64, but have not been run on ARM hardware.
x86_64 packages are built against Omarchy's stable packages so they start on
the stable and rc channels; Omarchy has no aarch64 stable mirror to build
against.

Version 1.15.2 opens very large pictures, such as 150-megapixel scans, from a
copy the size of the screen and loads full resolution when zoomed in. Version
1.15.0 added an optional library folder sidebar, viewer looping, audio track
and subtitle timing controls, fit modes and shortcut help. Physical desktop
acceptance on Omarchy covered viewer tiling, video audio, media keys and
clipboard paste into other apps in an earlier release; 1.15.2 and later were
checked in an isolated Omarchy desktop, not on physical hardware.

Use the [roadmap](ROADMAP.md) for future work and open decisions.

The [mixed-media baseline](performance/2026-10-02-mixed-media/README.md) records
startup, whole-library jumps, viewer navigation and the preloading comparison.
Its generated fixtures and headless measurements have explicit limits.
The [bounded-work follow-up](performance/2026-10-03-bounded-media/README.md)
records neighboring-image admission, thumbnail cancellation and repeated
navigation measurements.
The [gallery loading follow-up](performance/2026-10-03-gallery-loading/README.md)
records sizing and recycling fixes, continuous input, and a discarded scheduling
policy that regressed cached navigation.
The [screen-sized copies](performance/2026-10-14-screen-copies/README.md) record
measures memory, startup and picture quality for photos larger than the screen.
The [video startup](performance/2026-10-14-video-startup/README.md) note records
first-frame timing and the hardware and software decoding comparison.
The [deep zoom](performance/2026-10-14-deep-zoom/README.md) note records area
decode times and memory for a 150-megapixel JPEG.

Omaroll is in Omarchy's package repository
([omarchy-pkgs#295](https://github.com/omacom/omarchy-pkgs/pull/295), merged 26
October 2026). It is on edge and reaches rc and stable when Omarchy promotes
them. Omarchy's updater watches our GitHub releases, so a release needs no
upstream PR as long as it keeps the `vX.Y.Z` tag, the `omaroll-X.Y.Z.tar.gz`
and `SHA256SUMS` assets and is not marked as a prerelease. Dependency changes
need a PR there with a `pkgrel` bump. Our signed repository keeps Omaroll for
plain Arch and for channels Omarchy has not reached; it stays after `[omarchy]`
in `pacman.conf`, so Omarchy's package wins where both exist. Default
installation and MIME associations are separate upstream decisions.

## Validation and remaining coverage

CI covers the core, library UI and quick viewer suites, rendered video with
OpenGL, dark and light themes, and narrow windows. A Debug job with
AddressSanitizer and UndefinedBehaviorSanitizer runs the whole test suite and
gates pull requests. Release validation also checks package installation,
upgrade, reinstall and removal.

Headless checks do not establish physical audio, multiple-monitor behavior,
fractional scaling or Wayland presentation performance. Use the
[desktop acceptance checklist](../tests/README.md#desktop-acceptance) for that
coverage, with disposable files for operations that change media.

PDFs are read in the document viewer (Papers on Omarchy) since 1.21.0;
Omaroll lists, previews and searches them. From the same release Omaroll
presents itself as the library beside Omarchy's own apps: it no longer offers
to become the default for pictures and videos, Annotate uses Omasnap and the
full-size view uses Omaview where it is installed.
