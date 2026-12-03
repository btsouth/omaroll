cmake_minimum_required(VERSION 3.24)

project(Omaroll VERSION 1.20.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

find_package(Qt6 6.8 REQUIRED COMPONENTS Concurrent Core DBus Gui Multimedia Qml Quick QuickControls2 Test)
qt_standard_project_setup(REQUIRES 6.8)

# The clipboard helper speaks ext-data-control directly (ClipboardServe).
find_package(PkgConfig REQUIRED)
pkg_check_modules(WAYLAND_CLIENT REQUIRED IMPORTED_TARGET wayland-client)
find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)
set(OMAROLL_PROTOCOL_DIR "${CMAKE_CURRENT_BINARY_DIR}/protocols")
file(MAKE_DIRECTORY "${OMAROLL_PROTOCOL_DIR}")
set(OMAROLL_DATA_CONTROL_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocols/ext-data-control-v1.xml")
add_custom_command(
  OUTPUT "${OMAROLL_PROTOCOL_DIR}/ext-data-control-v1-client-protocol.h"
         "${OMAROLL_PROTOCOL_DIR}/ext-data-control-v1-protocol.c"
  COMMAND "${WAYLAND_SCANNER}" client-header "${OMAROLL_DATA_CONTROL_XML}"
          "${OMAROLL_PROTOCOL_DIR}/ext-data-control-v1-client-protocol.h"
  COMMAND "${WAYLAND_SCANNER}" private-code "${OMAROLL_DATA_CONTROL_XML}"
          "${OMAROLL_PROTOCOL_DIR}/ext-data-control-v1-protocol.c"
  DEPENDS "${OMAROLL_DATA_CONTROL_XML}"
  VERBATIM)

add_library(omaroll_core STATIC
  src/actions/ClipboardServe.cpp
  src/actions/ClipboardServe.h
  "${OMAROLL_PROTOCOL_DIR}/ext-data-control-v1-client-protocol.h"
  "${OMAROLL_PROTOCOL_DIR}/ext-data-control-v1-protocol.c"
  src/app/AppSettings.cpp
  src/app/AppSettings.h
  src/app/DemoLibrary.cpp
  src/app/DemoLibrary.h
  src/app/SingleInstance.cpp
  src/app/SingleInstance.h
  src/app/LaunchRequest.cpp
  src/app/LaunchRequest.h
  src/app/MimeDefaults.cpp
  src/app/MimeDefaults.h
  src/app/Diagnostics.cpp
  src/app/Diagnostics.h
  src/app/HyprlandSetup.cpp
  src/app/HyprlandSetup.h
  src/app/OpenRequest.cpp
  src/app/OpenRequest.h
  src/app/HeadlessAudio.h
  src/app/PlaybackHeap.h
  src/app/VideoPresentation.h
  src/app/VideoPlayback.h
  src/app/VideoWarmup.cpp
  src/app/VideoWarmup.h
  src/app/TsanHandoff.h
  src/library/CaptureRecord.h
  src/library/CaptureRoles.h
  src/library/CaptureModel.cpp
  src/library/CaptureModel.h
  src/library/CaptureFilterModel.cpp
  src/library/CaptureFilterModel.h
  src/library/SectionRows.cpp
  src/library/SectionRows.h
  src/library/FolderTreeModel.cpp
  src/library/FolderTreeModel.h
  src/library/DuplicateIndex.cpp
  src/library/DuplicateIndex.h
  src/library/HashCache.cpp
  src/library/HashCache.h
  src/library/MagickProbe.cpp
  src/library/MagickProbe.h
  src/library/MediaInspector.cpp
  src/library/MediaInspector.h
  src/library/SimilarityIndex.cpp
  src/library/SimilarityIndex.h
  src/library/EmbeddedMetadata.cpp
  src/library/EmbeddedMetadata.h
  src/library/MediaMetadataIndex.cpp
  src/library/MediaMetadataIndex.h
  src/sources/CameraRaw.cpp
  src/sources/CameraRaw.h
  src/sources/RawJpegPairs.cpp
  src/sources/RawJpegPairs.h
  src/sources/CaptureScanner.cpp
  src/sources/CaptureScanner.h
  src/sources/CaptureLocations.cpp
  src/sources/CaptureLocations.h
  src/sources/DisplayColors.h
  src/sources/FileVersion.h
  src/sources/ImageBudget.cpp
  src/sources/ImageBudget.h
  src/sources/DecodeJournal.cpp
  src/sources/DecodeJournal.h
  src/sources/PinnedImageReader.cpp
  src/sources/PinnedImageReader.h
  src/actions/ActionLauncher.cpp
  src/actions/ActionLauncher.h
  src/actions/FileDrag.h
  src/actions/TrashRestore.cpp
  src/actions/TrashRestore.h
  src/actions/FileChooserRequest.cpp
  src/actions/FileChooserRequest.h
  src/actions/OpenWithRequest.cpp
  src/actions/OpenWithRequest.h
  src/actions/ActionRegistry.cpp
  src/actions/ActionRegistry.h
  src/actions/ExternalEditors.cpp
  src/actions/ExternalEditors.h
  src/actions/TailscalePeers.cpp
  src/actions/TailscalePeers.h
  src/edit/ImageEditor.cpp
  src/edit/ImageEditor.h
  src/edit/CopyOutput.cpp
  src/edit/CopyOutput.h
  src/edit/JpegExif.cpp
  src/edit/JpegExif.h
  src/edit/JpegTransform.cpp
  src/edit/JpegTransform.h
  src/edit/ClipboardImage.cpp
  src/edit/ClipboardImage.h
  src/edit/ClipboardText.cpp
  src/edit/ClipboardText.h
  src/edit/EditProvider.cpp
  src/edit/EditProvider.h
  src/matte/HueExtractor.cpp
  src/matte/HueExtractor.h
  src/matte/MatteComposer.cpp
  src/matte/MatteComposer.h
  src/matte/MatteProvider.cpp
  src/matte/MatteProvider.h
  src/pdf/PdfApp.cpp
  src/pdf/PdfApp.h
  src/pdf/PdfInspector.cpp
  src/pdf/PdfInspector.h
  src/pdf/PdfProvider.cpp
  src/pdf/PdfProvider.h
  src/pdf/PdfSupport.cpp
  src/pdf/PdfSupport.h
  src/search/DocumentTextIndex.cpp
  src/search/DocumentTextIndex.h
  src/search/OcrIndex.cpp
  src/search/OcrIndex.h
  src/search/QrDetector.cpp
  src/search/QrDetector.h
  src/search/SearchQuery.cpp
  src/search/SearchQuery.h
  src/search/SpellingSuggestions.cpp
  src/search/SpellingSuggestions.h
  src/subtitles/SubtitleIndex.cpp
  src/subtitles/SubtitleIndex.h
  src/thumbs/LargeImageProvider.cpp
  src/thumbs/LargeImageProvider.h
  src/thumbs/RawImageProvider.cpp
  src/thumbs/RawImageProvider.h
  src/thumbs/Storyboard.cpp
  src/thumbs/Storyboard.h
  src/thumbs/ThumbnailCache.cpp
  src/thumbs/ThumbnailCache.h
  src/thumbs/ThumbnailProvider.cpp
  src/thumbs/ThumbnailProvider.h
  src/theme/CheckerProvider.cpp
  src/theme/CheckerProvider.h
  src/theme/OmarchyTheme.cpp
  src/theme/OmarchyTheme.h
  src/viewer/HyprlandPlacement.cpp
  src/viewer/HyprlandPlacement.h
  src/viewer/MprisService.cpp
  src/viewer/MprisService.h
  src/viewer/PictureDiagnosis.cpp
  src/viewer/PictureDiagnosis.h
  src/viewer/ViewerSession.cpp
  src/viewer/ViewerSession.h
  src/viewer/ViewerSort.cpp
  src/viewer/ViewerSort.h
  src/viewer/ViewerWindows.cpp
  src/viewer/ViewerWindows.h
)

target_include_directories(omaroll_core PUBLIC src)
target_include_directories(omaroll_core PRIVATE "${OMAROLL_PROTOCOL_DIR}")
target_link_libraries(omaroll_core PUBLIC Qt6::Concurrent Qt6::Core Qt6::DBus Qt6::Gui Qt6::Multimedia
  Qt6::Qml Qt6::Quick PRIVATE PkgConfig::WAYLAND_CLIENT)
target_compile_definitions(omaroll_core PUBLIC OMAROLL_VERSION="${PROJECT_VERSION}")
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(omaroll_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# The window rules Settings and --install-window-rules copy into
# ~/.config/hypr, the same file installed under share/omaroll/hypr.
qt_add_resources(omaroll_core "omaroll_hypr_rules"
  PREFIX "/omaroll/hypr"
  BASE "packaging/hypr"
  FILES packaging/hypr/omaroll.lua)

qt_add_resources(omaroll_core "omaroll_demo_media"
  PREFIX "/omaroll/demo"
  BASE "resources/demo"
  FILES
    resources/demo/alpine-dawn.jpg
    resources/demo/black-sand-coast.jpg
    resources/demo/blue-hour-street.jpg
    resources/demo/botanical-still-life.jpg
    resources/demo/canyon-river.jpg
    resources/demo/coastal-wave.jpg
    resources/demo/clouds-over-canyon.mp4
    resources/demo/desert-curves.jpg
    resources/demo/dew-ferns.jpg
    resources/demo/forest-falls.jpg
    resources/demo/green-road.jpg
    resources/demo/quiet-horizons-guide.pdf
    resources/demo/ocean-surface.mp4
    resources/demo/rain-courtyard.jpg
    resources/demo/rain-reading-room.jpg
    resources/demo/rain-window.mp4
    resources/demo/storm-meadow.jpg
    resources/demo/sunlit-stair.jpg
    resources/demo/winter-cabin.jpg
)

qt_add_executable(omaroll src/app/main.cpp src/app/StartupTrace.h)

qt_add_resources(omaroll "omaroll_icons"
  PREFIX "/icons"
  FILES
    resources/icons/omaroll.svg
)

set(OMAROLL_QML_FILES
  qml/Main.qml
  qml/Viewer.qml
  qml/components/ActionMenu.qml
  qml/components/CaptureCard.qml
  qml/components/CaptureGrid.qml
  qml/components/Checkerboard.qml
  qml/components/DayHeader.qml
  qml/components/Chrome.qml
  qml/components/ActiveFilterChips.qml
  qml/components/FilterBar.qml
  qml/components/LibraryBrowserSheet.qml
  qml/components/PictureArea.qml
  qml/components/LoadingState.qml
  qml/components/PillButton.qml
  qml/components/ConfirmSheet.qml
  qml/components/DetailSheet.qml
  qml/components/MatteSheet.qml
  qml/components/CorrectionSheet.qml
  qml/components/BatchCorrectionSheet.qml
  qml/components/CompareSheet.qml
  qml/components/ReviewSetsView.qml
  qml/components/SearchSuggestions.qml
  qml/components/SimilarStrictnessPicker.qml
  qml/components/TextIndexSettings.qml
  qml/components/SettingRow.qml
  qml/components/SettingSwitch.qml
  qml/components/TextSearchNotice.qml
  qml/components/DecoderCrashNotice.qml
  qml/components/SettingsSheet.qml
  qml/components/EditorChooser.qml
  qml/components/PinnedFolders.qml
  qml/components/FolderSidebar.qml
  qml/components/SidebarHeader.qml
  qml/components/SidebarCollections.qml
  qml/components/DateJumpMenu.qml
  qml/components/AlbumActionMenu.qml
  qml/components/AlbumNameSheet.qml
  qml/components/OrganizationChips.qml
  qml/components/TagField.qml
  qml/components/ExportSheet.qml
  qml/components/RenameSheet.qml
  qml/components/TailscaleSheet.qml
  qml/components/TextReviewSheet.qml
  qml/components/Icon.qml
  qml/components/IconButton.qml
  qml/components/ViewerInfoPanel.qml
  qml/components/ViewerKeys.qml
  qml/components/ShortcutHelp.qml
  qml/components/ShortcutCatalog.qml
  qml/components/ThemedToolTip.qml
  qml/components/FooterHints.qml
  qml/components/ViewerFilmstrip.qml
  qml/components/ViewerToolbar.qml
  qml/components/ViewerMenu.qml
  qml/components/ViewerMenuItem.qml
  qml/components/DropHighlight.qml
  qml/components/ViewerTransport.qml
  qml/components/SeekPreview.qml
  qml/components/Osd.qml
)

set_source_files_properties(qml/components/ShortcutCatalog.qml qml/components/Osd.qml
  PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

qt_add_qml_module(omaroll
  URI Omaroll
  VERSION 1.0
  QML_FILES ${OMAROLL_QML_FILES}
)

target_link_libraries(omaroll PRIVATE omaroll_core Qt6::Multimedia Qt6::QuickControls2)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(omaroll PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(GNUInstallDirs)
install(TARGETS omaroll RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES packaging/io.github.tsouth89.omaroll.desktop
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)
install(FILES packaging/io.github.tsouth89.omaroll.metainfo.xml
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/metainfo)
install(FILES resources/icons/omaroll.svg
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps
  RENAME io.github.tsouth89.omaroll.svg)
# The Hyprland opacity opt-out, for users to require until it lands upstream.
install(FILES packaging/hypr/omaroll.lua
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/omaroll/hypr)
install(FILES LICENSE
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/licenses/omaroll)
install(FILES packaging/omaroll.1
  DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS README.md)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/README.md" OMAROLL_INSTALL_README)
# Links keep any #anchor, so match up to the file name only.
foreach(doc CONTRIBUTING.md tests/README.md docs/STATUS.md docs/ROADMAP.md RELEASING.md
    docs/shortcuts.md docs/actions.md docs/search.md
    docs/performance/2026-11-09-playback-cost/README.md docs/performance/README.md)
  string(REPLACE "](${doc}"
    "](https://github.com/btsouth/omaroll/blob/main/${doc}"
    OMAROLL_INSTALL_README "${OMAROLL_INSTALL_README}")
endforeach()
foreach(image docs/demo-poster.webp docs/library.png docs/detail.png docs/matte.png
    docs/viewer-dark.png docs/viewer-light.png docs/library-dark.png docs/library-light.png)
  string(REPLACE "](${image})"
    "](https://raw.githubusercontent.com/btsouth/omaroll/main/${image})"
    OMAROLL_INSTALL_README "${OMAROLL_INSTALL_README}")
  string(REPLACE "src=\"${image}\""
    "src=\"https://raw.githubusercontent.com/btsouth/omaroll/main/${image}\""
    OMAROLL_INSTALL_README "${OMAROLL_INSTALL_README}")
endforeach()
string(REPLACE "src=\"resources/icons/omaroll.svg\""
  "src=\"https://raw.githubusercontent.com/btsouth/omaroll/main/resources/icons/omaroll.svg\""
  OMAROLL_INSTALL_README "${OMAROLL_INSTALL_README}")
string(REPLACE "](LICENSE)" "](../../licenses/omaroll/LICENSE)"
  OMAROLL_INSTALL_README "${OMAROLL_INSTALL_README}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/omaroll-install-README.md"
  "${OMAROLL_INSTALL_README}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/omaroll-install-README.md"
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/omaroll
  RENAME README.md)
install(FILES PRIVACY.md SUPPORT.md CHANGELOG.md
  DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/doc/omaroll)

# Tests
include(CTest)
if(BUILD_TESTING)
  # Packaging builds may lack Python; the check runs wherever it is present.
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME omaroll_shortcut_coverage COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/check-shortcuts.py)
    add_test(NAME omaroll_tsan_triage COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/tests/tsan-triage.py --self-test)
  endif()
  target_compile_definitions(omaroll_core PUBLIC OMAROLL_TESTING)
  add_executable(omaroll_benchmark_library EXCLUDE_FROM_ALL tests/benchmark_library.cpp)
  target_link_libraries(omaroll_benchmark_library PRIVATE omaroll_core)
  add_executable(omaroll_benchmark_storyboard EXCLUDE_FROM_ALL tests/benchmark_storyboard.cpp)
  target_link_libraries(omaroll_benchmark_storyboard PRIVATE omaroll_core)
  qt_add_executable(omaroll_tests tests/tst_omaroll.cpp tests/tsan_thread_join.cpp)
  target_link_libraries(omaroll_tests PRIVATE omaroll_core Qt6::Test)
  add_test(NAME omaroll_tests COMMAND omaroll_tests)
  add_test(NAME omaroll_version COMMAND omaroll --version)
  set_tests_properties(omaroll_version PROPERTIES
    PASS_REGULAR_EXPRESSION "omaroll ${PROJECT_VERSION}")
  # --set-default, --diagnostics, the window rules commands and the man page,
  # against scratch directories and a fake xdg-mime.
  add_test(NAME omaroll_cli COMMAND bash ${CMAKE_SOURCE_DIR}/tests/check-cli.sh
    $<TARGET_FILE:omaroll> ${CMAKE_BINARY_DIR} ${CMAKE_SOURCE_DIR}
    ${CMAKE_INSTALL_MANDIR} ${CMAKE_INSTALL_DATAROOTDIR})
  # The real clipboard helper needs a compositor with ext-data-control and
  # takes over its clipboard, so it skips unless asked for (omabox).
  add_test(NAME omaroll_clipboard_helper COMMAND bash ${CMAKE_SOURCE_DIR}/tests/check-clipboard-helper.sh
    $<TARGET_FILE:omaroll> ${CMAKE_SOURCE_DIR})
  set_tests_properties(omaroll_clipboard_helper PROPERTIES SKIP_RETURN_CODE 77)
  # The suite touches QImage and QGuiApplication paths, so it needs a platform
  # plugin; offscreen keeps it runnable in a headless checkout or CI.
  set(omaroll_test_environment
    "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=;QT_QUICK_BACKEND=software;QT_IM_MODULE=compose;QT_AUDIO_BACKEND=pulseaudio;PULSE_SERVER=unix:/nonexistent;PIPEWIRE_REMOTE=omaroll-no-audio")
  set_tests_properties(omaroll_tests PROPERTIES ENVIRONMENT
    "${omaroll_test_environment};LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan.supp")
  qt_add_executable(omaroll_desktop_action_tests tests/tst_desktop_actions.cpp)
  target_link_libraries(omaroll_desktop_action_tests PRIVATE omaroll_core Qt6::Test)
  add_test(NAME omaroll_desktop_action_tests COMMAND omaroll_desktop_action_tests)
  qt_add_executable(omaroll_companion_tests tests/tst_companions.cpp)
  target_link_libraries(omaroll_companion_tests PRIVATE omaroll_core Qt6::Test)
  add_test(NAME omaroll_companion_tests COMMAND omaroll_companion_tests)
  qt_add_executable(omaroll_search_tests tests/tst_search.cpp tests/tsan_thread_join.cpp)
  target_link_libraries(omaroll_search_tests PRIVATE omaroll_core Qt6::Test)
  add_test(NAME omaroll_search_tests COMMAND omaroll_search_tests)
  # Times a 50k-item search, so it runs alone rather than beside the UI suites.
  set_tests_properties(omaroll_search_tests PROPERTIES RUN_SERIAL TRUE
    ENVIRONMENT "${omaroll_test_environment};LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan.supp")
  qt_add_executable(omaroll_editor_tests tests/tst_editors.cpp)
  target_link_libraries(omaroll_editor_tests PRIVATE omaroll_core Qt6::Test)
  add_test(NAME omaroll_editor_tests COMMAND omaroll_editor_tests)
  set_tests_properties(omaroll_companion_tests omaroll_editor_tests PROPERTIES
    ENVIRONMENT "${omaroll_test_environment};LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan.supp")


  qt_add_executable(omaroll_large_image_tests tests/tst_large_images.cpp)
  target_link_libraries(omaroll_large_image_tests PRIVATE omaroll_core Qt6::Test)
  add_test(NAME omaroll_large_image_tests COMMAND omaroll_large_image_tests)
  set_tests_properties(omaroll_large_image_tests PROPERTIES ENVIRONMENT
    "${omaroll_test_environment};LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan.supp")

  qt_add_executable(omaroll_storyboard_tests tests/tst_storyboard.cpp tests/tsan_thread_join.cpp)
  target_link_libraries(omaroll_storyboard_tests PRIVATE omaroll_core Qt6::Test)
  add_test(NAME omaroll_storyboard_tests COMMAND omaroll_storyboard_tests)
  set_tests_properties(omaroll_storyboard_tests PROPERTIES ENVIRONMENT
    "${omaroll_test_environment};LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan.supp")

  qt_add_executable(omaroll_thumbnail_tests tests/tst_thumbnails.cpp)
  target_link_libraries(omaroll_thumbnail_tests PRIVATE omaroll_core Qt6::Test)
  add_test(NAME omaroll_thumbnail_tests COMMAND omaroll_thumbnail_tests)
  set_tests_properties(omaroll_thumbnail_tests PROPERTIES ENVIRONMENT
    "${omaroll_test_environment};LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan.supp")

  # Hostile files reach the decoders and helpers, including leak detection.
  qt_add_executable(omaroll_hostile_media_tests tests/tst_hostile_media.cpp)
  target_link_libraries(omaroll_hostile_media_tests PRIVATE omaroll_core Qt6::Multimedia Qt6::Test)
  add_test(NAME omaroll_hostile_media_tests COMMAND omaroll_hostile_media_tests)
  set_tests_properties(omaroll_hostile_media_tests PROPERTIES ENVIRONMENT
    "${omaroll_test_environment};LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan.supp")

  # The UI suite loads the real Main.qml and drives it with synthetic input.
  # The module's files are compiled into the omaroll executable, so a second
  # process cannot import them from there; a qmldir over symlinks to the
  # sources gives the test the same module, always current.
  set(uitest_module ${CMAKE_BINARY_DIR}/uitest-imports/Omaroll)
  file(MAKE_DIRECTORY ${uitest_module})
  set(uitest_qmldir "module Omaroll\n")
  foreach(qml_file IN LISTS OMAROLL_QML_FILES)
    get_filename_component(qml_name ${qml_file} NAME_WE)
    file(CREATE_LINK ${CMAKE_SOURCE_DIR}/${qml_file} ${uitest_module}/${qml_name}.qml SYMBOLIC)
    if(qml_name STREQUAL "ShortcutCatalog" OR qml_name STREQUAL "Osd")
      string(APPEND uitest_qmldir "singleton ")
    endif()
    string(APPEND uitest_qmldir "${qml_name} 1.0 ${qml_name}.qml\n")
  endforeach()
  file(WRITE ${uitest_module}/qmldir "${uitest_qmldir}")

  # Explicitly built/run by the isolated benchmark runner, never a CI timing gate.
  add_executable(omaroll_benchmark_interaction EXCLUDE_FROM_ALL tests/benchmark_interaction.cpp)
  target_link_libraries(omaroll_benchmark_interaction PRIVATE
    omaroll_core Qt6::QuickControls2 Qt6::Multimedia Qt6::Test)
  target_compile_definitions(omaroll_benchmark_interaction PRIVATE
    OMAROLL_QML_IMPORT_PATH="${CMAKE_BINARY_DIR}/uitest-imports")

  qt_add_executable(omaroll_ui_tests tests/tst_ui.cpp)
  # Layout readiness (qWaitForPolish) comes from Qt Quick Test, part of the
  # same Qt Declarative package.
  find_package(Qt6 6.8 REQUIRED COMPONENTS QuickTest)
  target_link_libraries(omaroll_ui_tests PRIVATE omaroll_core Qt6::Multimedia Qt6::QuickControls2 Qt6::QuickTest Qt6::Test)
  target_compile_definitions(omaroll_ui_tests PRIVATE
    OMAROLL_QML_IMPORT_PATH="${CMAKE_BINARY_DIR}/uitest-imports")
  add_test(NAME omaroll_ui_tests COMMAND omaroll_ui_tests)
  # Suppress only documented external process-lifetime allocations.
  set_tests_properties(omaroll_ui_tests PROPERTIES ENVIRONMENT
    "${omaroll_test_environment};LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan.supp")

  # The quick viewer in its own process, so its window never competes with
  # the library's for focus.
  qt_add_executable(omaroll_viewer_tests tests/tst_viewer.cpp)
  target_link_libraries(omaroll_viewer_tests PRIVATE omaroll_core Qt6::Multimedia Qt6::QuickControls2 Qt6::Test)
  target_compile_definitions(omaroll_viewer_tests PRIVATE
    OMAROLL_QML_IMPORT_PATH="${CMAKE_BINARY_DIR}/uitest-imports")
  add_test(NAME omaroll_viewer_tests COMMAND omaroll_viewer_tests)
  set_tests_properties(omaroll_viewer_tests PROPERTIES ENVIRONMENT
    "${omaroll_test_environment};LSAN_OPTIONS=suppressions=${CMAKE_SOURCE_DIR}/tests/lsan.supp")
endif()

option(OMAROLL_FUZZ "Build libFuzzer parser harnesses (Clang only)" OFF)
if(OMAROLL_FUZZ)
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "OMAROLL_FUZZ requires Clang")
  endif()
  target_compile_definitions(omaroll_core PRIVATE OMAROLL_FUZZ)
  target_compile_options(omaroll_core PRIVATE -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
  target_link_options(omaroll_core INTERFACE -fsanitize=fuzzer-no-link,address,undefined)
  set(fuzz_kinds launch ipc matroska pdf image raw subtitles organization query storyboard doctext exifdate hyprland
    jpegexif diagnosis hashcache webp mimedefaults xmp)
  set(kind 0)
  foreach(parser IN LISTS fuzz_kinds)
    math(EXPR kind "${kind} + 1")
    add_executable(fuzz_${parser} tests/fuzz/driver.cpp)
    target_compile_definitions(fuzz_${parser} PRIVATE FUZZ_KIND=${kind} OMAROLL_FUZZ)
    target_compile_options(fuzz_${parser} PRIVATE -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all)
    target_link_options(fuzz_${parser} PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(fuzz_${parser} PRIVATE omaroll_core)
  endforeach()
endif()
