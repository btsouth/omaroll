-- `omaroll --install-window-rules` (or Settings) puts a copy in ~/.config/hypr/
-- and requires it; `omaroll --remove-window-rules` takes both out again.
--
-- Omarchy leaves windows opaque unless they opt in to transparency, so these
-- rules leave opacity to Omarchy and only float the viewer.
--
-- The viewer floats centred, as Omarchy floats its own Media Viewer, at the
-- size it asks for: most of the screen. Its title is "<file> · Omaroll" and
-- the library's is "Omaroll" alone, so the library window keeps its tile.
-- Hyprland matches the whole title, hence the leading ".*".
o.window({ class = "^(io\\.github\\.tsouth89\\.omaroll)$", title = ".* · Omaroll" }, { float = true })
o.window({ class = "^(io\\.github\\.tsouth89\\.omaroll)$", title = ".* · Omaroll" }, { center = true })
