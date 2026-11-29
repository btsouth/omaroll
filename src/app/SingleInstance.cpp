#include "app/SingleInstance.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QTimer>
#include <QThread>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>

namespace {
constexpr qint64 maxFrameBytes = 1024 * 1024;
constexpr int maxPaths = 4096;
constexpr int maxConnections = 16;
constexpr int requestTimeout = 5000;
const QByteArray acknowledgement = "accepted\n";

QString digest(const QString& value) {
  return QString::fromLatin1(QCryptographicHash::hash(value.toUtf8(), QCryptographicHash::Sha256).toHex());
}

// XDG activation tokens are short printable ASCII. Bounded so a stray value
// can't reach the environment.
bool validToken(const QString& token) {
  if (token.isEmpty() || token.size() > 512) return false;
  for (const QChar c : token) {
    if (c.unicode() <= 0x20 || c.unicode() >= 0x7f) return false;
  }
  return true;
}

bool missingEndpoint(QLocalSocket::LocalSocketError error) {
  return error == QLocalSocket::ServerNotFoundError || error == QLocalSocket::ConnectionRefusedError;
}

// The account every endpoint and peer has to belong to.
uid_t owner() {
#ifdef OMAROLL_TESTING
  if (SingleInstance::s_ownerOverride) return static_cast<uid_t>(*SingleInstance::s_ownerOverride);
#endif
  return getuid();
}

// Where Qt puts a server name: an absolute name as it is, anything else in
// the temporary directory.
QString endpointPath(const QString& name) {
  return QDir::temp().filePath(name);
}

enum class Endpoint { Absent, Own, Foreign };

// A request carries the paths being opened and the activation token, so it
// only ever goes to a socket this user made. The temporary directory is
// shared: another account can listen there under a name it worked out.
Endpoint endpointOwner(const QString& name) {
  struct stat info {};
  if (::lstat(QFile::encodeName(endpointPath(name)).constData(), &info) != 0) return Endpoint::Absent;
  return info.st_uid == owner() ? Endpoint::Own : Endpoint::Foreign;
}

// The process listening at the other end runs as this user.
bool ownPeer(const QLocalSocket& socket) {
  struct ucred peer {};
  socklen_t size = sizeof(peer);
  return ::getsockopt(static_cast<int>(socket.socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &peer,
                      &size) == 0 &&
         size == sizeof(peer) && peer.uid == owner();
}

// The endpoint inside the session's runtime directory, which only this user
// can enter, or empty when there is none to trust or the path would not fit
// a socket address.
QString runtimeEndpoint(const QString& runtime, const QString& identity) {
  if (runtime.isEmpty()) return {};
  struct stat info {};
  if (::lstat(QFile::encodeName(runtime).constData(), &info) != 0 || !S_ISDIR(info.st_mode) ||
      info.st_uid != getuid() || (info.st_mode & 0077) != 0) {
    return {};
  }
  const QString path = QDir(runtime).filePath(QStringLiteral("omaroll-") + identity.left(32));
  // Room for the lock file's suffix and Qt's own temporary name beside it.
  return QFile::encodeName(path).size() + 16 < qsizetype(sizeof(sockaddr_un::sun_path)) ? path : QString();
}

SingleInstance::Result forward(QLocalSocket& socket, const QByteArray& frame, bool legacy = false) {
  QDeadlineTimer deadline(requestTimeout);
  if (socket.write(frame) != frame.size()) {
    qWarning() << "omaroll: could not write the open request:" << socket.errorString();
    return SingleInstance::Result::Error;
  }
  while (socket.bytesToWrite() > 0) {
    if (deadline.hasExpired() || !socket.waitForBytesWritten(deadline.remainingTime())) {
      qWarning() << "omaroll: could not finish forwarding the open request:" << socket.errorString();
      return SingleInstance::Result::Error;
    }
  }
  socket.setReadBufferSize(acknowledgement.size() + 1);
  while (!socket.canReadLine()) {
    if (deadline.hasExpired() || !socket.waitForReadyRead(deadline.remainingTime())) {
      // Versions before the acknowledgement read one line and hang up, so a
      // clean close from the old endpoint is how they accept a request.
      if (legacy && !deadline.hasExpired() && socket.error() == QLocalSocket::PeerClosedError) {
        return SingleInstance::Result::Forwarded;
      }
      qWarning() << "omaroll: the running instance did not acknowledge the open request;"
                    " close it and retry if the file did not open";
      return SingleInstance::Result::Error;
    }
  }
  if (socket.readAll() != acknowledgement) {
    qWarning() << "omaroll: the running instance rejected the open request";
    return SingleInstance::Result::Error;
  }
  return SingleInstance::Result::Forwarded;
}
}  // namespace

bool SingleInstance::parseFrame(const QByteArray& frame, QStringList& paths, bool& library,
                                qint64& startMs, QStringList& skipped) {
  QString token;
  return parseFrame(frame, paths, library, startMs, skipped, token);
}

bool SingleInstance::parseFrame(const QByteArray& frame, QStringList& paths, bool& library,
                                qint64& startMs, QStringList& skipped, QString& activationToken) {
  if (frame.size() > maxFrameBytes) return false;
  const QJsonDocument message = QJsonDocument::fromJson(frame);
  if (!message.isObject()) {
    return false;
  }
  const QJsonObject object = message.object();
  paths.clear();
  if (object.contains(QStringLiteral("paths"))) {
    const QJsonValue value = object.value(QStringLiteral("paths"));
    if (!value.isArray() || value.toArray().size() > maxPaths) {
      return false;
    }
    for (const QJsonValue& path : value.toArray()) {
      if (!path.isString()) {
        return false;
      }
      paths.append(path.toString());
    }
  } else if (object.value(QStringLiteral("path")).isString()) {
    const QString path = object.value(QStringLiteral("path")).toString();
    if (!path.isEmpty()) paths.append(path);
  } else {
    return false;
  }
  if (object.contains(QStringLiteral("library")) && !object.value(QStringLiteral("library")).isBool()) {
    return false;
  }
  const auto start = object.value(QStringLiteral("startMs"));
  if (!start.isUndefined() && (!start.isDouble() || start.toDouble() < -1 ||
      start.toDouble() > 9007199254740991.0 || std::floor(start.toDouble()) != start.toDouble())) { return false; }
  skipped.clear();
  const auto skippedValue = object.value(QStringLiteral("skipped"));
  if (!skippedValue.isUndefined()) {
    if (!skippedValue.isArray() || skippedValue.toArray().size() > maxPaths) { return false; }
    for (const auto& name : skippedValue.toArray()) {
      if (!name.isString()) { return false; }
      skipped.append(name.toString());
    }
  }
  // An opaque compositor string; anything else is dropped, not refused, so a
  // launch still opens its files without the focus hand-over.
  const QJsonValue token = object.value(QStringLiteral("activationToken"));
  if (!token.isUndefined() && !token.isString()) return false;
  activationToken = validToken(token.toString()) ? token.toString() : QString();
  library = object.value(QStringLiteral("library")).toBool();
  startMs = start.isUndefined() ? -1 : qint64(start.toDouble());
  return true;
}

SingleInstance::SingleInstance(const QString& serverName, QObject* parent)
    : QObject(parent) {
  QString lockPath;
  if (serverName.isEmpty()) {
    const QString wayland = qEnvironmentVariable("WAYLAND_DISPLAY");
    const QString display = wayland.isEmpty() ? qEnvironmentVariable("DISPLAY") : wayland;
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    // Hash the full session identity: Wayland display names may be absolute,
    // and different runtime directories can each contain a wayland-0 socket.
    const QString identity =
        digest(runtime + QLatin1Char('\n') + (wayland.isEmpty() ? "x11:" : "wayland:") + display);
    const QString temporary = QStringLiteral("omaroll-%1-%2").arg(getuid()).arg(identity);
    // Versions before the acknowledgement, which accept by hanging up.
    m_legacy.append(Legacy{QStringLiteral("omaroll-%1-%2").arg(getuid()).arg(
                               qEnvironmentVariable("WAYLAND_DISPLAY", QStringLiteral("x11"))),
                           true});
    // The endpoint and its lock live in the runtime directory. Versions up
    // to 1.20 kept them in the temporary directory, and one may be running.
    if (const QString endpoint = runtimeEndpoint(runtime, identity); !endpoint.isEmpty()) {
      m_serverName = endpoint;
      m_legacy.append(Legacy{temporary, false});
      lockPath = endpoint + QStringLiteral(".lock");
    } else {
      m_serverName = temporary;
    }
  } else {
    m_serverName = serverName;
  }
  if (lockPath.isEmpty()) {
    lockPath = QDir::temp().filePath(
        QStringLiteral("omaroll-%1-%2.lock").arg(getuid()).arg(digest(m_serverName)));
  }
  m_lock = std::make_unique<QLockFile>(lockPath);
  m_lock->setStaleLockTime(0);
  m_server.setSocketOptions(QLocalServer::UserAccessOption);
  m_server.setMaxPendingConnections(maxConnections);
  connect(&m_server, &QLocalServer::newConnection, this, [this] {
    while (QLocalSocket* socket = m_server.nextPendingConnection()) {
      if (m_activeConnections >= maxConnections) {
        socket->abort();
        socket->deleteLater();
        continue;
      }
      ++m_activeConnections;
      socket->setReadBufferSize(maxFrameBytes + 1);
      auto* timer = new QTimer(socket);
      timer->setSingleShot(true);
      connect(timer, &QTimer::timeout, socket, &QLocalSocket::abort);
      timer->start(requestTimeout);
      connect(socket, &QLocalSocket::disconnected, this, [this, socket] {
        --m_activeConnections;
        socket->deleteLater();
      });
      auto receive = [this, socket, accepted = false]() mutable {
        if (accepted) return;
        if (socket->bytesAvailable() > maxFrameBytes) {
          socket->abort();
          return;
        }
        if (!socket->canReadLine()) return;
        const QByteArray frame = socket->readLine(maxFrameBytes + 1);
        QStringList paths, skipped;
        bool library = false;
        qint64 startMs = -1;
        QString token;
        if (socket->bytesAvailable() != 0 ||
            !parseFrame(frame, paths, library, startMs, skipped, token)) {
          socket->abort();
          return;
        }
        accepted = true;
        // The launcher's token lets the window that takes the request come
        // to the front: Qt's Wayland plugin reads it from the environment
        // when that window is shown or activated. It is there only while the
        // handlers run (a viewer still waiting for placement keeps its own
        // copy), so a request that opened nothing, or a session without
        // Wayland, can't hand it to a later child process. The environment is
        // touched only from the GUI thread, where the windows are.
        const bool guiThread = QCoreApplication::instance() &&
                               QThread::currentThread() == QCoreApplication::instance()->thread();
        if (guiThread && !token.isEmpty()) qputenv("XDG_ACTIVATION_TOKEN", token.toLatin1());
        else if (guiThread) qunsetenv("XDG_ACTIVATION_TOKEN");
        emit activationRequested(paths, library, startMs, skipped);
        if (guiThread) qunsetenv("XDG_ACTIVATION_TOKEN");
        socket->write(acknowledgement);
        socket->disconnectFromServer();
      };
      connect(socket, &QLocalSocket::readyRead, this, receive);
      if (socket->bytesAvailable() > 0) emit socket->readyRead();
    }
  });
}

SingleInstance::Result SingleInstance::claimOrNotify(const QStringList& paths, bool library, qint64 startMs, const QStringList& skipped) {
  if (paths.size() > maxPaths || skipped.size() > maxPaths || startMs < -1 || startMs > 9007199254740991LL) {
    qWarning() << "omaroll: the open request exceeds the single-instance limit";
    return Result::Error;
  }
  QJsonObject message{{QStringLiteral("paths"), QJsonArray::fromStringList(paths)},
                      {QStringLiteral("path"), paths.value(0)},
                      {QStringLiteral("library"), library},
                      {QStringLiteral("startMs"), double(startMs)},
                      {QStringLiteral("skipped"), QJsonArray::fromStringList(skipped)}};
  // Focus belongs to whichever window opens the request, which is in the
  // running instance; the launcher's token has to go there with it.
  if (const QString token = qEnvironmentVariable("XDG_ACTIVATION_TOKEN"); validToken(token)) {
    message.insert(QStringLiteral("activationToken"), token);
  }
  const QByteArray frame = QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
  if (frame.size() > maxFrameBytes) {
    qWarning() << "omaroll: the open request exceeds the single-instance limit";
    return Result::Error;
  }
  const bool ownsLock = m_lock->tryLock();
  // No lock file at all (an unwritable TMPDIR, say) means the endpoint cannot
  // be made either. Run without single-instance rather than exit with
  // nothing on screen, unless an owner can still be reached.
  const bool lockUnavailable = !ownsLock && m_lock->error() != QLockFile::LockFailedError;
  // An app running before an upgrade has no ownership lock or ACK protocol.
  // Never remove its endpoint or start a second settings-writing instance.
  // It holds none of this version's locks either, so a launch that finds the
  // lock taken (by another launch forwarding to it, say) looks for it too.
  for (const Legacy& older : std::as_const(m_legacy)) {
    // Not there, or somebody else's: nothing of ours is running behind it.
    if (endpointOwner(older.name) != Endpoint::Own) continue;
    QLocalSocket legacy;
    legacy.connectToServer(older.name);
    if (legacy.waitForConnected(1000)) {
      if (!ownPeer(legacy)) continue;
      const Result result = forward(legacy, frame, older.closeAccepts);
      if (ownsLock) m_lock->unlock();
      return result;
    }
    if (!missingEndpoint(legacy.error())) {
      qWarning() << "omaroll: could not contact the older running instance:" << legacy.errorString();
      if (ownsLock) m_lock->unlock();
      return Result::Error;
    }
  }

  // Another account's socket at this name can be neither used nor replaced.
  const auto foreign = [&] {
    qWarning() << "omaroll: running without single-instance: the endpoint belongs to another user";
    if (ownsLock) m_lock->unlock();
    return Result::Primary;
  };
  if (endpointOwner(m_serverName) == Endpoint::Foreign) return foreign();

  QLocalSocket socket;
  QDeadlineTimer connectDeadline(1000);
  bool connected = false;
  do {
    socket.connectToServer(m_serverName);
    connected = socket.waitForConnected(connectDeadline.remainingTime());
    if (connected || ownsLock || lockUnavailable || !missingEndpoint(socket.error()) ||
        connectDeadline.hasExpired()) {
      break;
    }
    // The owner may hold the lock just before publishing its endpoint.
    socket.abort();
    QThread::msleep(10);
  } while (!connectDeadline.hasExpired());
  if (connected) {
    if (!ownPeer(socket)) return foreign();
    const Result result = forward(socket, frame);
    if (ownsLock) m_lock->unlock();
    return result;
  }
  // Probe before listen: Qt's UserAccessOption publishes with rename(),
  // which can replace an existing endpoint instead of reporting AddressInUse.
  // A timeout or a live owner's lock never permits removal or a second writer.
  if (ownsLock && missingEndpoint(socket.error())) {
    const QByteArray endpoint = QFile::encodeName(QDir::temp().filePath(m_serverName));
    struct stat info{};
    const int found = ::lstat(endpoint.constData(), &info);
    const bool absent = found != 0 && errno == ENOENT;
    const bool stale = found == 0 && S_ISSOCK(info.st_mode) && info.st_uid == getuid() &&
                       socket.error() == QLocalSocket::ConnectionRefusedError;
    if (absent || (stale && QLocalServer::removeServer(m_serverName))) {
      if (!m_server.listen(m_serverName)) {
        qWarning() << "omaroll: running without single-instance:" << m_server.errorString();
        // Without an endpoint the lock would only make later launches fail.
        m_lock->unlock();
      }
      return Result::Primary;
    }
  }
  if (lockUnavailable && missingEndpoint(socket.error())) {
    qWarning() << "omaroll: running without single-instance:" << m_lock->error();
    return Result::Primary;
  }
  qWarning() << "omaroll: could not claim or contact the running instance:" << socket.errorString();
  if (ownsLock) m_lock->unlock();
  return Result::Error;
}

void SingleInstance::release() {
  // Closing removes the endpoint, so the next launch finds nothing to wait
  // on and takes over.
  if (m_server.isListening()) m_server.close();
  if (m_lock && m_lock->isLocked()) m_lock->unlock();
}
