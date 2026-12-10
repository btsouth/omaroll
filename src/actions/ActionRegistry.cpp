#include "app/ShortcutTable.h"
#include "actions/ActionRegistry.h"

#include "actions/ActionLauncher.h"
#include "app/VideoPlayback.h"
#include "edit/ImageEditor.h"
#include "sources/CameraRaw.h"
#include "sources/CaptureLocations.h"
#include "sources/FileVersion.h"

#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QMimeDatabase>
#include <QProcess>
#include <QTimer>
#include <algorithm>
#include <initializer_list>
#include <QStandardPaths>
#include <QVariantMap>
#include <QtConcurrent>
#include <memory>

using namespace Qt::StringLiterals;

namespace {

// The languages Omasnap and omarchy-capture-text read.
QString ocrLanguages() { return CaptureLocations::ocrLanguages(); }

} // namespace

namespace {

// The first of |programs| on PATH, or the first one, so a missing tool
// still names the one Omarchy ships in its install hint.
QString firstInstalled(std::initializer_list<QString> programs) {
  for (const QString& program : programs) {
    if (!QStandardPaths::findExecutable(program).isEmpty()) return program;
  }
  return *programs.begin();
}

ActionRegistry::Definition annotateRow() {
  using Media = ActionRegistry::Media;
  const QString configured = qEnvironmentVariable("OMARCHY_SCREENSHOT_EDITOR");
  if (!configured.isEmpty() && configured != u"tensaku-edit"_s) {
    return {.id = u"annotate"_s,
            .label = u"Annotate"_s,
            .program = configured,
            .arguments = {u"{path}"_s},
            .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("annotate")),
            .packageHint = QFileInfo(configured).fileName(),
            .media = Media::Still,
            .raws = false};
  }
  // Omasnap is Omarchy's editor now: it opens the picture and saves what is
  // drawn as a new PNG in ~/Pictures/Screenshots, never over the source.
  if (firstInstalled({u"omasnap"_s, u"tensaku"_s}) == u"omasnap"_s) {
    return {.id = u"annotate"_s,
            .label = u"Annotate"_s,
            .program = u"omasnap"_s,
            .arguments = {u"--file"_s, u"{path}"_s},
            .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("annotate")),
            .packageHint = u"omasnap"_s,
            .media = Media::Still,
            .raws = false};
  }
  // Tensaku, where an older system still has it. tensaku-edit, Omarchy's old
  // wrapper, saved over the input, so this calls tensaku itself with the
  // wrapper's flags and a new output name.
  return {.id = u"annotate"_s,
          .label = u"Annotate"_s,
          .program = u"tensaku"_s,
          .arguments = {u"--filename"_s, u"{path}"_s, u"--output-filename"_s,
                        u"{dir}/{stem}-annotated.png"_s, u"--actions-on-enter"_s,
                        u"save-to-clipboard"_s, u"--save-after-copy"_s, u"--copy-command"_s,
                        u"wl-copy"_s},
          .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("annotate")),
          .packageHint = u"tensaku"_s,
          .media = Media::Still,
          .raws = false};
}

// Whether this Omarchy ships Omaview (4.6 on), so a missing viewer names the
// package this system can install.
bool omarchyShipsOmaview() {
  const QString root = qEnvironmentVariable("OMARCHY_PATH", u"/usr/share/omarchy"_s);
  QFile defaults(root + u"/default/applications/mimeapps.list"_s);
  return defaults.open(QIODevice::ReadOnly) && defaults.read(256 * 1024).contains("omaview.desktop");
}

// Omarchy's own viewer at full size: Omaview since Omarchy 4.6, imv before.
// Omaview whenever it is installed; with neither, the hint names the one this
// system can install.
ActionRegistry::Definition viewRow() {
  using Media = ActionRegistry::Media;
  const bool omaview = !QStandardPaths::findExecutable(u"omaview"_s).isEmpty();
  const bool imv = !QStandardPaths::findExecutable(u"imv"_s).isEmpty();
  const QString viewer = omaview || (!imv && omarchyShipsOmaview()) ? u"omaview"_s : u"imv"_s;
  if (viewer == u"omaview"_s) {
    return {.id = u"view"_s,
            .label = u"Open in Media Viewer"_s,
            .program = u"omaview"_s,
            .arguments = {u"open"_s, u"{path}"_s},
            .packageHint = u"omaview"_s,
            .media = Media::Still,
            .raws = false};
  }
  return {.id = u"view"_s,
          .label = u"View full size"_s,
          .program = u"imv"_s,
          .arguments = {u"{path}"_s},
          .packageHint = u"imv"_s,
          .media = Media::Still,
          .raws = false};
}

ActionRegistry::Definition sendRow() {
  using Media = ActionRegistry::Media;
  if (!QStandardPaths::findExecutable(u"omarchy-menu-share"_s).isEmpty()) {
    return {.id = u"send"_s,
            .label = u"Send with LocalSend"_s,
            .program = u"omarchy-menu-share"_s,
            .arguments = {u"file"_s, u"{path}"_s},
            .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("send")),
            .packageHint = u"localsend"_s,
            .media = Media::Any,
            .batch = true};
  }
  return {.id = u"send"_s,
          .label = u"Send with LocalSend"_s,
          .program = u"localsend"_s,
          .arguments = {u"--headless"_s, u"send"_s, u"{path}"_s},
          .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("send")),
          .packageHint = u"localsend"_s,
          .media = Media::Any,
          .batch = true};
}

// omarchy-tailscale-send needs a machine first; TailscalePeers supplies the
// list and QML the choice, then {machine} is filled in here. Without Omarchy,
// the same Taildrop copy the house script performs.
ActionRegistry::Definition tailscaleRow() {
  using Media = ActionRegistry::Media;
  if (!QStandardPaths::findExecutable(u"omarchy-tailscale-send"_s).isEmpty()) {
    return {.id = u"tailscale"_s,
            .label = u"Send to a machine"_s,
            .program = u"omarchy-tailscale-send"_s,
            .arguments = {u"{machine}"_s, u"{path}"_s},
            .packageHint = u"tailscale"_s,
            .media = Media::Any,
            .batch = true};
  }
  return {.id = u"tailscale"_s,
          .label = u"Send to a machine"_s,
          .program = u"tailscale"_s,
          .arguments = {u"file"_s, u"cp"_s, u"--update-interval=0"_s, u"--"_s, u"{path}"_s,
                        u"{machine}:"_s},
          .packageHint = u"tailscale"_s,
          .media = Media::Any,
          .batch = true};
}

// Native: the requesting window routes to the shared editor preferences and
// owns the chooser. This remains usable even when no developer is installed.
ActionRegistry::Definition developRow() {
  return {.id = u"develop"_s,
          .label = u"Open in RAW editor"_s,
          .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("develop")),
          .media = ActionRegistry::Media::Raw};
}

} // namespace

std::vector<ActionRegistry::Definition> ActionRegistry::buildTable() {
  using enum Media;
  using enum Result;

  return {
      // --- Recordings and videos ------------------------------------------
      {.id = u"trim"_s,
       .label = u"Trim"_s,
       .program = u"omacut"_s,
       .arguments = {u"{path}"_s},
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("trim")),
       .packageHint = u"omacut"_s,
       .media = Moving,
       .primary = true},

      {.id = u"play"_s,
       .label = u"Open in mpv"_s,
       .program = u"mpv"_s,
       .arguments = {u"--start={seek}"_s, u"--"_s, u"{path}"_s},
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("play")),
       .packageHint = u"mpv"_s,
       .media = Moving},

      // The viewer supplies both the precise seek time and a filename-safe
      // version of it. One still is written beside the recording and tracked
      // like every other generated output.
      {.id = u"frame"_s,
       .label = u"Save current frame"_s,
       .program = u"ffmpeg"_s,
       .arguments = {u"-hide_banner"_s, u"-loglevel"_s, u"error"_s, u"-ss"_s, u"{seek}"_s, u"-i"_s,
                     u"{path}"_s, u"-frames:v"_s, u"1"_s, u"-update"_s, u"1"_s,
                     u"{dir}/{stem}-frame-{frame}.png"_s},
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("frame")),
       .packageHint = u"ffmpeg"_s,
       .media = Moving,
       .output = u"{stem}-frame-{frame}.png"_s},

      // omarchy-transcode already does mp4 and gif at fixed rungs, so omaroll
      // writes no ffmpeg invocations of its own. It notifies on completion.
      {.id = u"gif"_s,
       .label = u"Clip to GIF"_s,
       .program = u"omarchy-transcode"_s,
       .arguments = {u"{path}"_s, u"gif"_s, u"720p"_s},
       .packageHint = u"Omarchy"_s,
       .media = Moving,
       .visible = false,
       .output = u"{stem}-720p.gif"_s},

      {.id = u"shrink"_s,
       .label = u"Resize to 1080p"_s,
       .program = u"omarchy-transcode"_s,
       .arguments = {u"{path}"_s, u"mp4"_s, u"1080p"_s},
       .packageHint = u"Omarchy"_s,
       .media = Moving,
       .visible = false,
       .output = u"{stem}-1080p.mp4"_s},

      // --- Screenshots and pictures ---------------------------------------
      // A dependency-free background picker. Richer framing uses Omaframe.
      {.id = u"matte"_s,
       .label = u"Add background"_s,
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("matte")),
       .media = Still,
       .primary = true},

      // Native: a quick, non-destructive correction saved as a copy beside the
      // original. Nothing on Omarchy offers crop/rotate/resize without opening
      // a full editor over the file.
      {.id = u"corrections"_s,
       .label = u"Crop, rotate, resize"_s,
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("corrections")),
       .media = Still,
       .raws = false},

      // Native: the same rotate/flip/resize over a whole selection, each as a
      // copy. QML gathers the checked files.
      {.id = u"correctionsbatch"_s,
       .label = u"Correct a selection"_s,
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("correctionsbatch")),
       .media = Still,
       .raws = false},

      // Native: side-by-side comparison with synchronized zoom. QML gathers
      // the selection, or the open picture's duplicate/similar set.
      {.id = u"compare"_s,
       .label = u"Compare side by side"_s,
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("compare")),
       .media = Still},

      // Native: the similar review narrowed to the set holding this picture.
      {.id = u"similar"_s,
       .label = u"Find similar pictures"_s,
       .media = Still},

      // OMARCHY_SCREENSHOT_EDITOR, which older Omarchy set and Omaroll still
      // honours as its own override, gets the bare path; otherwise Omasnap.
      annotateRow(),

      // Omaframe accepts an existing image and opens the same annotation,
      // border and finish controls used for screenshots. It exports a new
      // PNG; the handoff does not ask it to overwrite the source.
      {.id = u"omaframe"_s,
       .label = u"Open in Omaframe"_s,
       .program = u"omaframe"_s,
       .arguments = {u"{path}"_s},
       .packageHint = u"omaframe"_s,
       .media = Still,
       .raws = false},

      // Same tesseract invocation omarchy-capture-text uses, minus its
      // single-block page mode: a whole screenshot has many blocks.
      {.id = u"ocr"_s,
       .label = u"Extract text"_s,
       .program = u"tesseract"_s,
       .arguments = {u"{path}"_s, u"stdout"_s, u"--oem"_s, u"1"_s, u"-l"_s, ocrLanguages(),
                     u"--dpi"_s, u"300"_s, u"-c"_s, u"preserve_interword_spaces=1"_s},
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("ocr")),
       .packageHint = u"tesseract"_s,
       .media = Still,
       .raws = false,
       .result = TextToClipboard,
       .nothingFound = u"No text found"_s},

      // QR codes only, as omarchy-capture-qr does: dense screen content
      // false-positives as a barcode otherwise. Decoded values are routinely
      // secrets (otpauth:// setup codes), so they go to the clipboard marked
      // sensitive and nowhere else.
      {.id = u"qr"_s,
       .label = u"Copy QR content"_s,
       .program = u"zbarimg"_s,
       .arguments = {u"-q"_s, u"--raw"_s, u"-Sdisable"_s, u"-Sqrcode.enable"_s, u"{path}"_s},
       .packageHint = u"zbar"_s,
       .media = Still,
       .raws = false,
       .result = SecretToClipboard,
       .confirmation = u"QR code copied to clipboard"_s,
       .nothingFound = u"No QR code found"_s},

      {.id = u"edit"_s,
       .label = u"Edit in Pinta"_s,
       .program = u"pinta"_s,
       .arguments = {u"{path}"_s},
       .packageHint = u"pinta"_s,
       .media = Still,
       .raws = false},

      viewRow(),

      // Omarchy owns applying and persisting the current background. Keep the
      // library read-only and hand it the original path unchanged.
      {.id = u"background"_s,
       .label = u"Set as background"_s,
       .program = u"omarchy-theme-bg-set"_s,
       .arguments = {u"{path}"_s},
       .packageHint = u"Omarchy"_s,
       .media = Background,
       .raws = false,
       .confirmation = u"Set as current background"_s},

      {.id = u"convert"_s,
       .label = u"Convert to JPEG"_s,
       .program = u"omarchy-transcode"_s,
       .arguments = {u"{path}"_s, u"jpg"_s, u"medium"_s},
       .packageHint = u"Omarchy"_s,
       .media = Still,
       .visible = false,
       .output = u"{stem}-medium.jpg"_s},

      // One UI row exposes every format and size the house transcoder owns.
      // The sheet fills the two placeholders, for one file or a selection.
      {.id = u"export"_s,
       .label = u"Convert / resize"_s,
       .program = u"omarchy-transcode"_s,
       .arguments = {u"{path}"_s, u"{format}"_s, u"{resolution}"_s},
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("export")),
       .packageHint = u"Omarchy"_s,
       .media = Visual,
       .output = u"{stem}-{resolution}.{format}"_s},

      developRow(),
      {.id = u"choose-editor"_s,
       .label = u"Choose RAW editor…"_s,
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("choose-editor")),
       .media = Raw},

      // --- Anything -------------------------------------------------------
      // The launcher hands PDFs to the document viewer (PdfApp.h); the row
      // is named after it and is there only while one is installed.
      {.id = u"open-document"_s,
       .label = u"Open in document viewer"_s,
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("open-document")),
       .media = Document,
       .primary = true},

      // The launcher handles this one: the house helper on Omarchy, plain
      // wl-copy elsewhere, so the row is available on both.
      {.id = u"copy"_s,
       .label = u"Copy image"_s,
       .program = u"wl-copy"_s,
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("copy")),
       .packageHint = u"wl-clipboard"_s,
       .media = Any,
       .result = CopyFile},

      // The same path the Share menu and the Nautilus extension take: LocalSend
      // in headless send mode, which opens straight onto the device picker.
      sendRow(),

      // Taildrop to one of the user's own machines. No shortcut: the sheet
      // that picks the machine is the step, and S stays LocalSend.
      tailscaleRow(),

      // CUPS prints the file as it is: a whole PDF, or a picture on a page.
      // A missing lp greys the row out rather than hiding it.
      {.id = u"print"_s,
       .label = u"Print"_s,
       .program = u"lp"_s,
       .arguments = {u"{path}"_s},
       .packageHint = u"cups"_s,
       .media = Printable,
       .raws = false,
       .result = Submission,
       .confirmation = u"Print job submitted"_s},

      {.id = u"files"_s,
       .label = u"Show in file manager"_s,
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("files"))},

      {.id = u"open-with"_s,
       .label = u"Open with…"_s,
       .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("open-with"))},

      // Native: QML owns these.
      {.id = u"rename"_s, .label = u"Rename"_s, .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("rename"))},
      {.id = u"favorite"_s, .label = u"Favourite"_s, .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("favorite"))},
      {.id = u"hide"_s, .label = u"Hide"_s, .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("hide"))},
      {.id = u"trash"_s, .label = u"Move to Trash"_s, .shortcut = ShortcutTable::hint(QStringLiteral("library"), QStringLiteral("trash"))},
  };
}

ActionRegistry::ActionRegistry(ActionLauncher* launcher, QObject* parent)
    : QObject(parent), m_launcher(launcher), m_definitions(buildTable()) {
  for (size_t i = 0; i < m_definitions.size(); ++i) {
    if (m_definitions[i].id == u"annotate"_s) m_annotateIndex = i;
    else if (m_definitions[i].id == u"view"_s) m_viewIndex = i;
  }
}

void ActionRegistry::probeThenLaunch(const Definition& definition, const QStringList& arguments,
                                     const QString& output) {
  // A >0-byte file is not proof the transcode finished: the fire-and-forget
  // era could die mid-write and leave a truncated mp4 that then blocked every
  // retry as "already done". ffprobe reads the container the way any player
  // would; it ships with the ffmpeg omarchy-transcode needs anyway. When it
  // is somehow absent, trust the file rather than re-transcoding on a guess.
  const QString ffprobe = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
  if (ffprobe.isEmpty()) {
    m_launcher->revealExisting(output);
    return;
  }

  m_probingOutputs.insert(output);
  const QString originalVersion = FileVersion::key(output);

  // Off the event loop: a probe of a large file on a slow disk can take
  // seconds, and the window has to stay live while it decides.
  auto* probe = new QProcess(this);
  auto* timeout = new QTimer(probe);
  timeout->setSingleShot(true);
  timeout->setInterval(4000);
  connect(timeout, &QTimer::timeout, probe, &QProcess::kill);

  connect(probe, &QProcess::finished, this,
          [this, probe, definition, arguments, output, originalVersion](int exitCode, QProcess::ExitStatus status) {
            probe->deleteLater();
            m_probingOutputs.remove(output);
            // Another action or application may have replaced this file
            // while the asynchronous probe was running.
            const QFileInfo now(output);
            if (m_launcher->isPending(output) || now.isSymLink() ||
                FileVersion::key(output) != originalVersion) {
              m_launcher->report(u"Output changed while checking %1; try again"_s.arg(now.fileName()));
              return;
            }
            // A probe that had to be killed says nothing about the file; trust
            // it, as a missing ffprobe does, rather than throw away a good one.
            const bool killed = status != QProcess::NormalExit;
            const bool complete =
                killed || (exitCode == 0 && probe->readAllStandardError().trimmed().isEmpty());
            if (complete) {
              // Shown, not just mentioned: the viewer opens on the file,
              // because "already done" with nothing to look at reads as
              // nothing happening.
              m_launcher->revealExisting(output);
              return;
            }
            if (!m_launcher->moveToTrash(output)) return;
            m_launcher->report(u"Moved incomplete %1 to Trash and exporting again"_s.arg(now.fileName()));
            launch(definition, arguments, output);
          });
  connect(probe, &QProcess::errorOccurred, this,
          [this, probe, output, originalVersion](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) {
              return;
            }
            probe->deleteLater();
            m_probingOutputs.remove(output);
            if (m_launcher->isPending(output) || QFileInfo(output).isSymLink() ||
                FileVersion::key(output) != originalVersion) {
              m_launcher->report(u"Output changed while checking %1; try again"_s.arg(QFileInfo(output).fileName()));
              return;
            }
            m_launcher->revealExisting(output);
          });

  probe->start(ffprobe, {u"-v"_s, u"error"_s, output});
  timeout->start();
}

bool ActionRegistry::isBackgroundVideo(const QString& path) {
  static const QStringList suffixes = {u"mp4"_s, u"m4v"_s, u"mov"_s,
                                       u"webm"_s, u"mkv"_s, u"avi"_s};
  return suffixes.contains(QFileInfo(path).suffix(), Qt::CaseInsensitive);
}

bool ActionRegistry::applies(const Definition& definition, bool video, bool document,
                             const QString& path) {
  const bool raw = !path.isEmpty() && CameraRaw::isRawFile(path);
  if (raw && !definition.raws) {
    return false;
  }
  switch (definition.media) {
  case Media::Still:
    return !video && !document;
  case Media::Moving:
    return video && !document;
  case Media::Document:
    return document;
  case Media::Visual:
    return !document;
  case Media::Printable:
    // Pictures and documents print; a video does not.
    return !video;
  case Media::Raw:
    return raw && !video && !document;
  case Media::Background:
    return !document && (!video || isBackgroundVideo(path));
  case Media::Any:
    return true;
  }
  return false;
}

void ActionRegistry::refreshAlternative(size_t index) const {
  if (index >= m_definitions.size()) return;
  Definition& definition = m_definitions[index];
  if (!QStandardPaths::findExecutable(definition.program).isEmpty()) return;
  // Assigned in place, so a pointer find() handed out stays valid.
  definition = definition.id == u"annotate"_s ? annotateRow() : viewRow();
}

void ActionRegistry::refreshAlternatives() const {
  refreshAlternative(m_annotateIndex);
  refreshAlternative(m_viewIndex);
}

const ActionRegistry::Definition* ActionRegistry::find(const QString& id) const {
  if (id == u"annotate"_s) refreshAlternative(m_annotateIndex);
  else if (id == u"view"_s) refreshAlternative(m_viewIndex);
  for (const Definition& definition : m_definitions) {
    if (definition.id == id) {
      return &definition;
    }
  }
  return nullptr;
}

bool ActionRegistry::isNative(const QString& id) const {
  const Definition* definition = find(id);
  return definition && definition->program.isEmpty();
}

bool ActionRegistry::appliesTo(const QString& id, bool video) const {
  return appliesToKind(id, video, false);
}

bool ActionRegistry::appliesToKind(const QString& id, bool video, bool document,
                                   const QString& path) const {
  const Definition* definition = find(id);
  return definition && applies(*definition, video, document, path);
}

QString ActionRegistry::primaryActionFor(bool video) const {
  return primaryActionForKind(video, false);
}

QString ActionRegistry::primaryActionForKind(bool video, bool document) const {
  for (const Definition& definition : m_definitions) {
    if (definition.primary && applies(definition, video, document)) {
      return definition.id;
    }
  }
  return u"open"_s;
}

QVariantList ActionRegistry::actionsFor(bool video) const { return actionsForKind(video, false); }

QVariantList ActionRegistry::actionsForKind(bool video, bool document,
                                            const QString& path) const {
  static const QStringList common = {u"copy"_s, u"files"_s, u"open-with"_s, u"print"_s, u"open-document"_s};
  static const QStringList editing = {u"omaframe"_s, u"corrections"_s, u"correctionsbatch"_s,
      u"matte"_s, u"compare"_s, u"export"_s, u"trim"_s, u"frame"_s};
  static const QStringList organization = {u"similar"_s, u"rename"_s, u"favorite"_s, u"hide"_s,
                                           u"trash"_s};
  QVariantList rows;
  rows.reserve(static_cast<qsizetype>(m_definitions.size()));
  QString mime;
  if (!path.isEmpty() && !video && !document) {
    mime = ActionLauncher::mimeTypeFor(path);
  }
  refreshAlternatives();
  for (const Definition& definition : m_definitions) {
    if (!definition.visible || !applies(definition, video, document, path)) {
      continue;
    }

    const bool native = definition.program.isEmpty();
    QVariantMap row;
    row[u"id"_s] = definition.id;
    row[u"label"_s] = definition.id == u"copy"_s
        && (video || document || (!mime.isEmpty() && mime != u"image/png"_s && mime != u"image/jpeg"_s))
        ? u"Copy file"_s : definition.label;
    if (definition.id == u"open-document"_s && m_launcher && !m_launcher->documentApp().isEmpty()) {
      row[u"label"_s] = u"Open in %1"_s.arg(m_launcher->documentApp());
    }
    const qsizetype commonIndex = common.indexOf(definition.id);
    const qsizetype editingIndex = commonIndex < 0 ? editing.indexOf(definition.id) : -1;
    const qsizetype orgIndex = commonIndex < 0 && editingIndex < 0
        ? organization.indexOf(definition.id) : -1;
    row[u"group"_s] = commonIndex >= 0 ? u"File"_s
        : editingIndex >= 0 ? u"Edit and finish"_s
        : orgIndex >= 0 ? u"Organize"_s : u"Tools and sharing"_s;
    row[u"order"_s] = commonIndex >= 0 ? static_cast<int>(commonIndex)
        : editingIndex >= 0 ? 100 + static_cast<int>(editingIndex)
        : orgIndex >= 0 ? 300 + static_cast<int>(orgIndex) : 200;
    row[u"shortcut"_s] = definition.shortcut;
    row[u"primary"_s] = definition.primary;
    row[u"native"_s] = native;
    row[u"available"_s] = available(definition);
    row[u"hint"_s] = definition.packageHint;
    rows.append(row);
  }
  std::stable_sort(rows.begin(), rows.end(), [](const QVariant& a, const QVariant& b) {
    return a.toMap().value(u"order"_s).toInt() < b.toMap().value(u"order"_s).toInt();
  });
  return rows;
}

bool ActionRegistry::runBatch(const QString& id, const QStringList& paths) {
  return runBatchWith(id, {}, paths);
}

bool ActionRegistry::runBatchWith(const QString& id, const QVariantMap& placeholders,
                                  const QStringList& paths) {
  if (paths.isEmpty()) {
    return false;
  }
  const Definition* definition = find(id);
  if (paths.size() > 1 && !(definition && definition->batch)) {
    bool all = true;
    for (const QString& path : paths) {
      all = run(id, QStringList {path}, placeholders) && all;
    }
    return all;
  }
  return run(id, paths, placeholders);
}

bool ActionRegistry::available(const Definition& definition) const {
  if (definition.id == u"open-document"_s) {
    return m_launcher && !m_launcher->documentApp().isEmpty();
  }
  return definition.program.isEmpty() ||
         (m_launcher && m_launcher->handlerAvailable(definition.program));
}

bool ActionRegistry::available(const QString& id) const {
  const Definition* definition = find(id);
  return definition && available(*definition);
}

QString ActionRegistry::shortcutFor(const QString& id) const {
  const Definition* definition = find(id);
  return definition ? definition->shortcut : QString();
}

QString ActionRegistry::labelFor(const QString& id) const {
  const Definition* definition = find(id);
  return definition ? definition->label : QString();
}

bool ActionRegistry::run(const QString& id, const QString& path) {
  return run(id, QStringList {path});
}

bool ActionRegistry::run(const QString& id, const QStringList& paths,
                         const QVariantMap& placeholders) {
  const Definition* definition = find(id);
  if (!definition || !m_launcher || paths.isEmpty()) {
    return false;
  }
  if (id == u"files"_s) return m_launcher->showInFolder(paths.first());
  if (id == u"open-with"_s) return m_launcher->openWith(paths.first());
  if (id == u"open-document"_s) return m_launcher->openDocuments(paths);
  if (definition->program.isEmpty()) return false;

  if (definition->media == Media::Raw) {
    for (const QString& path : paths) {
      if (!CameraRaw::isRawFile(path)) return false;
    }
  }

  const QFileInfo first(paths.first());
  const auto expand = [&first, &placeholders](QString argument) {
    argument.replace(u"{dir}"_s, first.absolutePath());
    argument.replace(u"{stem}"_s, first.completeBaseName());
    for (auto it = placeholders.cbegin(); it != placeholders.cend(); ++it) {
      argument.replace(QLatin1Char('{') + it.key() + QLatin1Char('}'), it.value().toString());
    }
    argument.replace(u"{seek}"_s, u"0"_s);
    return argument;
  };

  QStringList arguments;
  arguments.reserve(definition->arguments.size() + paths.size());
  for (const QString& argument : definition->arguments) {
    if (argument == u"{path}"_s) {
      arguments.append(paths);
    } else if (argument == u"{mime}"_s) {
      arguments.append(ActionLauncher::mimeTypeFor(paths.first()));
    } else {
      arguments.append(expand(argument));
    }
  }

  switch (definition->result) {
  case Result::CopyFile:
    return m_launcher->copyFile(paths.first());
  case Result::TextToClipboard:
  case Result::SecretToClipboard:
    return m_launcher->captureTextToClipboard(definition->program, arguments,
                                              definition->packageHint,
                                              definition->result == Result::SecretToClipboard,
                                              definition->confirmation, definition->nothingFound);
  case Result::Submission:
  case Result::Launch:
    break;
  }

  QString output;
  if (!definition->output.isEmpty()) {
    output = first.absolutePath() + QLatin1Char('/') + expand(definition->output);
    if (m_launcher->isPending(output) || m_probingOutputs.contains(output)) {
      m_launcher->report(u"Still working on %1"_s.arg(QFileInfo(output).fileName()));
      return true;
    }
    const QFileInfo existing(output);
    if (existing.isSymLink()) {
      emit m_launcher->failed(u"Output %1 is a symbolic link. Move or rename it before exporting again"_s
                                  .arg(existing.fileName()));
      return false;
    }
    if (existing.exists()) {
      if (existing.size() > 0) {
        probeThenLaunch(*definition, arguments, output);
        return true;
      }
      if (!m_launcher->moveToTrash(output)) return false;
      m_launcher->report(u"Moved incomplete %1 to Trash and exporting again"_s.arg(existing.fileName()));
    }
  }

  return launch(*definition, arguments, output);
}

bool ActionRegistry::launch(const Definition& definition, const QStringList& arguments,
                            const QString& output) {
  if (definition.id == u"tailscale"_s) {
    const QString executable = QStandardPaths::findExecutable(definition.program);
    if (executable.isEmpty()) {
      emit m_launcher->failed(u"%1 is not installed. Install %2"_s.arg(definition.program, definition.packageHint));
      return false;
    }
    auto* process = new QProcess(this);
    process->setProcessEnvironment(externalProcessEnvironment());
    process->setStandardInputFile(QProcess::nullDevice());
    struct SendState { QByteArray error; bool settled = false; };
    auto state = std::make_shared<SendState>();
    const auto drain = [process, state] {
      state->error = (state->error + process->readAllStandardError()).right(4096);
      process->readAllStandardOutput();
    };
    connect(process, &QProcess::readyReadStandardError, this, drain);
    connect(process, &QProcess::readyReadStandardOutput, this, drain);
    const auto finish = [this, process, state, drain](bool success, const QString& detail) {
      if (state->settled) return;
      state->settled = true;
      drain();
      if (success) m_launcher->report(u"Sent files to the selected machine"_s);
      else {
        const QString diagnostics = QString::fromUtf8(state->error).trimmed();
        emit m_launcher->failed(u"Taildrop failed: %1"_s.arg(diagnostics.isEmpty() ? detail : diagnostics));
      }
      process->deleteLater();
    };
    connect(process, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus status) {
      finish(code == 0 && status == QProcess::NormalExit,
             code == 0 && status == QProcess::NormalExit ? QString() : u"The send did not complete"_s);
    });
    connect(process, &QProcess::errorOccurred, this, [process, finish](QProcess::ProcessError error) {
      if (error == QProcess::FailedToStart) finish(false, process->errorString());
    });
    process->start(executable, arguments);
    return !state->settled;
  }
  if (definition.id == u"export"_s && arguments.size() == 3 &&
      ActionLauncher::mimeTypeFor(arguments.first()).startsWith(u"image/"_s)) {
    const QByteArray format = arguments.at(1).toUtf8();
    const QString resolution = arguments.at(2);
    const int edge = resolution == u"high"_s ? 3160 : resolution == u"medium"_s ? 2160
                     : resolution == u"low"_s ? 1080 : 0;
    if ((format != "jpg" && format != "png") || edge == 0) {
      emit m_launcher->failed(u"Unsupported picture export choices"_s);
      return false;
    }
    m_probingOutputs.insert(output);
    auto* probe = new QFutureWatcher<bool>(this);
    connect(probe, &QFutureWatcher<bool>::finished, this,
            [this, probe, definition, arguments, output, format, edge] {
      const bool native = probe->result();
      probe->deleteLater();
      // Only EXIF-oriented or non-sRGB pictures need the native writer;
      // every other picture keeps the installed Omarchy conversion helper.
      if (!native) {
        m_probingOutputs.remove(output);
        m_launcher->runTracked(definition.program, arguments, definition.packageHint, output);
        return;
      }
      emit m_launcher->outputPending(output);
      m_launcher->report(u"Making %1"_s.arg(QFileInfo(output).fileName()));
      auto* watcher = new QFutureWatcher<QVariantMap>(this);
      connect(watcher, &QFutureWatcher<QVariantMap>::finished, this, [this, watcher, output] {
        const QVariantMap result = watcher->result();
        watcher->deleteLater();
        m_probingOutputs.remove(output);
        const QString saved = result.value(u"output"_s).toString();
        if (!saved.isEmpty()) {
          m_launcher->report(u"Saved %1 beside the original"_s.arg(QFileInfo(saved).fileName()));
          m_launcher->copyUris({saved});
        } else emit m_launcher->failed(result.value(u"error"_s).toString());
        emit m_launcher->outputSettled(output, saved == output);
        if (!saved.isEmpty() && saved != output) emit m_launcher->outputSettled(saved, true);
      });
      watcher->setFuture(QtConcurrent::run([source = arguments.first(), output, format, edge] {
        return ImageEditor::exportImage(source, output, format, edge);
      }));
    });
    probe->setFuture(QtConcurrent::run([source = arguments.first()] {
      return ImageEditor::needsNativeExport(source);
    }));
    return true;
  }
  if (!output.isEmpty()) {
    return m_launcher->runTracked(definition.program, arguments, definition.packageHint, output);
  }
  if (definition.result == Result::Submission) {
    return m_launcher->runSubmission(definition.program, arguments, definition.packageHint,
                                     definition.confirmation);
  }
  return m_launcher->runDetached(definition.program, arguments, definition.packageHint,
                                 definition.confirmation);
}
