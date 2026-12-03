#pragma once

#include <QString>

// Where omaroll looks, resolved from the environment so a customized Omarchy
// works with no configuration. Mirrors where Omasnap saves screenshots and
// omarchy-capture-screenrecording saves recordings.
namespace CaptureLocations {

// $OMASNAP_SCREENSHOT_DIR -> $OMARCHY_SCREENSHOT_DIR -> [output] directory in
// omasnap.conf -> Screenshots under Pictures, when there -> Pictures
[[nodiscard]] QString screenshots();

// $OMARCHY_SCREENRECORD_DIR -> $XDG_VIDEOS_DIR -> ~/Videos
[[nodiscard]] QString recordings();

[[nodiscard]] QString pictures();
[[nodiscard]] QString videos();
[[nodiscard]] QString downloads();

// Tesseract languages, as Omasnap reads them: $OMASNAP_OCR_LANGS, then
// $OMARCHY_OCR_LANGS, then eng.
[[nodiscard]] QString ocrLanguages();

} // namespace CaptureLocations
