# Changelog

## 1.21.1

Faster library indexing, scanning and review sets, and lower idle CPU use.
[Install or update](https://github.com/btsouth/omaroll#install-or-update).

### Changed

- Dates, camera and lens details for JPEG, WebP and TIFF photos, and creation
  dates and camera details for MP4, MOV, MKV and WebM videos, are now read
  directly in-process instead of starting `magick` or `ffprobe` for each batch.
  Unsupported or oversized containers still fall back to those tools.
- Library scanning walks directories directly without extra metadata lookups for
  hidden or unsupported files, and folder filtering and grid scrolling do less
  work per tile.
- Exact duplicate and similar-photo scans run across multiple worker threads,
  and duplicate scans compare a short prefix before hashing large files with the
  same size.
- Theme watching checks file timestamps before re-reading theme files and only
  updates changed watches, cutting idle wakeups.

### Fixed

- Fixed a main-thread CPU slowdown introduced in 1.21.0 where indexing a large
  library repeatedly recomputed file actions and pairing for hidden views.
- Cancelled video seek-preview decoders are stopped together and waited on
  cleanly when switching videos on a busy system.

## 1.21.0

### Added

- Text follows Omarchy's text size (`omarchy display text size`), live, as
  Omarchy's own apps do. Menus, pills, bars and rows grow with larger text. At
  the largest size in a very small window, some sheets get crowded.
- Set as background is offered for videos Omarchy plays as a live background
  (MP4, M4V, MOV, WebM, MKV and AVI), not only for pictures.

### Changed

- PDFs are read in your document viewer (Papers on Omarchy) instead of inside
  Omaroll. Enter, a double click or Space on a PDF in the library opens it
  there, and so does opening a PDF from the file manager. The library still
  lists, previews and searches PDFs.
- A PDF's preview is its pages, one under the next, to scroll or drag through,
  with an Open in Document Viewer button below them. The find, page and text
  selection controls that covered the bottom of the page are gone.
- Omaroll no longer offers to open PDFs from other apps, and
  `omaroll --set-default pdf` is refused. If Omaroll was your PDF app, it gives
  PDFs back once, to the app it replaced or to Papers.
- Omaroll is now the library beside Omarchy's own apps rather than a
  replacement for its viewer. Omarchy's own viewer keeps opening pictures and
  videos you double-click, and the empty library no longer offers Set as
  default viewer. `omaroll --set-default` and the switch in Settings stay for
  anyone who wants Omaroll's viewer there instead.
- Annotate opens the picture in Omasnap, Omarchy's editor since it replaced
  Tensaku, and saves the result as a new PNG. Tensaku is still used where it
  is the only one installed.
- View full size opens the picture in Omarchy's Media Viewer (Omaview, from
  Omarchy 4.6), or in imv where Omaview is not installed.
- Omaroll's Hyprland window rules drop the `default-opacity` tag Omarchy no
  longer has. They still keep Omaroll's windows fully opaque, now that the
  only thing fading every window is Omarchy's Glassy look.

### Fixed

- The Screenshots source follows where Omasnap saves:
  `OMASNAP_SCREENSHOT_DIR`, `OMARCHY_SCREENSHOT_DIR`, the `[output] directory`
  in `omasnap.conf`, or `~/Pictures/Screenshots`. A folder set only in
  Omasnap's settings was missed before.
- Text in pictures is read in the languages Omasnap uses:
  `OMASNAP_OCR_LANGS`, then `OMARCHY_OCR_LANGS`.
- Show in file manager selects the file in Folio, Omarchy's file manager,
  instead of only opening its folder.

## 1.20.1

Security, reliability and keyboard fixes.
[Install or update](https://github.com/btsouth/omaroll#install-or-update).

### Security

- A picture that is really a PostScript or PDF file is no longer handed to
  Ghostscript by ImageMagick while Omaroll reads its date or details.
- The single instance socket moved out of `/tmp` into your runtime folder,
  where only you can reach it, and a launch only hands its files to an
  Omaroll running as you.

### Changed

- Compare is now `U`. `K` was bound to both Move up and Compare, and only
  Compare ran; `K` now moves up.

### Fixed

- A picture saved by an editor that writes a new file over the old one, such
  as GIMP or Pinta, stays in its albums and tags.
- A file in an album that was moved and could not be read no longer lets a
  new file at its old path take its place.
- Permanent delete takes the picture's `.xmp` sidecar, linked ones included,
  and the prompt says so. A sidecar that could not be deleted is reported.
- Renaming a tag to a path such as `Animals/cat` beside a tag `animals` keeps
  the existing spelling instead of making a second parent.
- File keys such as `Shift+Del`, `V` and `Ctrl+H` no longer act on the grid
  while the sidebar has the keyboard.
- Opening Omaroll while it is quitting starts it, and the last backup is
  written before the new window takes over.
- A sidebar row asked for while the library was still updating is shown
  reliably.
- Restore last good backup, with only the copies kept before restores left,
  uses the newest one even when two were kept moments apart.

## 1.20.0

Albums, tags and dates in the sidebar, tags and albums edited where you look
at a file, Jump to date, and fixes from a full check on a real desktop.
[Install or update](https://github.com/btsouth/omaroll#install-or-update).

### Added

- A file's albums and tags show as chips under its caption in the preview and
  in the viewer's details. Delete or Backspace on a chip removes it; a chip
  from the file's own keywords has a file icon, and removing it hides it here
  without changing the file.
- A tag field under the chips: `Alt+T` reaches it, suggestions match the start
  of any word ignoring case and accents, Tab takes a suggestion, Enter adds it
  or creates a new tag, and a comma adds one and keeps typing.
- Organize opens with a filter and a check for every album and tag, showing
  whether all, some or none of the selection holds it. Space or a click adds
  or removes the whole selection, and a name that matches nothing can be
  created as an album or a tag.
- Ctrl+Z undoes adding, removing, creating, renaming and deleting albums and
  tags, saved views included, one step per action. The viewer's details have
  their own status line with Undo.
- Settings has a switch for reading keywords and ratings from files.
- `Ctrl+Shift+O` opens a file with the desktop's file chooser, from the
  library, the preview or the viewer.
- The `F9` sidebar lists albums with a cover, tags as an indented tree with a
  file icon on keywords that come only from files, and dates by year and
  month, above the folders. A row filters like Browse, choosing it again
  clears it, and each section collapses with its framed header, remembered
  between runs. The arrow keys walk the rows and into the folder tree, and the
  Menu key renames or deletes an album or tag.
- In a date sort the date pill is a Jump to date button listing the view's
  years and months with counts: Enter scrolls to one, Shift+Enter shows only
  it. The scrollbar marks where each year starts and names the month at the
  thumb while it is hovered or dragged.
- `Alt+T` in the library opens Organize for the selection or the current file
  with its filter ready.

### Changed

- A refused album or tag name says why, naming the album or tag already
  called that.
- A picture opened from the file manager appears at once instead of fading in.
  Later pictures still fade in when they had to be read.
- A video opened from the file manager starts opening its file before the
  window appears, so its first frame shows sooner.
- Shortcut help starts with Navigation and reads down each column in order.
  Keys that do the same thing share one row, so "Previous / next file" is
  listed once, and the viewer's flips and saved copy sit under View.
- In the library preview, `M` and `0` are listed only for the kind of file
  on screen: Mute for a video, Add background and Fit for a picture. `9` and
  `0` no longer change a video preview's volume; `↑` and `↓` do, as in the
  viewer.
- Deleting a tag that has tags nested under it asks first, and then says how
  many went with it, as in "Deleted tag Travel and 2 nested tags".
- A RAW+JPEG pair shown as one tile now counts once and is dated by the
  file the tile shows, usually the RAW, in date filters, saved views, Browse
  and Jump to date. When the two files' dates differed, the JPEG used to be
  counted and filtered by its own date as well.

### Fixed

- An album or tag change that could not be saved, such as with a read-only
  settings folder, no longer stays on screen to be written later; and once
  the folder is writable again, saving works without a restart.
- New tags made from the name sheet keep up to 80 characters, as elsewhere.
- A notice in the library preview keeps its words while it fades out,
  instead of shrinking to an empty box.
- The video bar's seek and volume read as sliders to screen readers, with
  the time or the percentage, and take the arrow keys once reached with
  `Tab`. The speed button says the speed.
- Confirmation prompts, such as Move to Trash, are read as a dialog with
  their question and detail, and open with the confirm button focused. `Tab`
  stays on their two buttons.
- Notices such as "Moved to Trash" are read out as they appear, and their
  Undo is a full-height button that `Tab` reaches in the viewer.
- Closing a prompt or sheet gives the keyboard back to the button that
  opened it, in the viewer and the library. A held `Enter` or `Space`
  presses a button once and never answers the prompt it opens; only a fresh
  press does.
- Settings switches and buttons are named as their rows are titled, so a
  screen reader says "Show hidden media" rather than "Hidden items".
- Resume and Start over in the viewer play the video from the chosen spot
  instead of leaving it paused until Space.
- Switching the audio track or subtitles in the first moments of a video no
  longer holds the picture for over half a second while the sound carries on.
- The viewer's resume prompt takes the keyboard as it appears: `Enter` or
  `Space` presses Resume, `Tab` moves to Start over, and `Escape` puts it
  away with the video paused. `Enter` no longer closes the viewer and opens
  the library instead, and a freshly opened viewer answers `Enter` too.
  The prompt and both its buttons are solid, so they read over any frame,
  and the preview uses the same words, "Resume from 0:35" and "Start
  over".
- `Escape` in the preview's All actions menu hands focus to its button, so
  the next `Tab` moves on instead of opening the menu again. The menu lists
  File once, with Copy path and Copy file name in it, and is as tall as its
  rows when the window has room.
- Shortcut help keeps its title and filter field still while you type.
- The viewer's details lead with the date a picture was taken, in the same
  long form the preview uses, with the modified time among the details, and
  wrap long track lines instead of cutting them off. Its menus are dark like
  the rest of the viewer's controls in a light theme.
- In a viewer submenu that opens to the left, `Left` opens it and `Right`
  closes it.
- A focused settings switch shows a clear ring, also when it is on.
- The preview's Fullscreen button lines up with the video bar, with one
  outline.
- The PDF find and page fields keep their hints clear of the edges.
- Corrections uses the rotate icons in a narrow window.
- Compare says Fit while the pictures fit their cells, not 100%.
- Switching subtitles off clears the cue on screen at once, in the viewer
  and the preview.
- The "Text results may be incomplete" note no longer covers the preview's
  zoom bar; it shows with the grid only.
- The preview's shortcut help lists Previous / next file as one row, as the
  viewer's does.
- The file name shown for the keyboard's current tile stays inside the tile
  instead of covering the day header and the tiles around it.
- The grid's scroll thumb matches the view as soon as a search is cleared.
- On a narrow tile a star rating shortens to "★4" before the file size gives
  way, so copies in a duplicate set can still be told apart.
- The empty library's buttons line up when they wrap onto two rows.

## 1.19.1

Fixes for menus, tooltips, the PDF preview and video details, found on a real
desktop and by opening every menu and sheet after 1.19.0.
[Install or update](https://github.com/btsouth/omaroll#install-or-update).

### Fixed

- View > Sort in the viewer's menu opens beside View, on the side away from
  the menu it came from, instead of on top of it.
- The PDF preview's find and page controls sit on a solid themed panel that
  reads in light and dark themes, and Find marks the matching words on the
  page.
- Video details list every audio track and the embedded subtitles, named as
  the player names them.
- Tooltips draw a button's key as a key, so "Videos" with its `5` no longer
  reads as five videos.
- The sort menu, and the kind menu in narrow windows, no longer draw a tick
  over the current choice's label.
- Albums and tags from the header's Actions menu opens under the button
  instead of in the window's top left corner.
- Browse keeps its Folders, Albums, Dates, Tags and Smart tabs in view in a
  small window, and says when a section has nothing in it yet. A day's item
  count lines up under its name.
- Menus are solid in every theme, the arrow keys show which row they are on
  in every menu, and the folder sidebar's menu looks like the others. The
  Albums and tags menu no longer leaves a gap before "+ New tag".
- A video's audio track button names the track in use, instead of Audio 0,
  and follows a switch. Its Fullscreen button matches the dark transport in
  the light theme.
- The Folders button shows whether the sidebar is on screen, and in a window
  too narrow for it says so rather than changing the setting unseen.
- Long tooltips wrap instead of running across the window, and the search
  tip keeps its examples, such as `-word`, whole on one line.
- The Trash question for a selection, and in the quick viewer, says when
  .xmp sidecars go to the Trash too.
- The pinned folders strip sits on the library's margin and shows a scroll
  bar only when the pins overflow.
- The Straighten slider and the compare details bar are drawn like the rest
  of the app, and the rename and new album sheets fit their content.
- A viewer submenu row's arrow points the way the submenu opens.

## 1.19.0

A redesigned library and viewer, with date sections, file-manager selection,
richer search, and sort, rename, move and copy in the viewer. Omaroll now
reads tags and ratings from other photo tools, undoes Trash and backs up your
albums, tags and ratings every day.

### Added

- Keywords, star ratings and descriptions other photo tools keep in a file's
  XMP or IPTC data, or in a darktable, Lightroom or digiKam `.xmp` sidecar,
  show as tags, stars and captions in Browse, search and the viewer.
  Hierarchical keywords nest, darktable's own tags are left out, and local
  edits win. Removing a keyword or clearing a rating is kept in Omaroll's
  settings and backups; files and sidecars are never written. Renaming a file
  or moving it to Trash takes its sidecar along, and undo brings both back.
- Sort in the viewer's View menu: name, date taken, date modified or size, and
  Reverse order, remembered across launches. Stepping and the filmstrip follow
  it and the open file stays open. A selection of files keeps its own order.
- Rename (`N`), Move to folder and Copy to folder in the viewer. A file never
  replaces one already in the folder; it arrives as "name (2)". After a move
  the next file is shown, and favourites, ratings, albums and tags go with it.
- `,` and `.` step a paused GIF or animated WebP frame by frame.
- The viewer's details show where a photo or video was taken when the file
  says, with Copy location for the decimal coordinates. Nothing is looked up
  online.
- A checkerboard in the theme's colours behind transparent pictures in the
  viewer, as in the library preview, with a setting for both.
- **Move to Trash without asking** in Settings, off by default. Delete then
  moves to Trash at once in the library and the viewer, and Undo still works.
  Holding Delete moves one file, not one per key repeat.
- The empty library offers Omaroll's Hyprland window rules once, with Install
  and Not now, and `--set-default` names the command until they are installed
  or turned down. Without them a stock Omarchy tiles and dims the viewer.
- Copying a WebP, HEIC, AVIF, JPEG XL, GIF or other picture Qt reads offers a
  PNG beside the file reference, the first frame for an animation, so it pastes
  as a picture into chat apps and editors and shows up in clipboard history.
  A terminal still gets the file's URI as text.
- Diagnostics report VA-API: the installed drivers, or why there are none.
- Diagnostics name the Hyprland config in use while Hyprland runs.
- Searchable shortcut help in the viewer, library and preview, with grouped key caps.
- About in Settings with version links and privacy-safe Copy diagnostics.
- Themed tooltips and library footer hints that fit whole labels.
- `omaroll --set-default` makes Omaroll the default for pictures and videos,
  and `--unset-default` puts back the apps it replaced. Add `pdf` for PDFs.
- `--start` opens a video at a given time, so a file manager's preview can
  hand over its position.
- Undo for Trash in the viewer and the library: an Undo button on the notice
  and `Ctrl+Z`, which share one history with mark changes, so `Ctrl+Z` takes
  back whatever happened last. A batch or duplicate cleanup is one step, and a
  restored file goes back to its place in the viewer. Undo restores only the
  file that was trashed and never overwrites a file that took its name.
- Video details show HDR10, HLG and Dolby Vision.
- Open in mpv continues from the current position.
- Optional background text indexing in Settings: once the library scan settles,
  picture text is read two to four at a time at low priority, only on mains
  power, with a screenshots-only option and a "Text indexed N of M" status.
  Search results say when some pictures' text has not been read yet.
- Date sorts show a header for each day, or each month where days are thin or
  tiles are small, with its count and a Select control. Tiles in a month's
  section show their date beside the time.
- Selection works like a file manager: Shift+click and Shift with the arrows,
  Home, End, Page Up or Page Down extend from the last picked tile, Ctrl+click
  adds or removes one, and dragging from empty space draws a band that selects
  what it touches (Ctrl+drag adds). Page Up and Page Down move through the grid,
  and Shift+X selects the current tile's day.
- Similar pictures show one section per set, and a Match setting chooses
  Strict, Normal or Loose.
- Compare shows each picture's dimensions, file size, date and folder, marks
  the largest, and can keep one and move the others to Trash as one Undo step.
- The empty library offers Add folder, Open file, Try the demo library and,
  when Omaroll isn't the default for pictures, Set as default viewer.
- **Set as default** and **Restore previous apps** in Settings, saying what
  changed.
- A picture that can't be shown names the cause (not a picture, unsupported
  format, damaged, cut off, too large) and offers Open with, Show in folder and
  Move to Trash. A JPEG or PNG that ends early gets a "cut off" note, and broken
  files are marked in the filmstrip.
- `omaroll --diagnostics` prints the same report as Copy diagnostics without
  opening a window. Both now include the Omarchy and Hyprland versions, the
  graphics card and driver, and which optional image formats (HEIF, AVIF,
  JPEG XL and others) have a plugin.
- About in Settings lists missing optional tools, and OCR language data
  tesseract lacks, with the feature each one enables and its `pacman -S`
  command. Changelog opens this version's release
  notes, and Report an issue opens the new issue form.
- `omaroll --install-window-rules` adds Omaroll's Hyprland rules (full opacity
  and a floating viewer) to `~/.config/hypr`, and `--remove-window-rules` takes
  them out. Settings has the same switch.
- A man page, `man omaroll`, with examples.
- The demo library has a resized copy and a short burst, so Similar pictures,
  Compare and their renders show real sets.
- A quick start at the top of the README and the homepage, with current light
  and dark screenshots of the quick viewer and the library. The full shortcut,
  action and search references moved to `docs/`.
- `Tab` and `Shift+Tab` move through the viewer's controls with a focus ring,
  and the viewer's shortcuts keep working on a focused control. Filmstrip
  tiles have names, tooltips and keyboard use.
- Automatic backups of your albums, tags, ratings and other organization, kept
  in `~/.local/share/omaroll/backups` (the last 7 days and 4 weeks, plus a
  copy before every restore). If the settings file is damaged, Settings offers
  Restore last good backup. It asks first, says which day it restored, keeps
  the damaged file beside it and saves whatever organization it still held.
- Search also matches tags, album names, folders, cameras, lenses and PDF
  text, and ignores accents, so "cafe" finds "café" and "lodz" finds "Łódź".
  PDF text is read in the background from the first 50 pages and cached,
  pausing on battery, and most of a large PDF library's text waits in that
  cache rather than in memory.
- Search fields: `tag:`, `album:`, `in:`, `camera:`, `lens:`, `type:`,
  `before:` and `after:`, plus quoted phrases and `-word` to leave matches out.
  Typing a field suggests values from the library, and the help sheet lists
  the syntax.
- Browse choices combine, so a folder, date and camera narrow together. Each
  active one shows as a chip with its own clear button, and saved views keep
  the search and the album too. Older versions open those views with their
  plain words only. Deleting an album or tag also deletes the saved views that
  open it.
- Flip horizontally and vertically in the viewer (`Shift+H`, `Shift+V`, the
  toolbar and the menu), view only like rotate, and reset on the next file.
- Save rotated copy in the viewer (`Ctrl+S`) once the view is turned or
  flipped: a copy beside the original that opens next to it. JPEGs are turned
  losslessly with jpegtran where the size allows; otherwise the notice says the
  copy was re-encoded. A copy keeps the original's permissions.
- Corrected JPEG copies keep their EXIF, XMP and IPTC metadata, with the
  orientation tag set to upright, instead of dropping it. A phone photo with an
  orientation tag is now turned losslessly too.
- Drag the shown file out of the viewer by its name or with `Ctrl`+drag; a
  plain drag still pans.
- Drop files on the viewer to open them there, or on the library to open them
  in the viewer. Folders dropped on the library are offered as library folders;
  folders dropped on the viewer open in the library.
- Hovering the seek bar in the viewer and the library preview shows the time
  and, above it, the nearest of up to 100 sampled keyframes, and the preview
  follows a drag. Keyframes are decoded once in the background at low priority
  and cached, so a video opened again has previews at once.
- A copied JPEG of up to 24 megapixels is offered as PNG as well as itself,
  so it appears in Omarchy's clipboard history. The PNG is made only when
  something asks for it, outside the app. Larger photos, and compositors
  without ext-data-control, get JPEG only, which the history skips.
- A playing video shows a poster frame as its cover art in the shell's player
  controls and other MPRIS clients.
- **Open Library** on Omaroll's launcher entry.
- `Ctrl+Up` and `Ctrl+Down` in the library jump to the previous or next day
  or month section.
- **Find similar pictures** in a picture's menu, in the grid, the preview and
  the viewer, opens the similar review on that picture's whole set, or says
  nothing similar was found. The kind, favourites, rating, folder, search and
  other choices are set aside meanwhile and come back when you leave the
  review with its chip, `Esc` or the mouse's Back button.
- A search that finds nothing offers **Did you mean** with a close word from
  the library's names, folders, tags, albums, cameras, captions and text, so
  `invoce` offers `invoice`. It tries again as more text is read, and offers
  nothing from hidden files unless they are shown.
- PDF tiles carry a PDF badge.

### Changed

- Exact duplicates are reviewed in sections, one per set, with Compare, and
  review tiles show the end of their path, folders and name, so identical
  copies can be told apart.
- At Normal, the first and last frames of a burst join its similar set as
  looser members, marked "Looser match": a picture left on its own joins a
  set when it matches one picture of it and is within Loose of every picture
  in it. Strict and Loose sets are as before.
- While picture or PDF text is still being read, an empty search says so
  instead of showing a blank grid, and the empty search state names
  everything search looks at, how many pictures are still unread and links
  to the text settings. So does the incomplete text notice, from the
  keyboard too. A search of fields alone, such as `type:video`, does not wait
  on text.
- A text match far into a picture's or PDF's text is shown with the matching
  word in the middle of the tile's line instead of cut off at the end.

- Rounded themes round the thumbnails too: the picture and its caption fade
  are clipped to the tile's corners instead of poking out past the ring.
- Browse groups its choices under Views, Recent, Rated at least and Sources,
  and Folders, Albums, Dates, Tags and Smart are one segmented control like the
  kinds in the header.
- Compare uses the same dark icon toolbar as the viewer and the preview.
- No text is smaller than 11 px.
- The viewer's details are dark over the picture in light themes, like the
  toolbar, and show the file's folder once instead of the path and then the
  folder again.
- In light themes the viewer's surround is dark behind a picture or video,
  matching its toolbar and scrims, instead of a pale letterbox. An empty or
  failed stage keeps the theme's colours.
- The preview's Previous and Next arrows are dark over the picture like the
  viewer's, and screen readers hear "Previous" and "Next" instead of arrows.
- The header's Folders toggle is framed like Help and Settings and fills while
  the sidebar shows.
- Library footer hints follow the selection: keys for the highlighted tile
  without one, and favourite, Trash, clear and copy with one.
- Unchecked tile checkboxes are an outline with a dark halo, so they read as
  empty over light and dark pictures.
- Help lists Shift+Home/End and Shift+Page Up/Down as two rows, so their keys
  fit on one line.
- `--unset-default` ends with how many other types keep their system default,
  instead of saying they "still open with Omaroll".
- The homepage is published with each release instead of from main, so its
  commands work with the version you can install.
- The `--set-default` restore record moved from `~/.config/Omaroll` to
  `~/.config/omaroll`, beside the settings. An existing one moves on the next run.
- A video opened from a file manager starts its decoder sooner: the GPU
  driver and the video backend load while the window does, so the first frame
  arrives about 20 ms earlier on NVIDIA.
- The first look at a big folder fills its tiles sooner, with up to eight
  thumbnails made at once instead of four: a fresh 10,000-file grid took
  0.87 s instead of 1.03 s.
- [Current performance numbers](docs/performance/README.md), against mpv and
  imv, and CI budgets for startup stages, playback page faults and the window
  thread while indexing.
- Settings is grouped into titled sections (Library, Viewer, Video, Search
  and text, Albums and backups, Integration, About) with a side index on wide
  windows, real switches for on/off choices and larger supporting text. The
  sheet grows with a big window and fades where the list continues.
- The viewer menu has View, Share and Edit submenus. Every menu stays inside
  the window, scrolls with the wheel and follows the arrow keys when it is
  taller than a short window.
- The library preview uses the viewer's icon toolbar, with rotate left and
  right and its zoom level, instead of text buttons. Its 1:1 button becomes
  Fit once zoomed, and Fit, like `0`, also undoes turns and flips. The
  resize grip sits inside the corner.
- Long paths in the viewer's details are shortened in the middle, with the
  whole path in a tooltip.
- Save copy keeps its place on the viewer toolbar, greyed until the picture
  is turned or flipped, so no button moves as it comes and goes.
- Controls over pictures and videos stay dark in every theme, like mpv's: the
  viewer's top scrim, toolbar, video bar, filmstrip, seek preview and notices,
  and the preview's video bar. Only the accent follows the theme, lifted until
  it reads, and the time, track and icons meet WCAG AA contrast.
- The library header keeps one main row: the title and count, the search field
  and the buttons. Kinds are a segmented control with full names, or a menu in
  a narrow window. With a selection, the bulk actions that fit are measured
  and the rest stay in Actions, so nothing runs into the title at half width.
  The gear and favourites star are line icons, Pin folder sits beside the
  folder chip, and an empty library shows no filter row.
- Shortcut help lists one shortcut per row with its keys on the right, one cap
  per key, and arrow sets as Shift + Arrows. The sheet is as big as its list,
  fits a 1280x720 viewer, shrinks when filtered and fades where it scrolls.
  RAW editor shortcuts are under Actions.
- Tile captions use a short gradient instead of a dark strip. Tiles inside a
  day's section show only the time, and a picture on a light theme's pale
  surround gets a faint edge.
- Reading dates and cameras for a new library no longer slows the window.
  Two to four probes run at once at low priority, their output is parsed off
  the window thread, and "Reading media details" updates about once a second.
  A first index of 50,000 files takes about a minute instead of four, and
  scrolling stays smooth while it runs. A probe for files that left the
  library stops at once.

### Fixed

- A mass untag or album delete by mistake no longer leaves only the smaller
  state in the backups, also when it happens in a session left open past
  midnight. When a backup would shrink that far, the day's fullest state is
  kept beside it as `before-change-<date>.json`, and the state just before
  the latest drop as `before-change-<date>-latest.json` when that differs.
  Restore last good backup falls back to them, and the Restore picker lists
  them, since it now opens in the backups folder.
- `--set-default` and `--unset-default` say when `mimeapps.list` is not
  valid UTF-8 or starts with a byte-order mark, and leave it unchanged.
- A review set that another filter leaves with one picture, such as a folder
  holding one of two copies, is left out instead of showing "Similar set 2 ·
  1 item" with a Compare button that has nothing to compare.
- The viewer's filmstrip keeps the open file in view and in the middle. In a
  folder of more than about ten files it used to show the wrong stretch of it.
- Pictures enlarged past 200% are drawn with sharp pixels even when fitted, so
  a small picture no longer looks blurred.

- A picture whose contents are another format than its name (a 24-byte TIM
  file named `.png`, `.jpg` or `.tga`) no longer crashes Omaroll at every
  launch. Images are only read by the decoder for their name, or for their
  contents when that is a format Omaroll lists, never by plugins Omaroll
  doesn't use. The viewer says "This file isn't what its name says".
- If a picture still crashes Omaroll while it is being read, the next launch
  skips it for thumbnails, indexing and the viewer until the file changes, and
  the library says once which file it was, with Show in folder.
- Diagnostics without pacman's database, as in a container, ask `hyprctl` for
  the Hyprland version and say "unknown" when nothing can tell, instead of
  "not installed" and the Omarchy version file's guess.
- A file opened through a running Omaroll brings its window to the front: the
  launcher's activation token is passed along with the request.
- An invalid `--start` time is shown as a desktop notice too, not only on stderr.
- The clipboard helper reaps each paste writer as it finishes instead of
  leaving a zombie until the next paste.
- A video that won't open no longer shows the previous video's last frame
  under its error, and the dark band behind the file name is only drawn over a
  picture, not over an empty stage. The same goes for the library preview.
- A video file with no stream FFmpeg can read, or one that plays to its end,
  or stalls for ten seconds, without a picture, now fails with the diagnosis
  instead of pretending to play. The player stops, stays stopped when asked to
  play, and MPRIS says Stopped. Video that starts late after its sound is
  still waited for.
- RGB video with a padding byte (`bgr0`, `rgb0`, FFV1's default for RGB)
  played see-through, which looked white or washed out on the desktop.
- The error for a text file named like a video reads "not an MPEG-4 video" and
  no longer offers Open in mpv. The greyed save button says "Rotate or flip to
  save a copy" instead of "Save flipped copy".
- The seek-bar preview marks a keyframe from another second with its own time,
  so the picture isn't taken for the hovered time.
- Copies of older photos no longer sort by the day they were copied while
  showing their camera date. When camera dates arrive after the scan, the
  library re-sorts by them, and a view at its top stays on the newest section
  instead of opening scrolled past it.
- Screen readers no longer hear day sections hidden under a month header, or
  tiles and buttons from rows that are off screen. Date headers are headings
  named with the date and count.
- Restoring the automatic backup no longer loses the day's organization. Today's
  backup is taken again a few minutes after the last change, within 15 minutes
  during steady editing, and when Omaroll quits, instead of only at the day's
  first launch.
- A launch that finds the settings file damaged, or albums, tags and marks
  that look emptied or cut short next to the newest backup of the past week, offers
  Restore once. Keep as is keeps the fuller backup as a before-restore copy.
  Until it is answered, the backup is not overwritten.
- A video that won't open says why, like a picture: no decoder for its codec,
  cut off, damaged or not a video, with Open in mpv, Open with, Show in folder
  and Trash. The seek bar hides and the arrow keys step to the next file.
- `--unset-default` puts `mimeapps.list` back exactly as it was before
  `--set-default`, including a section or file xdg-mime had to create and a
  missing final newline. Repeated cycles used to leave blank lines behind and
  move restored lines to the end of the section. Omaroll is still taken out
  of the lists there, Added Associations included; Removed Associations
  entries stay.
- Typing a search while the library showed "Nothing matches" could apply the
  half-typed search early and trip a binding loop on slower machines.
- The empty library named Super + Shift + S for screenshots. It now names the
  key from your Hyprland bindings, Print Screen by default.
- `--set-default` prints one line and the command that undoes it instead of a
  line per type; `--verbose` still lists them.
- 4K video playback uses about half the CPU it did with hardware decoding:
  41% instead of 74% of a core for 10-bit HEVC at 60 fps, and 22% instead of
  37% for H.264. Frame buffers were mapped and unmapped on every frame.
- Opening a folder no longer flashes "No media yet" before its files appear.
  The library says it is looking until the scan answers.
- `Ctrl+Q` quits again from the viewer and the library.
- Switching subtitles or the audio track just after a video opens no longer
  freezes the picture while the clock keeps running. A switch the moment it
  starts playing, which could stall picture and clock for about a second,
  now recovers within half a second.
- Pausing just after opening a video at a `--start` time, or straight after a
  seek, shows the frame at that time instead of the thumbnail or the old frame.
- Similar pictures no longer puts different screenshots of text, or different
  text documents, in one set. Each pair is checked on a finer thumbnail, text
  screenshots need a near-identical match and agreeing text, and a set only
  holds pictures that all match each other.
- Duplicate and similarity hashes are cached on disk, so relaunching no longer
  reads every file again.
- A search or filter that matches nothing in a populated folder now says
  "Nothing matches" with Clear search or Clear filters, instead of "No media
  in this folder".
- Screen readers get names for the viewer's menu items and the library search
  field, and skip menu separators.
- Opening several files where one isn't supported now opens the rest and names
  the skipped files, instead of opening nothing.
- Files with less common extensions for supported types, such as `.jfif`,
  open, and a `.ts` or `.ogg` file you open is checked for video by its content.
- The package now installs the EXR, JPEG XL and JPEG 2000 libraries it needs.
- The viewer's Trash prompt is bound to the file it was opened on. If that
  file is replaced, or a symlink is pointed elsewhere, while the prompt is up,
  Trash refuses instead of moving the new file.
- Embedded subtitles are drawn once, in the themed caption style, instead of
  twice on top of each other.
- Seeking to the exact start of a frame shows that frame, not the one before.
- Moving to the next video keeps a picture on screen instead of flashing an
  empty stage.
- A subtitle file with an absurdly large timestamp no longer overflows while
  it's read; that cue is skipped.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.18.0

Step through video a frame at a time, and zoom into very large JPEGs in the
library and compare view too.

### Added

- `,` and `.` pause a video and step one frame back or forward, in the viewer
  and the library's preview, as in mpv.

### Changed

- The library's preview and compare view zoom into very large JPEGs the way
  the viewer does, decoding only the part on screen. Compare opens very large
  pictures from copies the size of the screen instead of decoding each one
  whole, which for two 150-megapixel scans took more than a gigabyte.

### Fixed

- Audio and subtitle tracks are named by their language, such as "Track 2:
  French", instead of only a number.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.17.0

Videos start sooner, wide-gamut photos show their real colors, and very large
JPEGs zoom in without loading the whole picture.

### Changed

- Videos start playing about a tenth of a second sooner. The player no longer
  waits for the thumbnail to be drawn first.
- Zooming into a very large JPEG, such as a 150-megapixel scan, decodes only
  the part on screen. Full resolution needs a fraction of the memory it did,
  about 410 MiB instead of 1.5 GiB for such a scan at actual size, and pictures
  too long for the graphics card are now sharp when zoomed in too.

### Fixed

- Photos tagged with a wide-gamut color profile, such as Display P3 from
  phones or Adobe RGB from cameras, are shown in their real colors instead of
  looking washed out. The viewer, library, thumbnails and compare view all
  convert them; originals and saved copies keep their profile.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.16.1

Photos use less memory, and browsing a folder stays light.

### Changed

- Photos larger than the screen open from a sharp copy the size of the screen,
  and full resolution loads when you zoom in. Photos use less memory, open a
  little sooner and show less moiré when fitted. Both neighbouring photos are
  now preloaded instead of one.
- Memory from pictures you have moved past is returned to the system, so
  browsing a folder no longer keeps growing.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.16.0

Omaroll runs on ARM.

### Added

- Packages for aarch64 (ARM64) Omarchy and Arch Linux, built and tested the
  same way as the x86_64 package. The package repository installs the right
  one for your machine.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.15.3

Omaroll starts again on Omarchy's stable and rc channels.

### Fixed

- 1.15.2 was built against Qt 6.12 and failed to start with Qt 6.11, which
  Omarchy's stable and rc channels still ship ([#119](https://github.com/btsouth/omaroll/issues/119),
  reported by @dyedfox). Releases are now built against Omarchy's stable
  packages and refuse to publish a package that needs anything newer.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.15.2

Very large pictures open, and videos play again with Qt 6.12.

### Fixed

- Very large pictures open. A 150-megapixel scan used to fail with "Could not
  display this picture"; the viewer and library preview now show it from a copy
  the size of the screen and load full resolution when zoomed in. A picture that
  needs more memory than the limit says how much
  ([#115](https://github.com/btsouth/omaroll/issues/115), reported by
  @dyedfox).
- Corrections and Mattes say when a picture is too large to preview, instead of
  "Could not read this file".
- Videos play with Qt 6.12. Stepping to another video in the quick viewer could
  leave it stopped, and a playing video could stop by itself, because Qt 6.12
  stops the player whenever its file is set again.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.15.1

Tiled quick viewers can fill their tiles instead of showing empty bands.

### Added

- `Shift+W` or Fill window in the quick viewer menu crops a picture to cover
  the window, centred, so tiled viewers have no empty bands. It stays on while
  stepping through the folder; press it again to fit the whole picture.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.15.0

A second quick viewer opens straight into its tile without stalling the app,
large libraries show metadata and thumbnails sooner, and the library gains an
optional folder sidebar. The quick viewer adds looping, audio track and
subtitle timing controls, and file actions, restores and hand-offs are safer.

### Added

- An optional folder sidebar in the library, toggled with F9 or the Folders
  button. It shows pinned folders and a tree of library folders with counts,
  and its visibility and width are remembered.

- An optional Show filenames in grid setting keeps elided names on thumbnails,
  with the full name on hover or keyboard focus. It is off by default.
- Copy path and Copy file name in library menus and previews. `Ctrl+Shift+C`
  copies the opened entry's path as text, including symlinks.
- Resize the library preview by dragging its edges or corner. Its last size
  is remembered and fits within the current window.

- Loop videos in the quick viewer with the menu or Shift+L, cycle audio tracks
  with Shift+A, and adjust sidecar subtitle timing with Z and X.
- An optional Remember playback speed setting applies the last chosen quick
  viewer speed to newly opened videos. It is off by default.
- Copy paths and file names from the quick viewer and its details card.
- Fit pictures to the width or without enlarging, with a saved enlargement setting.
- Pan zoomed pictures with Shift+arrows and see viewer shortcuts with ? or F1.

### Changed

- A second quick viewer on Hyprland asks the compositor without blocking and
  maps directly into its tile. Closing a viewer never rearranges the others.
- Media metadata appears while indexing instead of at the end, and album and
  tag checks on large libraries are faster.
- Search waits for a short pause in typing; Enter, saved views and opening a
  result apply it at once.
- Thumbnails refresh when a file is replaced, even with its old modification
  time, and existing cached thumbnails are kept after the upgrade.
- OCR results are kept per language setting. Existing results carry over
  without running text recognition again.
- PDF rendering, text extraction and search have size and time limits and run
  off the main thread.

### Fixed

- Opening files from outside reliably reaches the running instance, with a
  clear error when it cannot, and simultaneous starts no longer race.
- Quick viewer Trash, slideshows and renames stay on the file being shown,
  including symlinks and files renamed by other apps.
- Video sound and media keys follow the active video across windows, and
  resume positions survive renames but not replacements.
- Library exports, corrections, renames and Trash act on the files chosen
  when the prompt opened and never replace an existing file.
- Restoring a backup validates it first and rolls back on failure. Save
  errors are shown, and albums and tags follow edited files.
- Clipboard actions report failure when the helper fails, and conversions
  stop cleanly when Omaroll quits.

- Wheel and pinch zoom in the library preview and Compare keep the point under
  the pointer fixed.

- Icon buttons support Tab, Enter and Space, and the library preview has an
  `Alt+C` caption shortcut and keyboard access to technical details.
- Library Undo reacts to the first mark. Failed Trash targets and other checked
  files stay selected after file actions.
- Grid filenames appear on hover or keyboard focus. Failed previews have a
  distinct message, long toolbar labels fit narrow windows, and Settings
  scrolls focused controls into view.
- Picture exports bake orientation and preserve color profiles. Background
  copies convert tagged pictures to sRGB, and batch JPEG turns use the same
  lossless path as single-picture corrections.
- Animated pictures clearly offer a still first-frame copy. Correction sheets
  ignore earlier jobs after reopening, keep crop presets consistent when
  rotating, and list failed batch files with a retry action.
- Taildrop reports send failures and completion without replacing failed starts
  with a sending message.

Thanks to @dyedfox for the folder sidebar, grid filenames, pointer zoom, copy
path and resizable preview requests, and to @ykrytsun-ait for also requesting
the last four.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.14.0

Photos and videos open faster, and videos work with media keys and the shell's
player controls. This release also brings the application chooser and more
navigation shortcuts to both viewers.

### Added

- Media keys and the desktop player panel control Omaroll videos through MPRIS,
  including play/pause and seeking. Next/previous controls are not offered.
- Additional video types sent by Omarchy's file associations open in Omaroll,
  including 3G2, ASF and OGM. Audio-only Ogg associations stay unchanged.
- `Shift+Delete` permanently deletes the current file or checked library files.
  Confirmation is on by default, with an explicit opt-out in Settings.
  Regular `Delete` still uses recoverable Trash.
- Open with offers the desktop application chooser for the current file,
  without changing MIME defaults. The menu and `Ctrl+O` work in both viewers
  and the library grid.
- Show in file manager selects the current file through the standard
  file-manager interface of the configured folder handler, falling back to
  opening its containing folder with `xdg-open` when selection is unavailable.
- Mouse back and forward buttons navigate files in both viewers.
- `1` toggles fit and actual size in both image viewers; from a custom zoom,
  it still goes to actual size first. `0` still fits.

### Changed

- Startup uses the desktop portal theme instead of loading GTK3.
- Opening a video shows its poster while the player starts. Linux playback
  avoids Qt's broad hardware-device scan, uses guarded CUDA/VAAPI discovery,
  and retains software fallback and explicit user overrides.

Thanks to @dyedfox for the viewer shortcuts, Open with, file-manager and
permanent-delete requests.

[Install or update](https://github.com/btsouth/omaroll#install-or-update).

## 1.13.0

### Added

- Camera raws open in the viewer and the library: Sony ARW, Canon CR2 and CR3,
  DNG, Nikon NEF, Fujifilm RAF, Olympus ORF, Panasonic RW2, Pentax PEF, Samsung
  SRW and the other formats LibRaw reads, through the kimageformats raw plugin
  when `libraw` is installed. Thumbnails and previews use the camera's embedded
  JPEG, turned upright, or a half-size decode when there is none, so stepping
  through a folder of raws is as quick as JPEGs. The viewer demosaics the raw
  itself only when that preview would be
  shown larger than it is. Dates, camera, lens and exposure come from the
  raw's own headers.
- Actions whose tool cannot open a raw (annotate, text and QR recognition,
  Pinta, imv, background, print and corrections) are not offered for one.
  Convert · resize still makes a JPEG or PNG beside it. Raws are never written.
- The Arch package depends on `libraw`, so raws open without extra setup.
- Camera RAW tiles show their format, and Develop opens an installed darktable,
  RawTherapee or ART. The viewer shortcut is `D`.
- The viewer can show a filmstrip of the folder above its controls. B or the
  menu turns it on, a click on a thumbnail opens that file, and the choice is
  kept.

- Matching RAW/JPEG files are grouped, with companion switching and format
  badges. Both originals and explicitly opened files remain accessible.
- Save a preferred RAW editor, choose one each time, or use a custom command.
- Pin folders for quick access.
- Open existing images in Omaframe for annotation and frames.
- Right-click files and selections for grouped actions, including native viewing,
  albums and tags, file copying, and printing supported selections.

### Changed

- New profiles use built-in viewing for Space. Upgrades keep their preferences.
- Make it postable is now Add background, available without Omaframe.
- QR copying appears only after detecting a code in the inspected image.
- Open containing folder uses your default file manager.

### Fixed

- Compare uses the captured image selection and appears only when usable.
  Preview actions exclude unrelated selections and unsupported batch operations.
- Menu shortcuts use captured targets. Slideshow menus hold their target until
  dismissed and resume correctly, including skipped videos.
- Background saving and copying report separate results. Retry copy reuses the
  saved image without recomposing or making another file.
- Image copying and print submission wait for the helper result before reporting
  success. Failed actions show an error.
- Editing a custom command selects it. Canceling or failing to launch keeps the
  saved command. Shell command strings are refused; wrapper
  scripts can receive the path as a separate argument.

## 1.12.0

### Changed

- Installation instructions use the signed package repository so Omaroll can
  update with the rest of the system. Manual release downloads remain available.

### Fixed

- QR detection stops safely when its media library or the application closes.
- Gallery thumbnails wait for valid dimensions and hide a previous file's
  retained pixels while a replacement loads. Viewport checks account for
  files inserted or removed above a scrolled grid.
- Installed documentation links resolve to the repository and packaged license.
  Arch dependencies explicitly include FFmpeg for frame saving and probing.
- The viewer bounds neighboring photo preloads while keeping originals at full
  resolution. Canceled thumbnails stop obsolete helper work, and queued
  requests finish during shutdown.
- Gallery photo and document details avoid an unused video-poster decode.
  Gallery and viewer video posters apply display scaling once.
- The gallery restores keyboard navigation after empty search results and
  keeps the search field in sync with saved views and files opened from outside.
- Browse keeps search and folder choices visible in small windows with many
  source folders. Folder-only shuffle stays in the opened file's folder.
- The viewer reloads files saved in place, preserves zoom and rotation when
  other files arrive, and uses the same identity for symlinks as the library.
- Video scrubbing and Home/End override saved resume positions. Shuffled
  slideshows reliably find pictures when videos are excluded.
- Organization survives disconnected folders. Backups retain the identities
  needed to recover marks after files move, and rename recovery preserves
  unrelated ratings and captions.
- Repeated conversion requests share one output check. A helper failure after
  writing media keeps the nonempty output beside the original for review.
- Reused filesystem identities no longer transfer marks to unrelated files.
  Recovery checks reuse versioned fingerprints, and legacy backups remain
  importable when content fingerprints are unavailable.
- Failed removal of invalid conversion outputs reports an error instead of
  treating the file as a completed conversion.

## 1.11.0

### Added

- Portrait crop presets: 3:4, 2:3 and 9:16 sit beside their landscape
  partners in Crop, rotate, resize. A held landscape ratio could not be turned
  upright, so a portrait, a poster or a phone-screen crop had to be drawn by
  hand. Thanks to @diogochaves ([#51](https://github.com/btsouth/omaroll/pull/51)).

### Changed

- The Crop, rotate, resize controls are grouped into labelled Crop, Rotate and
  Resize rows instead of one strip that wrapped wherever it ran out of room.
  On a wide sheet the output size ends the Crop row and Reset, Cancel, Copy
  region and Save a copy end the Resize row; a narrow one gives them a line of
  their own. The smallest window drops the row labels and packs the groups onto
  shared lines with a rule between them, so the preview keeps its height. Full
  frame is gone: it did exactly what Free does. Thanks to @diogochaves
  ([#51](https://github.com/btsouth/omaroll/pull/51)).

### Fixed

- The Sub − and Sub + timing buttons for a sidecar subtitle sat on the video
  clock. The clock now stands to their left, and they leave with the CC button
  on a narrow window, or before they would squeeze the scrub bar below its
  minimum. Their offset label sits to their left, so a click no longer moves
  or hides them. Thanks to @diogochaves ([#50](https://github.com/btsouth/omaroll/pull/50)).

## 1.10.0

### Added

- Each picture or video opened from outside gets its own viewer, so several
  can be open at once. Opening a file that is already up brings its viewer
  forward. On Hyprland, a second viewer on a workspace tiles with the ones
  there instead of floating on top of them.
- With several videos open, only the viewer used last is heard. The others
  keep playing muted, and the saved mute setting is unchanged.

### Fixed

- Images and videos without filename extensions open using bounded content
  detection. Folder navigation, library previews, animations and thumbnails
  use the same detected format; unrelated files remain excluded.

## 1.9.1

### Changed

- Gallery previews give the picture more room, with a compact filename header
  and an inspector available on demand. Ratings, captions and primary actions
  stay easy to reach; technical details expand when needed, and secondary
  actions live in an overflow menu.
- Video controls keep a useful seek target with the inspector open in a narrow
  window. The slideshow button appears for pictures and active slideshows,
  leaving ordinary video playback with its own controls.
- The README demo and preview screenshot show the polished gallery.

### Fixed

- Resume and Restart choices sit below the video and wrap when space is tight.
  A saved position holds playback until a choice is made; starting playback,
  seeking or a slideshow dismisses the offer.
- Caption edits are saved before navigation, and nested actions return keyboard
  focus to the preview.

## 1.9.0

### Added

- A quick viewer. A picture or video opened from the file manager fills a
  window of its own, with the name, the other files and a menu that fade in
  when the pointer moves. The arrow keys step through the folder in name
  order, the next picture is decoded ahead, the wheel and a pinch zoom
  smoothly around the pointer, and a zoomed picture moves with a drag. Pictures get one bar of the usual controls (zoom, actual
  size, previous, slideshow, next, rotate and delete) and videos a thin bar of
  their own. The window opens at most of the screen's size, the same for
  every file, and each picture is fitted inside it, a small one scaled up. Nothing is scanned to open a file; Enter hands it
  to the library. Folders, PDFs and a plain launch
  still open the library, and so does `--library` with any file.
- The viewer's window can float centred like imv and mpv; the rule ships in
  `/usr/share/omaroll/hypr/omaroll.lua`.
- Select text in a PDF. Drag across a page to pick the words under the pointer,
  see each selected line highlighted, then copy those words with Copy
  selection or Ctrl+C. The words come from the same Poppler tool the document
  search uses, so nothing new is installed and the file is never changed.
- The demo library now carries a two-page document, so the page list, the find
  row and the page controls are rendered and reviewed like every other view.

### Changed

- Opening a picture or video from outside no longer starts the library. The
  library's services are built the first time it is asked for, in the same
  process, so marks set in either window show in both.
- Secondary text now takes its colour from the theme's own muted colour, which
  the theme backend already picks for at least 3:1 contrast, rather than from a
  fixed alpha. The status line, section labels, placeholders, empty rating stars
  and the action shortcuts were drawn at 0.28 to 0.42 alpha, which measured
  about 1.7:1 on a light theme and read as blank.
- PDF pages are drawn with a hairline edge. White paper on a light theme had
  nothing to separate it from the stage behind it.
- On a narrow window the document rows keep the page, its navigation, the fit
  choice and text selection: the page turns become arrows, the search box
  narrows, and the pills that need more room or repeat the action list (match
  stepping, Copy page text, the page number box, Copy selection) wait until the
  window is wider. Ctrl+C still copies a selection.

### Fixed

- A video with one audio track and no subtitles showed "Audio 1" and "CC"
  drawn over the clock in the preview's controls. Those pills now hide when
  there is nothing to switch, rather than only shrinking to no width.
- The mouse wheel did not zoom a picture in the preview when Qt on Wayland
  reported the wheel as a touchpad. Wheel notches now zoom whatever the device
  is called, and a two-finger touchpad swipe pans a zoomed picture.
- The continuous PDF view collapsed each page to a sliver as soon as the page
  rendered, and a fitted page was stretched to the aspect of the stage box it
  was requested in. Both read the size asked of the renderer instead of the
  page's own size.
- The document control rows overlapped each other and ran under the details
  panel on a narrow window; they now measure their labels in the theme font and
  shrink before they collide.

## 1.8.0

### Added

- Lossless rotate and flip. A JPEG rotated or flipped with no crop or resize is
  written without recompressing the pixels (through jpegtran where available),
  so a turn no longer costs quality; every other correction recompresses as
  before. An image with an EXIF orientation tag still takes the recompressing
  path, which bakes the tag in.
- Crop aspect presets. The correction editor holds the crop to Free, Original,
  1:1, 4:3, 3:2 or 16:9 while the frame is dragged, snapping to the largest
  centred rectangle of that ratio when the preset is chosen.
- Straighten. A fine ±15° level control in the correction editor, scaled to
  fill the frame so no empty corners show, applied before the crop.
- Correct a selection. Rotate, flip or resize several selected pictures at
  once (B), each written as its own copy with the existing collision handling.
- PDF continuous scroll. Pages scroll at the window width by default, with a
  Fit page mode for reading a whole page with zoom and pan.
- Print. A Print action for pictures and PDFs hands the file to the system
  print path (CUPS), and is greyed out with an install hint when it is absent.
- Undo organization marks. Ctrl+Z steps back through favourites, hidden flags,
  ratings and captions, one action at a time.
- Subtitle timing. Sidecar subtitles can be nudged earlier or later by half a
  second to fix a track that is out of sync.
- Slideshow options. The slideshow interval is configurable (2 to 20 seconds)
  and a shuffle mode picks a random picture instead of the next in order.

## 1.7.0

### Added

- Crop, rotate, flip and resize a picture as a copy. The viewer's action list
  gains Crop, rotate, resize (Q): a live preview with a draggable crop frame,
  quarter turns and flips, and an optional output size. The original is never
  modified; the copy is written beside it as `<name>-edited.<ext>`, numbered on
  repeat. EXIF orientation is baked in, the ICC profile is kept, and collision
  or write failures leave the original untouched.
- Rename an album or a tag without losing its membership. Renaming a tag also
  renames every tag nested under it (Travel/Japan follows Travel). A name that
  clashes with an existing collection is refused.
- Compare pictures side by side with synchronized zoom and pan (K). It uses the
  checked selection, or the open picture's exact duplicates and then its
  visually similar set, and shows each file's name.
- Remember video playback. Volume and mute are kept across files and sessions,
  and a video reopened part-way through offers Resume or Start over instead of
  always starting from the beginning. Watching to the end clears the spot.
- External subtitles. A `.srt` or `.vtt` beside a video is offered alongside any
  embedded tracks, labelled by its language tag (movie.en.srt shows as
  English), and drawn over the video as playback reaches each cue.
- Find text in a PDF. The viewer's PDF controls gain a search box; each match
  is a page you can step through, with a count, and the page turns as you move
  between matches.
- Copy a PDF page's text to the clipboard, and jump straight to a page by
  typing its number in the PDF controls.

### Changed

- Favourites, hidden flags, ratings and captions now follow a file that was
  moved or renamed outside Omaroll, using the same inode or content-fingerprint
  recovery that albums and tags already had. A file that is genuinely gone
  still has its marks dropped, and an equal-sized unrelated file is not
  mistaken for it.
- Back up and restore the organization as a versioned JSON file: albums, tags,
  favourites, hidden files, ratings, captions and saved views. Export writes
  atomically; restore validates the whole file before changing anything, so a
  bad or truncated file leaves the current profile intact. Media files are
  never touched.
- Copy a selected region. In the crop editor, Copy region puts just the cropped
  area (after any rotation or flip) on the clipboard, without writing a file.

## 1.6.0

### Added

- Star ratings. Rate a file from the viewer or with Alt+1 to Alt+5, sort by
  Top rated, and narrow any view to a minimum rating from Browse. Saved views
  keep the choice.
- Captions. Add a short caption in the viewer; it shows on the tile and is
  searched with filenames and picture text.
- Nested tags. A tag named Travel/Japan sits under Travel in Browse, and
  choosing the parent shows everything beneath it.
- Browse a photo library by camera and lens. The metadata pass that reads
  capture dates now records the camera and lens too, and saved views keep
  the choice. Libraries without camera photos do not show the section.
- Tab and Shift+Tab step through the sections, wrapping at either end.

### Changed

- A video that plays to its end rewinds to its first frame and pauses there
  instead of leaving a blank stage.

## 1.5.0

### Added

- Open multiple selected files in order, including across folders and in an
  already-running window. Explicitly selected hidden files open without
  scanning their surrounding folders.
- Opt-in startup readiness tracing and a reproducible startup benchmark.

### Changed

- Video setup is deferred until a video is opened, reducing startup work for
  images and the library.
- Numbered filenames sort naturally, so image2 appears before image10.
- Copying extracted text is confirmed visually and through accessibility
  announcements.
- Real video rendering checks run under Mesa OpenGL in CI and release
  validation, and automated playback stays off physical audio devices,
  including native PipeWire.

### Fixed

- Thumbnail, PDF and matte image responses no longer risk a crash when a
  request is cancelled or finishes during fast scrolling or a tile size change.
- Tiles no longer keep a previous file's thumbnail after the window or tile
  size changes, which could open a different file than the one shown.

## 1.4.0

### Added

- Image previews now include actual-size viewing, horizontal and vertical
  flips, a checkerboard behind transparency, zoom up to 64 times the fitted
  size, and Space to pause animated GIF and WebP files.
- Video playback now includes standard Space, mute, volume, seek, speed, audio
  track, and subtitle controls. Double-clicking the video toggles fullscreen.
- SVG, icons, JPEG 2000, JXL, QOI, PSD, DDS, EXR, and TGA images can be scanned
  and opened directly when the packaged image plugins are installed.

### Changed

- Videos start with sound, play once, and preserve an intentional pause when
  the window is minimized and restored.

### Fixed

- Browse stays fully visible at the minimum window width.
- Closed matte previews no longer reload their previous file when the window
  changes size.
- Opening a PDF directly from a file manager no longer rejects it as an
  unsupported media file.
- Space in a video preview now pauses or resumes playback instead of launching
  the configured video action.

## 1.3.1

### Fixed

- Creating an album, tag, or smart collection from Browse now keeps keyboard
  focus in the naming field.

## 1.3.0

PDF support is the headline addition in this release. Omaroll can now treat
PDFs as first-class library items.

### Added

- Scan, thumbnail, preview, page through, organize, send, rename, and trash PDF
  documents. Rendering and page inspection use Poppler locally.
- Browse by month or day, plus quick views for today, this week, recently
  modified files, and files changed since the previous visit.
- Save the current filters and sort as a smart collection. Saved views update
  automatically as the library changes.
- Add reusable tags to any selection and browse tagged files without moving
  them. Tags follow in-app renames using the same identity checks as albums.
- Review visually similar pictures using a local perceptual comparison that
  tolerates resizing and JPEG recompression.
- Keep one file from an exact-duplicate set and move only its byte-for-byte
  identical copies to Trash after confirmation.

### Changed

- Browse now brings folders, albums, dates, tags, saved views, exact
  duplicates, and similar-picture review into one panel.
- Selection organization now includes both albums and tags.

## 1.2.0

### Added

- Extracted image text now opens in a selectable review sheet with preserved
  line breaks, Copy selection, Copy all, retry, and temporary corrections.
- The viewer action list supports Tab, arrow keys, Enter, Space, and
  accessibility activation. Shortcut tooltips now use the live bindings.
- QR actions appear only after a QR code is detected in the open image.
- OCR search results show the matching text when the filename did not match.

### Changed

- `Copy to clipboard` is now `Copy image`.
- Browse is now a bounded, searchable library panel with direct source,
  folder, album, duplicate, and add-folder controls. Folder labels are concise
  while the parent path and recursive item count remain visible as context.
  Search filters the choice model before rows are created, and reopening Browse
  returns to the active folder or album.
- Extract Text retries sparse screenshots once when the normal OCR pass finds
  almost no text. Results still share the same private cache.
- Extract Text takes priority over background OCR and stops its current pass
  when the review closes.
- Viewer actions keep keyboard focus when moving between files or closing a
  nested sheet. Extracted text receives focus as soon as it is ready.
- Large libraries use indexed path lookups and bounded image metadata batches.
  OCR queues start and stop without hashing every path.
- Libraries with more directories than the inotify safety cap get a periodic
  worker rescan, while ordinary watcher updates only change affected paths.

### Fixed

- First-run media date indexing publishes one settled update instead of
  repeatedly re-sorting the grid as each file is read. Visible thumbnails are
  reused, and folder changes no longer animate every tile into place.
- Background date enrichment and manual sort changes preserve the selected
  file and visible scroll anchor when rows move.
- Mass file removals use one bounded model refresh instead of thousands of
  synchronous row and folder-index updates.
- Late QR detection no longer moves keyboard focus to a different viewer
  action.

### Install

```bash
curl -fLO https://github.com/btsouth/omaroll/releases/download/v1.2.0/omaroll-1.2.0-1-x86_64.pkg.tar.zst \
     -fLO https://github.com/btsouth/omaroll/releases/download/v1.2.0/SHA256SUMS
sha256sum -c --ignore-missing SHA256SUMS
sudo pacman -U ./omaroll-1.2.0-1-x86_64.pkg.tar.zst
```

Every asset is covered by `SHA256SUMS` and a signed build attestation:
`gh attestation verify omaroll-1.2.0-1-x86_64.pkg.tar.zst --repo btsouth/omaroll`.

## 1.1.0

### Added

- Clear folder sources in Settings. Omaroll lists the Omarchy and XDG folders
  it detects automatically, combines roles that resolve to the same path, and
  marks unavailable paths. Added folders stay saved so removable storage can
  return later.
- Original media dates. General photos use EXIF DateTimeOriginal or
  DateTimeDigitized, and videos use their embedded creation time, so files
  copied into a watched folder still land on the day they were made. Omaroll
  reads one file at a time after discovery, caches both found and missing dates
  by file identity, and never overrides a timestamped capture filename.
- Find exact duplicates. Browse opens a read-only review that compares only
  same-size candidates, hashes them off the interface thread, keeps matching
  sets together, and updates when files change. It never removes anything.
- Save the current video frame. The viewer hands its exact playback position
  to `ffmpeg`, writes a timestamped PNG beside the recording, and tracks the
  result without changing the video.
- Rename in place. The sheet keeps the media extension fixed, refuses an
  existing filename, and carries favourites, hidden state, and album membership
  to the new path.
- Search inside pictures. Filename results appear immediately, then local
  Tesseract indexing adds screenshots and photos containing every search term.
  It starts only while search is active, runs one file at a time, pauses after
  the current file when search clears, and reuses a private, identity-checked
  cache pruned to 64 MB at startup. Progress is visible, and Settings can stop
  indexing and clear the text cache without touching media.
- Set as background. A picture can become the current Omarchy background from
  its action list without copying or moving it. Omaroll delegates the change to
  `omarchy-theme-bg-set` and keeps the viewer open.
- Media details. The viewer shows dimensions and duration, image format,
  camera and exposure data when present, plus video codec, frame rate, bitrate
  and audio. The details panel inspects only the file being viewed.
- Convert and resize choices. One sheet now exposes every image and video
  format and size supported by `omarchy-transcode`. It works on one file or a
  same-medium selection, tracks every output, and keeps every original intact.
- Send to a machine. Pick one of your own machines on the tailnet and the file,
  or the whole selection, goes over Taildrop through `omarchy-tailscale-send`.
  The picker lists only machines Tailscale says can take a file right now, and
  says why when there are none. The action is in the viewer and, when files are
  selected, in the header. It needs the `tailscale` package.
- Tile size. Ctrl and the wheel, or Ctrl with plus, minus and 0, make the grid
  tiles bigger or smaller between 160 and 480 pixels. The size is remembered.

### Fixed

- The matte picker no longer closes when you click a matte, an aspect or the
  padding button, and a right click on any sheet no longer opens the tile
  behind it. Every sheet now swallows clicks properly, the library under an
  open sheet or the viewer ignores input until it closes, and the click that
  closes the Browse, Sort or Album menu no longer also lands on what is under
  it.
- After using the Browse, Sort or Album menu the arrow keys work again at
  once, instead of being dead until a tile was clicked.
- On a narrow window the matte picker's aspect and padding buttons no longer
  run into Cancel and Copy and save; they drop onto their own line.
- A very tall screenshot made postable with a forced aspect kept its
  proportions in the preview but not in the saved file: the padding was not
  scaled with the canvas, so the capture came out as a thin strip and, at the
  largest padding, was cropped top and bottom. The saved matte now matches.
- An album entry is matched on inode and size together. Filesystems that hand
  a freed inode number to the next file could otherwise repoint an entry to an
  unrelated capture saved after a delete.
- Adding a file to an album at the name of a member whose file had gone
  replaces the unavailable entry instead of being refused.
- The theme no longer reloads and re-evaluates every colour binding each time
  something is copied to the clipboard. The shell writes its clipboard history
  beside the theme state, and that write used to count as a theme change.
- Theme switches are detected even if the filesystem misses its change
  notification during Omarchy's atomic directory replacement.
- If the single-instance socket cannot be created at all, Omaroll runs
  anyway rather than exiting silently with nothing on screen.
- A file whose name contains a `#`, a `?` or a literal `%` now gets a
  thumbnail and a matte preview. The path is percent-encoded once on the way
  into the image provider and decoded once on the way out.
- With a selection, `V`, `Ctrl+H`, `Y`, `S` and `Del` act on every checked
  file, as the header buttons and a drag already did, instead of only on the
  highlighted tile.
- Album reconciliation no longer stats every file in the library on the GUI
  thread after each rescan; the scanner gathers the identity off-thread. An
  album entry on btrfs, whose device numbers can change between boots, is no
  longer marked unavailable by the device number alone.
- Actions that leave the file where it is no longer close the viewer.
  Favourite, copy to clipboard, copy the text, scan QR code, send and show in
  files all run with the picture still open, and the result is shown inside
  the viewer instead of in the footer behind it. Trash, hide, the matte picker
  and the editors still close it as before.
- The favourite star in the viewer's sidebar follows the toggle while the
  viewer is open.
- Pressing a transcode action whose output already exists no longer freezes
  the window while ffprobe checks the file. The check runs in the background
  and the viewer opens on the file, or the run starts, when it answers.
- A text or QR recogniser that crashes after starting is reported once, with
  the tool's own last line, rather than as "could not start" followed by a
  second message.

### Install

```bash
curl -fLO https://github.com/btsouth/omaroll/releases/download/v1.1.0/omaroll-1.1.0-1-x86_64.pkg.tar.zst \
     -fLO https://github.com/btsouth/omaroll/releases/download/v1.1.0/SHA256SUMS
sha256sum -c --ignore-missing SHA256SUMS
sudo pacman -U ./omaroll-1.1.0-1-x86_64.pkg.tar.zst
```

Every asset is covered by `SHA256SUMS` and a signed build attestation:
`gh attestation verify omaroll-1.1.0-1-x86_64.pkg.tar.zst --repo btsouth/omaroll`.

## 1.0.3

### Fixed

- Transcode actions always show a result. A running transcode pins a
  "Making ..." line in the footer and selects the finished file in the grid,
  and pressing an action whose output already exists opens the viewer on it.
- Existing outputs are verified with ffprobe before being trusted, so an
  empty or truncated file left by an interrupted run is cleared and remade
  instead of blocking every retry as "already done".
- A `-720p.gif`, `-1080p.mp4` or `-4k.mp4` renders its thumbnail from the
  source video beside it, so a recording and its conversions show identical
  tiles instead of three different frames of the same content.
- A recording's tile returns to its resting frame when a hover scrub ends,
  instead of parking on whatever frame the hover left it at.
- An animated GIF with no source beside it thumbnails at the same percent-in
  moment as a video, rather than always its first frame.

The thumbnail cache regenerates lazily on first view after upgrading.

### Install

```bash
curl -fLO https://github.com/btsouth/omaroll/releases/download/v1.0.3/omaroll-1.0.3-1-x86_64.pkg.tar.zst \
     -fLO https://github.com/btsouth/omaroll/releases/download/v1.0.3/SHA256SUMS
sha256sum -c --ignore-missing SHA256SUMS
sudo pacman -U ./omaroll-1.0.3-1-x86_64.pkg.tar.zst
```

Every asset is covered by `SHA256SUMS` and a signed build attestation:
`gh attestation verify omaroll-1.0.3-1-x86_64.pkg.tar.zst --repo btsouth/omaroll`.

## 1.0.2

Clip to GIF, Resize to 1080p and Convert to JPEG used to be fire-and-forget:
the new file blended into the library with no word about where it went, a
transcode's output sat in the grid as a broken zero-byte tile while ffmpeg
worked, and if the run died the tile stayed broken forever with no
explanation. Transcodes are now followed to the end.

### Fixed

- **You can see where the file went.** When a transcode finishes, the library
  rescans, the status line says the new file was saved beside the original,
  and the grid selects and scrolls to it. If the current filter would hide
  it, the view clears to show it, the same way "Open with Omaroll" does;
  otherwise your filters are left alone.
- **No more broken tiles mid-transcode.** The output file is held out of the
  library until the tool finishes, so the zero-byte in-progress file never
  appears as a broken entry, and its thumbnail is only made once the file is
  complete.
- **Failures are cleaned up and explained.** A transcode that dies leaves no
  partial file behind, and the tool's own last error line is quoted in the
  status message instead of silence.
- **No more false "already done".** Running the same transcode again while
  one is in flight says "Still working on ..." instead of mistaking the
  half-written file for a finished one.
- **Stale entries fix themselves.** Finished transcodes are rescanned even
  though writing into an existing file fires no directory event, which was
  why a thumbnail made from a half-written file used to stay broken until
  restart.

One behaviour change: a transcode is now cancelled if you close Omaroll while
it is running, rather than continuing unwatched in the background.

### Install

```bash
curl -fLO https://github.com/btsouth/omaroll/releases/download/v1.0.2/omaroll-1.0.2-1-x86_64.pkg.tar.zst \
     -fLO https://github.com/btsouth/omaroll/releases/download/v1.0.2/SHA256SUMS
sha256sum -c --ignore-missing SHA256SUMS
sudo pacman -U ./omaroll-1.0.2-1-x86_64.pkg.tar.zst
```

Every asset is covered by `SHA256SUMS` and a signed build attestation:
`gh attestation verify omaroll-1.0.2-1-x86_64.pkg.tar.zst --repo btsouth/omaroll`.

## 1.0.1

Omaroll now resolves theme colors the way Omarchy itself does. Before this
release, only themes with a fully semantic `colors.toml` followed your theme;
anything else quietly fell back to Omaroll's built-in green look.

### Fixed

- **Compact terminal palettes follow the theme.** A `colors.toml` that defines
  only `background`, `foreground` and `color0`..`color15` (the format many
  third-party and Ghostty-derived themes use) now resolves through the same
  alias cascade as `omarchy-theme-color`: ANSI names map to semantic names,
  `muted`, `selection` and the foreground variants follow the same fallback
  chains, missing dark and darker background shades are derived with the same
  25% and 50% black mixes, and light or dark mode is detected with the same
  precedence and luminance threshold.
- **Accent falls back to the terminal blue.** When a theme defines no `accent`,
  Omaroll takes `color4`, exactly like the Omarchy shell, instead of showing
  the built-in green accent.
- **Legacy names and the Omarchy 3 layout work again.** Themes using the old
  short names (`bg`, `fg`, `dark_bg`, ...) resolve correctly, and a theme
  installed under `~/.config/omarchy/current` is found when the Omarchy 4
  state root has none.
- **The state root matches Omarchy.** Omaroll reads the fixed
  `~/.local/state/omarchy/current` path that Omarchy's own scripts use, rather
  than honouring `XDG_STATE_HOME` when Omarchy does not.
- **Machine-level launcher overrides apply.** A `[launcher]` `background` or
  `background-alpha` in `~/.config/omarchy/shell.toml` overrides the theme's
  values, updates live when the file changes and reverts when it is removed,
  matching the Omarchy shell's "user keys win" rule.
- **Theme switches are picked up reliably.** The atomic directory replacement
  `omarchy-theme-set` performs (staging `next-theme`, then renaming it into
  place) triggers a reload, as does creating or removing a `light.mode`
  marker.

Six new regression tests cover the cascade, the accent fallback, the legacy
locations and the live override behaviour, with resolved values verified
byte-for-byte against `omarchy-theme-color` output.

### Install

```bash
curl -fLO https://github.com/btsouth/omaroll/releases/download/v1.0.1/omaroll-1.0.1-1-x86_64.pkg.tar.zst \
     -fLO https://github.com/btsouth/omaroll/releases/download/v1.0.1/SHA256SUMS
sha256sum -c --ignore-missing SHA256SUMS
sudo pacman -U ./omaroll-1.0.1-1-x86_64.pkg.tar.zst
```

Every asset is covered by `SHA256SUMS` and a signed build attestation:
`gh attestation verify omaroll-1.0.1-1-x86_64.pkg.tar.zst --repo btsouth/omaroll`.

## 1.0.0

Omaroll is a fast image and video viewer that turns your media folders into a
library. Built for Omarchy, as an independent community project.

Omarchy ships a very good capture stack and then saves everything to folders.
Omaroll is the part that comes after: finding the thing again, and doing the
obvious next thing with it.

### Highlights

- **One library for everything you capture.** Screenshots, recordings,
  pictures, videos and downloads, grouped by day, newest first. Add any other
  folder from Settings and switch between folders from the library bar.
- **Knows what each file is.** Omarchy stamps its captures with a predictable
  name, so a screenshot is a Screenshot even when it lives next to every other
  image in `~/Pictures`.
- **A viewer with every action beside the picture.** Enter opens a capture
  large. Images zoom, pan, rotate and animate. Recordings preview muted with a
  scrub bar and a sound toggle. F11 for fullscreen, F5 for a slideshow of any
  folder, album, search or filtered view.
- **The tools you already have, one key from the file.** T sends a recording
  to omacut, A sends a screenshot to tensaku or `$OMARCHY_SCREENSHOT_EDITOR`,
  and the action list runs omarchy-transcode, mpv, tesseract, zbarimg, Pinta,
  imv, LocalSend and Nautilus. A tool that is not installed is shown greyed
  with the package to install, not hidden.
- **Make it postable.** The one thing Omaroll does natively: six finished
  backgrounds derived from the screenshot's own dominant colour, the same six
  every time for the same file. Pick one and it is on your clipboard and saved
  beside the original.
- **Albums that never move or copy media.** Select files, add them to a named
  album, browse it beside your folders. If a member is renamed or moved inside
  the library the entry is repaired by file and content identity. A file moved
  elsewhere shows as unavailable rather than being matched to the wrong copy.
- **Drags out as the real file.** Pull a thumbnail into Discord, a browser
  upload or a file manager. Select several and they go together.
- **Follows your theme.** Reads the active Omarchy palette, font, corner
  radius and launcher transparency, then cross-fades when the theme changes.
- **Keyboard first.** Arrows and hjkl in the grid, single letters for every
  action, `/` to search, `1` to `7` to jump between sections.

### Formats

Images: PNG, JPEG, WebP, animated GIF and WebP, BMP, AVIF, HEIC/HEIF and TIFF.
Videos: MP4, M4V, MKV, WebM, MOV, AVI, MPEG, WMV, FLV, Ogg video, 3GP and
MTS/M2TS, played through Qt's FFmpeg backend.

### Install

Requires Omarchy, or Arch with Qt 6.8 or newer.

```bash
curl -fLO https://github.com/btsouth/omaroll/releases/download/v1.0.0/omaroll-1.0.0-1-x86_64.pkg.tar.zst \
     -fLO https://github.com/btsouth/omaroll/releases/download/v1.0.0/SHA256SUMS
sha256sum -c --ignore-missing SHA256SUMS
sudo pacman -U ./omaroll-1.0.0-1-x86_64.pkg.tar.zst
```

Every asset below is covered by `SHA256SUMS` and by a signed build attestation.
`gh attestation verify omaroll-1.0.0-1-x86_64.pkg.tar.zst --repo btsouth/omaroll`
confirms the package was built by this repository's release workflow from the
tagged commit.

Omarchy dims every window slightly by default, which washes out thumbnails.
Omaroll opts out the same way mpv, imv and Pinta do. The rule is installed at
`/usr/share/omaroll/hypr/omaroll.lua`; copy it into `~/.config/hypr/` and
require it, as the README describes.

### Try it without your own files

`omaroll --demo` browses a fictional library in a temporary folder. Every
screenshot in the repository was made this way.

### Guarantees

- Omaroll never moves, renames or rewrites a file it finds. Tools it hands off
  to write their results beside the original.
- Trash goes through the desktop trash, with a confirm, never `unlink`.
- Local only. No network, no telemetry, no accounts.
- Thumbnails are rendered at your device pixel ratio and cached under
  `~/.cache/omaroll`, bounded at 256MB by default and pruned least recently
  used. Settings live in `~/.config/omaroll`. Both are safe to delete.
- MIT licensed.
