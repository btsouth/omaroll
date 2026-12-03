# Shortcuts

Press `?` or `F1` in Omaroll for these lists, filtered to the window you are
in, with a field to search them. This page is the same reference for reading
ahead.

## Viewer

The viewer opens when you double-click a picture or video, or run
`omaroll photo.jpg`.

| Key in the viewer | Does |
|---|---|
| `←` `→` · `Page Up` `Page Down` | Previous · next file. On a video the arrows seek instead |
| `Home` `End` | First · last file, or the start · end of a video |
| mouse back/forward buttons | Previous · next file |
| `Ctrl+O` | Choose another application for the current file |
| `Ctrl+Shift+O` | Open a file with the desktop's file chooser |
| wheel · pinch | Zoom around the pointer |
| `+` `-` | Zoom in · out |
| drag · two-finger scroll | Move around a zoomed picture, down a long screenshot |
| `W` | Fit width, starting at the top of tall pictures |
| `Shift` + `W` | Fill the window, cropping the edges, until pressed again |
| `Shift` + arrows | Pan a picture zoomed beyond fit |
| `0` · `1` or double click | Fit · toggle fit and actual size |
| `R` · `Shift+R` | Rotate right · left, the view only, never the file |
| `Shift+H` · `Shift+V` | Flip horizontally · vertically, the view only |
| `Ctrl+S` | Save a rotated or flipped copy beside the original |
| `Ctrl` + drag · drag the name | Drag the file into another app |
| `Space` · `K` | Play · pause a video or animation |
| click a video | Play · pause |
| `J` `L` · `↑` `↓` · `M` | Seek ten seconds · volume · mute |
| `,` `.` | Step one frame back · forward in a video, GIF or WebP, pausing first |
| `[` `]` · `Backspace` · `C` | Speed · normal speed · cycle subtitles |
| `Shift+L` | Loop video on or off; slideshows still advance |
| `Shift+A` | Cycle audio tracks when more than one is available |
| `Z` `X` | Show sidecar subtitles 0.5 seconds earlier · later, up to 10 seconds |
| `F` · `F11` · double click a video | Full screen |
| `F5` | Slideshow |
| `I` | Details: size, date, rating, albums and tags, camera or codec |
| `Alt+T` with the details shown | Add a tag to the file; Delete on a chip removes it |
| `B` | Hide or show the filmstrip |
| `D` · `Shift+D` | Open a RAW in the preferred editor · choose an editor |
| `V` · `Alt+1`-`Alt+5` · `Ctrl+Z` | Favourite · rate · undo the last mark, album or tag change, or move to Trash |
| `Ctrl+Shift+C` | Copy the opened path as plain text |
| `?` · `F1` | Show or hide the grouped shortcut help |
| `Y` · `S` · `A` | Copy · send · annotate |
| `T` · `G` · `P` | Trim · save the current frame · open in mpv |
| `N` | Rename, keeping the extension; favourites, ratings, albums and tags follow |
| `Del` | Move to Trash, with confirm unless **Move to Trash without asking** is on; Undo on the notice or `Ctrl+Z` puts it back |
| `Shift+Del` | Delete permanently, with confirmation on by default |
| right click · menu button | Everything else that suits the file, under View, Share and Edit |
| `Enter` · grid button | Open the file in the library |
| `Esc` | Close help, leave the slideshow or full screen, close the details, then close |

In both image viewers, `1` goes to actual size from a custom zoom. Press it
again at actual size to fit the image. The quick viewer menu's View submenu
also offers Fit without enlarging and a Sort submenu: name, date taken,
date modified or size, and Reverse order, remembered for every folder (a
selection of files keeps the order it was opened in). Date taken comes from
a JPEG's or camera raw's EXIF, or a capture's timestamped name, and falls back
to the modified time. Edit has Rename, Move to folder and Copy to folder; a
name already in the chosen folder is never replaced, the file arrives as
"name (2)" instead, and after a move the next file is shown. Share has Copy
file name. Details shows where a picture or video was taken when the file
records it, with Copy location for the decimal coordinates. In a short
window the menu scrolls with the wheel or the arrow keys. Turn off **Enlarge small pictures to fit**
in Settings to show small pictures at 100% when fitted. Past 200% pixels
are drawn as sharp squares rather than blended. Transparent parts of a
picture show on a checkerboard in the theme's colours, in both viewers;
Settings turns it off.

Settings offers **Remember playback speed**, off by default. When enabled,
the last speed chosen in the quick viewer applies to newly opened videos.
`Backspace` also resets that preference to normal speed. Video loop lasts
until the viewer closes; subtitle delay resets when the file changes.

## Library and preview

The library opens with `omaroll` on its own, a folder, or `Enter` in the
viewer. The preview is the built-in viewer inside the library. PDFs open in
your document viewer, and preview here from their menu.

| Key | Does |
|---|---|
| `F9` | Show · hide the folder sidebar (windows at least 760px wide) |
| arrows · `hjkl` | Move |
| `Ctrl+↑` `Ctrl+↓` | Previous · next day or month (date sorts). From inside a section, `Ctrl+↑` first goes to its first tile, then to the section before |
| `Enter` · double click | Open the built-in preview; a PDF opens in your document viewer, or the preview when none is installed |
| right click | Actions for that file or its selected files |
| `Space` on the grid or a still/PDF preview | Your preferred action; built-in viewing for new installs, or the document viewer for PDFs (the preview when none is installed) |
| `Space` in a video or animated-image preview | Play · pause |
| `←` `→` in a preview | Previous · next file in the same folder |
| `J` `L` in a video preview | Seek backward · forward five seconds |
| `,` `.` in a video preview | Step one frame back · forward |
| `M` · `↑` `↓` in a video preview | Mute · volume up/down |
| `[` `]` · `Backspace` in a video preview | Change speed · reset speed |
| `Home` `End` in a video preview | Start · end |
| `+` `-` · `0` · `1` · `R` in an image preview | Zoom · fit · toggle fit and actual size · rotate |
| `Shift+H` `Shift+V` in an image preview | Flip horizontally · vertically |
| `F11` in a preview | Enter · leave fullscreen |
| `F5` in a preview | Start · pause slideshow |
| `I` in a preview | Show · hide file info and actions |
| `M` on the grid or a picture preview | Add background |
| `T` · `P` | Trim · Play a recording |
| `G` in a video preview | Save the current frame beside the recording |
| `A` · `C` | Annotate · Extract text |
| `E` | Convert or resize, including the selection |
| mouse back/forward buttons in a preview | Previous · next file |
| `Ctrl+O` | Choose another application for the current file |
| `Ctrl+Shift+O` | Open a file with the desktop's file chooser |
| `N` | Rename, preserving the extension |
| `Y` · `S` · `F` | Clipboard · Send · Show in file manager |
| `Ctrl+Shift+C` | Copy the current file path as text; Copy file name is in the menu |
| `V` · `Ctrl+H` | Favourite · Hide |
| `Shift+Del` | Delete the current file or checked files permanently |
| `Q` · `B` | Crop, rotate, resize the open picture · correct the whole selection |
| `U` | Compare the selection, or the open picture's copies side by side |
| `Ctrl+Z` | Undo the last favourite, hide, rating, caption, album or tag change, or move to Trash |
| `Alt+C` in the library preview | Edit the caption; Enter saves and Escape cancels |
| `Alt+T` in the library preview | Add a tag: Up and Down pick a suggestion, Tab takes it, Enter or a comma adds it, Escape clears then leaves |
| `Delete` `Backspace` on a chip | Remove that album or tag from the file |
| `1`-`8` · `Tab` `Shift+Tab` | Jump to a section · next · previous section; with the sidebar open, Tab moves between the grid and sidebar |
| `↑` `↓` · `←` `→` · `Enter` in the sidebar | Move through albums, tags, dates and folders · collapse or expand · open it, or clear it when it is already open |
| `Menu` on a sidebar album or tag | Rename or delete it |
| `Alt+T` in the library | Albums and tags for the selection or the current file, with the filter field ready |
| the date pill · `Enter` · `Shift+Enter` | Jump to date: list the months · scroll to one · show only that month |
| `Alt+1`-`Alt+5` · `Alt+0` | Rate · clear rating, in the grid or the viewer |
| `Page Up` `Page Down` in a PDF preview | Previous · next page |
| `X` · `Ctrl+A` | Select · Select all |
| `Shift` + click · `Ctrl` + click | Select from the last picked tile · add or remove one tile |
| `Shift+X` | Select the current tile's day or month, or clear it |
| `Shift` + arrows · `Home` `End` · `Page Up` `Page Down` | Extend the selection from the last picked tile |
| drag from empty space · `Ctrl` + drag | Select the tiles the band touches · add them to the selection |
| `Page Up` `Page Down` on the grid | Move a page |
| with a selection | `V` `Ctrl+H` `Y` `S` `Del` act on every checked file |
| `Ctrl` + wheel · `Ctrl` `+` `-` `0` | Bigger or smaller tiles · reset |
| drag | Drop the file, or the whole selection, into another app |
| `Del` | Move to Trash, with confirm; Undo in the footer or `Ctrl+Z` puts it back |
| `/` · `R` | Search names, text, tags and folders · Rescan |
| `Esc` | Clear the tile selection, then close |

The same letters work inside the preview. A folder handed to `omaroll` opens as
a recursive folder view for that session.
