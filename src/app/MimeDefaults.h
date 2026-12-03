#pragma once
#include <QFutureWatcher>
#include <QObject>
#include <QStringList>

// Omaroll as the desktop's default for pictures and videos, through xdg-mime.
// --set-default and --unset-default call apply() directly; Settings and the
// empty library use the same calls on a worker, since xdg-mime runs once or
// twice per type and that takes seconds for every picture and video type.
class MimeDefaults final : public QObject {
  Q_OBJECT
  // Whether JPEG pictures and MP4 videos open with Omaroll now, once
  // refresh() has asked. Unknown until then.
  Q_PROPERTY(bool known READ known NOTIFY stateChanged)
  Q_PROPERTY(bool imagesDefault READ imagesDefault NOTIFY stateChanged)
  Q_PROPERTY(bool videosDefault READ videosDefault NOTIFY stateChanged)
  // A change or a check is running.
  Q_PROPERTY(bool busy READ busy NOTIFY stateChanged)
public:
  explicit MimeDefaults(QObject* parent = nullptr);
  ~MimeDefaults() override;
  static QStringList types(const QString &desktopFile, const QString &group);
  // mimeapps.list text: the [Default Applications] line for a type, or empty.
  static QString defaultLine(const QString &text, const QString &type);
  // The text without Omaroll as a handler for the type, in any group but
  // [Removed Associations]. Lines left with no handler are deleted, not
  // blanked. With original, the default line naming only Omaroll becomes that
  // line again instead (less Omaroll, if it names it too); restored says
  // whether that line is in place now, put back here or by an earlier call.
  static QString withoutOmaroll(const QString &text, const QString &type,
                                const QString &original = {}, bool *restored = nullptr);
  // The text without what xdg-mime added around Omaroll's lines: the empty
  // [Default Applications] it appended to a list without one, and the final
  // newline of a list that ended without one.
  static QString withoutAddedStructure(const QString &text, bool hadSection,
                                       bool endedWithNewline);
  // Returns a printable report, including any failures. No UI is required.
  Q_INVOKABLE QString apply(bool unset = false,
                            const QString &group = QStringLiteral("all"));
  bool succeeded() const { return m_succeeded; }
  // The same change on a worker. finished() says what changed in a sentence
  // and carries the full report.
  Q_INVOKABLE void applyAsync(bool unset = false,
                              const QString &group = QStringLiteral("all"));
  // Asks again whether Omaroll is the default, on a worker.
  Q_INVOKABLE void refresh();
  // One sentence for a report from apply(): how many types changed, and
  // which apps were replaced or put back, worded for the group.
  static QString summarize(bool unset, const QString &report, bool ok,
                           const QString &group = QStringLiteral("all"));

  // Why --set-default pdf is refused: PDFs are read in a document viewer.
  static QString pdfRefusal();
  // Once per user, from 1.21: when PDFs still open with Omaroll (an older
  // --set-default pdf, or a choice made in another app), puts back the app
  // that was replaced, or the document viewer PdfApp picks (Papers on
  // Omarchy) when nothing was recorded. Runs xdg-mime, so it blocks: call it
  // off the GUI thread. True once done, or when nothing was needed.
  static bool releasePdf();
  // Whether one of the user's own lists names an app as the default for
  // |type| (any app, Omaroll included).
  static bool userDefaultListed(const QString &type);

  // Where --set-default keeps what it replaced, beside the settings. A record
  // left in the old ~/.config/Omaroll is moved here first.
  static QString recordPath();

#ifdef OMAROLL_FUZZ
  // Replaces the xdg-mime process for every call, so a fuzzer can run the
  // whole set and unset against its own model of xdg-mime.
  static void setFuzzXdgMime(bool (*xdgMime)(const QStringList &args, QString *output));
#endif

  bool known() const { return m_known; }
  bool imagesDefault() const { return m_imagesDefault; }
  bool videosDefault() const { return m_videosDefault; }
  bool busy() const { return m_applying || m_checking; }

signals:
  void stateChanged();
  void finished(bool ok, const QString &summary, const QString &report);

private:
  struct Result {
    QString report;
    bool ok = false;
  };
  struct State {
    bool images = false;
    bool videos = false;
  };
  static Result run(bool unset, const QString &group);
  static State query();

  bool m_succeeded = false;
  bool m_known = false;
  bool m_imagesDefault = false;
  bool m_videosDefault = false;
  bool m_applying = false;
  bool m_checking = false;
  bool m_recheck = false;
  bool m_unset = false;
  QString m_group;
  QFutureWatcher<Result> m_change;
  QFutureWatcher<State> m_check;
};
