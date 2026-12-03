#pragma once

#include <QHash>
#include <QObject>
#include <QDBusConnection>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <QPointer>
#include <QProcess>
#include <functional>
#include <optional>

class QProcess;

// Hands a capture to whoever already owns the job.
//
// omaroll performs almost no work itself: this class is the seam where the
// library stops and Omarchy's existing tools take over. Everything runs with an
// explicit argv, never through a shell, so a filename containing a quote or a
// semicolon is data rather than syntax.
class ActionLauncher final : public QObject {
  Q_OBJECT
  // Full paths of tracked outputs still being written. The footer pins a
  // "Making ..." line on this, because a transcode can run for minutes with
  // nothing else on screen saying anything is happening.
  Q_PROPERTY(QStringList pendingOutputs READ pendingOutputs NOTIFY pendingOutputsChanged)
  // The name of the app PDFs are read in ("Document Viewer"), empty until it
  // is known and when none is installed. refreshDocumentApp() looks it up.
  Q_PROPERTY(QString documentApp READ documentApp NOTIFY documentAppChanged)
  // Whether a lookup has answered yet, so "none installed" is not assumed
  // while the first one runs.
  Q_PROPERTY(bool documentAppKnown READ documentAppKnown NOTIFY documentAppChanged)

public:
  explicit ActionLauncher(QObject* parent = nullptr,
                          std::optional<QDBusConnection> bus = std::nullopt);

  ~ActionLauncher() override;

  Q_INVOKABLE bool copyPlainText(const QString& text);

  // Open in whatever the desktop has registered for the type.
  Q_INVOKABLE bool open(const QString& path);

  // Ask the desktop to select this file, falling back to its default folder handler.
  bool showInFolder(const QString& path);
  // Always show the desktop's compatible-application chooser, without changing MIME defaults.
  bool openWith(const QString& path);
  // PDFs are read in a document viewer, not here: the user's default for
  // PDFs, or Papers on Omarchy when that default is Omaroll. Looked up off
  // the GUI thread each time, so a newly installed viewer is used at once.
  bool openDocuments(const QStringList& paths);
  [[nodiscard]] QString documentApp() const { return m_documentApp; }
  [[nodiscard]] bool documentAppKnown() const { return m_documentAppKnown; }
  Q_INVOKABLE void refreshDocumentApp();
  // The desktop's file chooser, for pictures, videos and PDFs outside the
  // library. What is chosen arrives as openRequested(), and opens the way
  // it would from the file manager. Cancelling says nothing.
  Q_INVOKABLE bool chooseFilesToOpen();
  // Files opened the way a launch from the file manager would open them, as
  // `omaroll FILE...` does. They arrive as openRequested().
  Q_INVOKABLE void openFiles(const QStringList& paths);
  // What a file drag carries: the same for library tiles and the viewer.
  Q_INVOKABLE QVariantMap fileDragData(const QStringList& paths) const;
  // Dropped URLs as {files, folders, folderUrls, skipped, note}, skipped
  // naming what is not a local file or folder and note saying so briefly.
  // Folders are canonical, as the library stores them.
  Q_INVOKABLE QVariantMap sortDrop(const QList<QUrl>& urls) const;
  // The demo library, in a window of its own: another Omaroll, run with
  // --demo, which never touches this one's settings or folders.
  Q_INVOKABLE bool openDemo();

  // True when a program is on PATH. QML uses this to grey out an action rather
  // than failing after the click.
  Q_INVOKABLE bool handlerAvailable(const QString& program) const;

  // Ordinary Delete uses recoverable XDG Trash.
  Q_INVOKABLE bool moveToTrash(const QString& path);
  Q_INVOKABLE QVariantMap captureFileAction(const QString& path,
                                            const QString& expectedMediaPath = {});
  Q_INVOKABLE bool moveCapturedToTrash(const QVariantMap& target);
  // The same, returning what an undo needs: {path, trashPath, device, inode, stamp}
  // plus the target's viewedPath. Empty, with failed() emitted, when refused.
  Q_INVOKABLE QVariantMap trashCaptured(const QVariantMap& target);
  Q_INVOKABLE QVariantMap renameCapturedFile(const QVariantMap& target, const QString& baseName);
  // Moves (or copies) a captured file into |folder| on a worker, under its
  // own name or the first free "name (2).ext" when that is taken. Never
  // overwrites. {ok: true, job} once started, then transferFinished(job,
  // result) with {ok, path, fileName, folder, mediaPath, renamed, copy,
  // source, viewedPath, sidecars, sidecarNote} or {ok: false, error}. A
  // refusal that needs no work (folder gone, file changed, already being
  // moved) is {ok: false, error} at once. The file's .xmp sidecars go with
  // it, renamed with it; one whose name is taken there stays, the file goes
  // anyway, and sidecarNote says so.
  Q_INVOKABLE QVariantMap startTransfer(const QVariantMap& target, const QString& folder, bool copy);
  // Every file a transfer is running for, by its captured path.
  Q_INVOKABLE [[nodiscard]] QStringList transferringPaths() const { return m_transferring.values(); }
  // The transfer itself, on the calling thread, with the |sidecars| found
  // on the window thread.
  [[nodiscard]] static QVariantMap transferCapturedFile(const QVariantMap& target, const QString& folder,
                                                        bool copy, const QStringList& sidecars = {});
  // The one place a file changes its path, for rename and move alike, so
  // whatever travels with a file travels the same way for both. Never
  // replaces an existing |to|: renameat2 without replacing, else a hard link,
  // else (another device, FUSE, gvfs) an exclusive copy and the original
  // removed, keeping its permissions and modified time. Without |allowCopy|
  // (a rename in place, on the GUI thread) a mount that neither renames
  // without replacing nor links gets a plain rename after a check instead.
  [[nodiscard]] static bool relocateEntry(const QString& from, const QString& to,
                                          bool allowCopy = true);
  // For tests: make relocateEntry take its later paths.
  enum RelocationFault {
    FaultCrossDevice = 1,  // rename says EXDEV
    FaultNoReplace = 2,    // rename says EINVAL (no RENAME_NOREPLACE)
    FaultNoLink = 4,       // hard links are refused
    FaultKeepOriginal = 8, // the original cannot be removed after a copy
    FaultNoFolderSync = 16, // the copy's folder cannot be synced
  };
  static void setRelocationFaultsForTesting(int faults);
  Q_INVOKABLE void moveDuplicateCopiesToTrash(const QVariantMap& keep, const QVariantList& copies);
  // Keep one picture and move the other captured targets to Trash, on a
  // worker. Skips any that changed, and the kept file reached by another path.
  Q_INVOKABLE void keepOneMoveOthersToTrash(const QVariantMap& keep, const QVariantList& others);
  // True while a captured target is still the same file it was when captured.
  Q_INVOKABLE bool capturedStillMatches(const QVariantMap& target) const;
  // Explicit permanent deletion removes only this file or symlink, never a directory tree.
  Q_INVOKABLE bool deletePermanently(const QString& path);
  // Bind confirmation to the parent directory and entry, preserving a final symlink.
  // "sidecars" holds the file's .xmp sidecars, which are deleted with it.
  Q_INVOKABLE QVariantMap capturePermanentDelete(const QString& path,
                                                 const QString& expectedMediaPath = {});
  Q_INVOKABLE bool deleteCapturedPermanently(const QVariantMap& target);
  // The same, for a caller that reports the result itself: "deleted" says
  // whether the file went, and "sidecarsLeft" names the captured sidecars
  // still there after it did. Only a file that stays is reported by failed.
  Q_INVOKABLE QVariantMap deleteCaptured(const QVariantMap& target);

  // Rename in place without letting the user accidentally change the media
  // extension or overwrite another file. The map contains ok, path, fileName,
  // and an inline error suitable for the rename sheet.
  Q_INVOKABLE QVariantMap renameFile(const QString& path, const QString& baseName);
  // The .xmp sidecars that rename and Trash move with |path|. For the
  // confirmations, which say "and its sidecar".
  Q_INVOKABLE [[nodiscard]] int sidecarCount(const QString& path) const {
    return static_cast<int>(sidecarFiles(path).size());
  }
  // Never lists the folder, since it runs on the window thread for every
  // confirmation and a folder can be huge or on a network share: the
  // sidecar the scan recorded for the file, or that findSidecarLater found,
  // plus "<name>.<ext>.xmp" checked by stat. "<name>.xmp" counts only
  // through those two, which know whether another file shares that base
  // name and so owns it too.
  [[nodiscard]] QStringList sidecarFiles(const QString& path) const;
  // The scan's sidecar for a library file, empty for none or for a file
  // outside the library. Set by the library window; window thread only.
  void setSidecarLookup(std::function<QString(const QString&)> lookup) {
    m_sidecarLookup = std::move(lookup);
  }
  // For a file the library has not scanned, such as one a viewer opened
  // from the file manager: finds its sidecar on a worker, listing the folder
  // there, and keeps it for sidecarFiles. The last few are kept.
  void findSidecarLater(const QString& path);
  void noteSidecar(const QString& path, const QString& sidecar);

  // Launch and forget. Names the package in the failure when the program is
  // absent, so the message says what to install.
  bool runDetached(const QString& program, const QStringList& arguments,
                   const QString& packageHint = {}, const QString& confirmation = {});

  // Follow a submission with no output file (for example lp). True means
  // accepted for launch, not completed. Only a normal zero exit confirms it;
  // stderr explains failures. A hung submission is stopped after 30 seconds.
  bool runSubmission(const QString& program, const QStringList& arguments,
                     const QString& packageHint = {}, const QString& confirmation = {});

  // Launch and follow a tool that writes a new file beside the original.
  // A transcode can run for minutes with its output sitting at zero bytes, so
  // fire-and-forget left the user guessing whether anything happened. The
  // output is announced as pending so the library holds the half-written file
  // back, and settled once the tool exits: saved on success, or nonempty
  // output retained and explained on failure. The tool's own stderr is quoted
  // when it has one.
  bool runTracked(const QString& program, const QStringList& arguments,
                  const QString& packageHint, const QString& outputPath);

  // True while a tracked run is still writing this path.
  [[nodiscard]] bool isPending(const QString& outputPath) const;

  [[nodiscard]] QStringList pendingOutputs() const;

  // A finished output already sits on disk from an earlier run: say so and
  // hand the path to the viewer, so pressing the action again always shows
  // the file rather than flashing a footer line and doing nothing visible.
  void revealExisting(const QString& path);

  // Run to completion off the GUI thread's event loop and put stdout on the
  // clipboard. Used by the recognisers, whose whole output is text the user
  // wants to paste. A sensitive result is marked so clipboard history does not
  // retain it, which matters for the otpauth:// URIs QR codes so often carry.
  bool captureTextToClipboard(const QString& program, const QStringList& arguments,
                              const QString& packageHint, bool sensitive,
                              const QString& confirmation, const QString& nothingFound);

  // One file on the clipboard as its own data, so it pastes as an image.
  // PNG/JPEG copying is asynchronous; true means accepted. Completion is
  // reported only after the clipboard tool exits successfully. On Wayland a
  // JPEG is offered as PNG too (ClipboardServe), so it reaches clipboard
  // history; without ext-data-control it goes through wl-copy as itself.
  Q_INVOKABLE bool copyFile(const QString& path);

  // The program that runs `--serve-clipboard`: this one. Tests point it at
  // the omaroll binary beside them.
  void setClipboardHelper(const QString& program) { m_clipboardHelper = program; }

  // Several files on the clipboard at once, as text/uri-list, which is what a
  // paste into Nautilus or a browser upload expects. copyFile uses image data
  // for supported pictures instead.
  Q_INVOKABLE bool copyUris(const QStringList& paths);

  [[nodiscard]] static QString mimeTypeFor(const QString& path);

  // For the registry to put a note in the status line without launching.
  void report(const QString& message) { emit reported(message); }

signals:
  // Something the user should be told about, in their words rather than a
  // process exit code.
  void failed(const QString& message);
  // Something worth confirming happened, for the same status line.
  void reported(const QString& message);
  // A tracked run started writing this path; the library holds it back.
  void outputPending(const QString& path);
  // A tracked run ended. saved means the finished file is on disk.
  void outputSettled(const QString& path, bool saved);
  // The requested output already existed, finished, from an earlier run. The
  // viewer opens on it; a footer flash alone reads as nothing happening.
  void outputAlreadyDone(const QString& path);
  void pendingOutputsChanged();
  // Files chosen with chooseFilesToOpen(), or passed to openFiles().
  void openRequested(const QStringList& paths);
  void submissionFinished(const QString& program, bool success, const QString& detail);
  // trashed holds one undo record per moved copy, as trashCaptured returns.
  void duplicateCleanupFinished(int moved, const QStringList& skipped, const QVariantList& trashed);
  void keepOneFinished(int moved, const QStringList& skipped, const QVariantList& trashed);
  void transferFinished(int job, const QVariantMap& result);
  void transferringChanged();
  void documentAppChanged();
  // openDocuments() found no viewer or could not start it: the PDFs are
  // shown here instead, so an open is never lost.
  void documentsNotOpened(const QStringList& paths);

private:
  [[nodiscard]] static bool capturedFileMatches(const QVariantMap& target);
  [[nodiscard]] static bool sameCapturedEntry(const QVariantMap& left, const QVariantMap& right);
  void trashOthers(const QVariantMap& keep, const QVariantList& others, bool identicalOnly,
                   std::function<void(int, const QStringList&, const QVariantList&)> done);
  // The user's Trash takes the file's .xmp sidecars along.
  QVariantMap trashFile(const QString& path, bool withSidecars = true);
  QVariantMap renameFile(const QString& path, const QString& baseName, const QVariantMap& target);
  [[nodiscard]] static QVariantMap checkTransfer(const QVariantMap& target, const QString& folder, bool copy);
  QSet<QString> m_transferring;
  int m_transferJob = 0;
  [[nodiscard]] QString locate(const QString& program, const QString& packageHint);
  bool copyText(const QString& text, bool sensitive, const QString& mimeType = {});
  bool startSubmission(const QString& program, const QStringList& arguments,
                       const QString& packageHint, const QString& confirmation,
                       const QString& inputPath, int timeoutMs,
                       QPointer<QProcess>* track = nullptr);
  bool copyWithPng(const QString& path, const QString& mime);
  // Every clipboard write starts a new copy. A clipboard helper still
  // running for an older one is stopped and never falls back to wl-copy.
  void newCopy();

  void stopTracked();
  QSet<QProcess*> m_trackedProcesses;
  QSet<QString> m_pendingOutputs;
  QSet<QString> m_pendingOpenWith;
  QString m_documentApp;
  bool m_documentAppKnown = false;
  void setDocumentApp(const QString& name);
  QDBusConnection m_bus;
  QString m_clipboardHelper;
  quint64 m_copyGeneration = 0;
  QPointer<QProcess> m_copyHelper;
  // The wl-copy of the latest image copy, while it runs.
  QPointer<QProcess> m_copyProcess;
  std::function<QString(const QString&)> m_sidecarLookup;
  QHash<QString, QString> m_knownSidecars;
  QStringList m_knownSidecarOrder;
};
