#pragma once

#include <QProcessEnvironment>

#include <functional>
#include <QString>
#include <QStringList>

#include <optional>

// The app PDFs are read in. Omaroll lists, previews and searches PDFs, and
// hands them to a document viewer (Papers on Omarchy) to be read.
namespace PdfApp {

inline const QString kPdfType = QStringLiteral("application/pdf");

struct Handler {
  QString id;   // Desktop file id, "org.gnome.Papers.desktop".
  QString path; // The desktop file itself.
  QString name; // Its Name, "Document Viewer".
};

// What a desktop entry says about itself: its untranslated Name, and whether
// it is an application meant to be offered (not Hidden or NoDisplay).
struct Entry {
  QString name;
  bool offered = false;
};
[[nodiscard]] Entry readEntry(const QString& text);

// The desktop ids a mimeapps.list or mimeinfo.cache lists for PDFs in
// |section| ("Default Applications", "MIME Cache"), in their order.
[[nodiscard]] QStringList handlersIn(const QString& text, const QString& section);

// Desktop ids to try, best first: the user's default, Omarchy's default, the
// usual document viewers, then whatever else is installed for PDFs. Omaroll
// is never one of them, and no id is listed twice.
[[nodiscard]] QStringList candidates(const QString& userDefault, const QString& omarchyDefault,
                                     const QStringList& installed);

// The installed app to read PDFs in, if any. Asks xdg-mime and reads desktop
// files, so it blocks for a moment: off the GUI thread where it matters.
// Without |userDefault| the xdg-mime default is left out, for choosing a new
// default when Omaroll gives PDFs back.
[[nodiscard]] std::optional<Handler> find(bool userDefault = true);

// Tests answer find() themselves, so a suite never depends on which viewer
// the machine has. An empty function puts the real lookup back.
void setFindForTesting(std::function<std::optional<Handler>(bool userDefault)> find);

// Opens |paths| in |handler| through gio (part of GLib, which Qt itself
// needs), waiting for gio to say whether the app started: a desktop file whose
// program is gone fails here rather than dropping the PDFs. Blocks for as long
// as the app takes to start: off the GUI thread.
bool launch(const Handler& handler, const QStringList& paths,
            const QProcessEnvironment& environment = QProcessEnvironment::systemEnvironment());

} // namespace PdfApp
