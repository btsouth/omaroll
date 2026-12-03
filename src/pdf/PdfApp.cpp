#include "pdf/PdfApp.h"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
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
  QString tryExec;
  QString program; // Exec's first word, unquoted.
  bool dbusActivatable = false;
};

QMutex testingLock;
std::function<std::optional<Handler>(bool)> testingFind;

// Whether an entry would start this very program: handing a PDF to it would
// hand it straight back, over and over.
bool startsOmaroll(const QString& program) {
  if (program.isEmpty()) return false;
  if (QFileInfo(program).fileName() == u"omaroll") return true;
  const QString resolved = program.startsWith(u'/') ? program : QStandardPaths::findExecutable(program);
  const QString self = QCoreApplication::instance() ? QCoreApplication::applicationFilePath() : QString();
  return !resolved.isEmpty() && !self.isEmpty() &&
         QFileInfo(resolved).canonicalFilePath() == QFileInfo(self).canonicalFilePath();
}

// Whether the program a desktop entry would start is there: TryExec when it
// names one, then Exec's own. An entry left behind by an uninstalled app is
// passed over, as gio itself would refuse it.
bool runnable(const ParsedEntry& parsed) {
  const auto present = [](const QString& program) {
    if (program.isEmpty()) return true;
    return program.startsWith(u'/') ? QFileInfo(program).isExecutable()
                                    : !QStandardPaths::findExecutable(program).isEmpty();
  };
  if (!present(parsed.tryExec)) return false;
  if (parsed.program.isEmpty()) return parsed.dbusActivatable;
  return present(parsed.program);
}

// A desktop file id names its file below applications/, with a hyphen for
// each folder: vendor-reader.desktop may be vendor/reader.desktop.
QString locateEntry(const QString& id) {
  const QString flat = QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                              QStringLiteral("applications/") + id);
  if (!flat.isEmpty()) return flat;
  for (qsizetype at = id.indexOf(u'-'); at > 0; at = id.indexOf(u'-', at + 1)) {
    QString nested = id;
    nested[at] = u'/';
    const QString path = QStandardPaths::locate(QStandardPaths::GenericDataLocation,
                                                QStringLiteral("applications/") + nested);
    if (!path.isEmpty()) return path;
  }
  return {};
}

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
    else if (key == u"TryExec") parsed.tryExec = value;
    else if (key == u"DBusActivatable") parsed.dbusActivatable = value == u"true";
    else if (key == u"Exec") {
      const QString first = value.section(u' ', 0, 0, QString::SectionSkipEmpty);
      parsed.program = first.size() >= 2 && first.startsWith(u'"') && first.endsWith(u'"')
                           ? first.mid(1, first.size() - 2) : first;
    }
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

void setFindForTesting(std::function<std::optional<Handler>(bool)> find) {
  const QMutexLocker locked(&testingLock);
  testingFind = std::move(find);
}

std::optional<Handler> find(bool useUserDefault) {
  {
    const QMutexLocker locked(&testingLock);
    if (testingFind) return testingFind(useUserDefault);
  }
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
    const QString path = locateEntry(id);
    if (path.isEmpty()) continue;
    const ParsedEntry parsed = parseEntry(readSmall(path));
    if (!runnable(parsed) || startsOmaroll(parsed.program)) continue;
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
  // The app inherits gio's descriptors and outlives it: no pipes to hold open.
  process.setStandardInputFile(QProcess::nullDevice());
  process.setStandardOutputFile(QProcess::nullDevice());
  process.setStandardErrorFile(QProcess::nullDevice());
  process.start();
  if (!process.waitForStarted(5000)) return false;
  // gio exits once the app is started, or D-Bus activation answers. One that
  // is still waiting after this long is taken as started: opening the PDF a
  // second time would be worse than a slow first window.
  if (!process.waitForFinished(15000)) return true;
  return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
}

} // namespace PdfApp
