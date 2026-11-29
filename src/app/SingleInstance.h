#pragma once

#include <QList>
#include <QLocalServer>
#include <QLockFile>
#include <QObject>
#include <QStringList>

#include <memory>
#include <optional>

class SingleInstance final : public QObject {
  Q_OBJECT

public:
  enum class Result { Primary, Forwarded, Error };

  explicit SingleInstance(const QString& serverName = {}, QObject* parent = nullptr);
  // |library| asks the running instance for the library window even when every
  // path could open in the viewer, as --library does on the command line.
  [[nodiscard]] Result claimOrNotify(const QStringList& paths = {}, bool library = false, qint64 startMs = -1,
                                     const QStringList& skipped = {});

  // Gives up the endpoint and its lock, so a launch that comes next becomes
  // the instance instead of waiting on this one. For a process that is on its
  // way out and no longer answers requests.
  void release();

#ifdef OMAROLL_TESTING
  // Stands in for this user's id when endpoints and peers are checked.
  static inline std::optional<unsigned> s_ownerOverride;
#endif

  // Shared bounded JSON validator, independent of socket delivery.
  static bool parseFrame(const QByteArray& frame, QStringList& paths, bool& library,
                         qint64& startMs, QStringList& skipped);
  // The same, plus the launcher's XDG activation token, empty when none came.
  static bool parseFrame(const QByteArray& frame, QStringList& paths, bool& library,
                         qint64& startMs, QStringList& skipped, QString& activationToken);

signals:
  void activationRequested(const QStringList& paths, bool library, qint64 startMs, const QStringList& skipped);

private:
  // An endpoint an older version may still be listening on.
  struct Legacy {
    QString name;
    // It accepts a request by closing the connection, with no acknowledgement.
    bool closeAccepts = false;
  };
  QString m_serverName;
  QList<Legacy> m_legacy;
  std::unique_ptr<QLockFile> m_lock;
  QLocalServer m_server;
  int m_activeConnections = 0;
};
