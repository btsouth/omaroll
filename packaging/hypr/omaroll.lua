-- `omaroll --install-window-rules` (or Settings) puts a copy in ~/.config/hypr/
-- and requires it; `omaroll --remove-window-rules` takes both out again.
--
-- Omaroll shows photographs and video frames, so its windows stay fully
-- opaque even when Omarchy's Glassy look fades every window. The app paints
-- its own chrome alpha from the active theme; compositor fading on top of
-- that would wash out every thumbnail.
o.window("^(io\\.github\\.tsouth89\\.omaroll)$", { opacity = "1 1" })
--
-- The viewer floats centred, as Omarchy floats its own viewer, at the
-- size it asks for: most of the screen. Its title is "<file> · Omaroll" and
-- the library's is "Omaroll" alone, so the library window keeps its tile.
-- Hyprland matches the whole title, hence the leading ".*".
o.window({ class = "^(io\\.github\\.tsouth89\\.omaroll)$", title = ".* · Omaroll" }, { float = true })
o.window({ class = "^(io\\.github\\.tsouth89\\.omaroll)$", title = ".* · Omaroll" }, { center = true })
