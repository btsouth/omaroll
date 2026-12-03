#include "pdf/PdfApp.h"

#include <QFile>
#include <QProcess>
#include <QStandardPaths>

namespace PdfApp {
namespace {

const QString kOmaroll = QStringLiteral("io.github.tsouth89.omaroll.desktop");

// Document viewers people install for PDFs, tried after the user's and
// Omarchy's choice and before anything else that merely accepts a PDF (the
// cache lists browsers and office suites first, alphabetically).
const QStringList kViewers = {
    QStringLiteral("org.gnome.Papers.desktop"),
    QStringLiteral("org.gnome.Evince.desktop"),
    QStringLiteral("org.kde.okular.desktop"),
    QStringLiteral("org.pwmt.zathura-pdf-mupdf.desktop"),
    QStringLiteral("org.pwmt.zathura-pdf-poppler.desktop"),
    QStringLiteral("org.pwmt.zathura.desktop"),
    QStringLiteral("atril.desktop"),
    QStringLiteral("xreader.desktop"),
    QStringLiteral("com.github.junrrein.PDFSlicer.desktop"),
    QStringLiteral("qpdfview.desktop"),
    QStringLiteral("mupdf.desktop"),
};

// Omarchy's own list of default apps, which names Papers for PDFs.
const QStringList kOmarchyDefaults = {
    QStringLiteral("/usr/share/omarchy/default/applications/mimeapps.list"),
};

QString readSmall(const QString& path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return {};
  // Desktop files and MIME caches are small; a huge one is not read whole.
  return QString::fromUtf8(file.read(1024 * 1024));
}

QString queryDefault() {
  QProcess process;
  process.start(QStringLiteral("xdg-mime"), {QStringLiteral("query"), QStringLiteral("default"), kPdfType});
  if (!process.waitForFinished(5000)) {
    process.kill();
    process.waitForFinished();
    return {};
  }
  if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) return {};
  return QString::fromUtf8(process.readAllStandardOutput()).trimmed();
}

struct ParsedEntry {
  Entry entry;
  bool application = false;
  bool hidden = false;
};

ParsedEntry parseEntry(const QString& text) {
  ParsedEntry parsed;
  bool inEntry = false;
  bool noDisplay = false;
  for (QString line : text.split(u'\n')) {
    line = line.trimmed();
    if (line.isEmpty() || line.startsWith(u'#')) continue;
    if (line.startsWith(u'[')) {
      inEntry = line == u"[Desktop Entry]";
      continue;
    }
    if (!inEntry) continue;
    const qsizetype equals = line.indexOf(u'=');
    if (equals <= 0) continue;
    const QString key = line.left(equals).trimmed();
    const QString value = line.mid(equals + 1).trimmed();
    if (key == u"Name" && parsed.entry.name.isEmpty()) parsed.entry.name = value;
    else if (key == u"Type") parsed.application = value == u"Application";
    else if (key == u"Hidden") parsed.hidden = value == u"true";
    else if (key == u"NoDisplay") noDisplay = value == u"true";
  }
  parsed.entry.offered = parsed.application && !parsed.hidden && !noDisplay;
  return parsed;
}

} // namespace

Entry readEntry(const QString& text) { return parseEntry(text).entry; }

QStringList handlersIn(const QString& text, const QString& section) {
  QStringList result;
  bool inSection = false;
  const QString header = u'[' + section + u']';
  for (QString line : text.split(u'\n')) {
    line = line.trimmed();
    if (line.startsWith(u'[')) {
      inSection = line == header;
      continue;
    }
    if (!inSection) continue;
    const qsizetype equals = line.indexOf(u'=');
    if (equals <= 0 || line.left(equals).trimmed() != kPdfType) continue;
    for (const QString& id : line.mid(equals + 1).split(u';', Qt::SkipEmptyParts)) {
      const QString trimmed = id.trimmed();
      if (!trimmed.isEmpty() && !result.contains(trimmed)) result.append(trimmed);
    }
  }
  return result;
}

QStringList candidates(const QString& userDefault, const QString& omarchyDefault,
                       const QStringList& installed) {
  QStringList result;
  const auto add = [&result](const QString& id) {
    if (!id.isEmpty() && id != kOmaroll && id.endsWith(u".desktop") && !id.contains(u'/')
        && !result.contains(id)) {
      result.append(id);
    }
  };
  add(userDefault);
  add(omarchyDefault);
  for (const QString& id : kViewers) {
    if (installed.contains(id)) add(id);
  }
  for (const QString& id : installed) add(id);
  return result;
}

std::optional<Handler> find(bool useUserDefault) {
  const QString userDefault = useUserDefault ? queryDefault() : QString();
  QString omarchyDefault;
  for (const QString& list : kOmarchyDefaults) {
    const QStringList listed = handlersIn(readSmall(list), QStringLiteral("Default Applications"));
    if (!listed.isEmpty()) {
      omarchyDefault = listed.first();
      break;
    }
  }
  QStringList installed;
  for (const QString& dir : QStandardPaths::standardLocations(QStandardPaths::GenericDataLocation)) {
    for (const QString& id : handlersIn(readSmall(dir + QStringLiteral("/applications/mimeinfo.cache")),
                                        QStringLiteral("MIME Cache"))) {
      if (!installed.contains(id)) installed.append(id);
    }
  }
  for (const QString& id : candidates(userDefault, omarchyDefault, installed)) {
    const QString path = QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                                QStringLiteral("applications/") + id);
    if (path.isEmpty()) continue;
    const ParsedEntry parsed = parseEntry(readSmall(path));
    // An app the user picked as the default is used even when it hides
    // itself from menus; the rest have to be apps meant to be offered.
    const bool usable = id == userDefault ? parsed.application && !parsed.hidden
                                          : parsed.entry.offered;
    if (!usable) continue;
    return Handler{id, path, parsed.entry.name.isEmpty() ? id.chopped(8) : parsed.entry.name};
  }
  return std::nullopt;
}

bool launch(const Handler& handler, const QStringList& paths,
            const QProcessEnvironment& environment) {
  const QString gio = QStandardPaths::findExecutable(QStringLiteral("gio"));
  if (gio.isEmpty() || handler.path.isEmpty() || paths.isEmpty()) return false;
  QProcess process;
  process.setProgram(gio);
  process.setArguments(QStringList{QStringLiteral("launch"), handler.path} + paths);
  process.setProcessEnvironment(environment);
  process.setStandardInputFile(QProcess::nullDevice());
  return process.startDetached();
}

} // namespace PdfApp
