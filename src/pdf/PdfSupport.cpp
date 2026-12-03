#include "pdf/PdfSupport.h"

#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>

#include <algorithm>
#include <cmath>
#include <sys/resource.h>

namespace {

QByteArray toolOutput(const QString& executable, const QStringList& arguments, int timeout) {
  QProcess process;
  PdfSupport::limitProcess(process);
  process.setStandardErrorFile(QProcess::nullDevice());
  QByteArray output("");
  bool exceeded = false;
  const auto drain = [&] {
    const QByteArray chunk = process.readAllStandardOutput();
    if (output.size() + chunk.size() > 64 * 1024) {
      exceeded = true;
      process.kill();
    } else if (!exceeded) {
      output += chunk;
    }
  };
  QObject::connect(&process, &QProcess::readyReadStandardOutput, drain);
  process.start(executable, arguments);
  if (!process.waitForFinished(timeout)) {
    process.kill();
    process.waitForFinished(1000);
    return {};
  }
  drain();
  if (exceeded || process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
    return {};
  }
  return output;
}

} // namespace

namespace PdfSupport {

void limitProcess(QProcess& process) {
  process.setStandardInputFile(QProcess::nullDevice());
  process.setChildProcessModifier([&process] {
    const rlimit memory{512 * 1024 * 1024, 512 * 1024 * 1024};
    const rlimit file{64 * 1024 * 1024, 64 * 1024 * 1024};
    const rlimit cpu{30, 30};
    if (::setrlimit(RLIMIT_AS, &memory) != 0 || ::setrlimit(RLIMIT_FSIZE, &file) != 0 ||
        ::setrlimit(RLIMIT_CPU, &cpu) != 0) {
      process.failChildProcessModifier("Could not limit PDF resources");
    }
  });
}

bool available() {
  return !QStandardPaths::findExecutable(QStringLiteral("pdftoppm")).isEmpty();
}

QImage renderPage(const QString& path, int page, const QSize& target) {
  const QString executable = QStandardPaths::findExecutable(QStringLiteral("pdftoppm"));
  if (executable.isEmpty() || !QFileInfo(path).isFile()) {
    return {};
  }
  QTemporaryDir temporary;
  if (!temporary.isValid()) {
    return {};
  }
  const QString prefix = temporary.filePath(QStringLiteral("page"));
  QStringList arguments{QStringLiteral("-f"), QString::number(qMax(1, page)),
                        QStringLiteral("-l"), QString::number(qMax(1, page)),
                        QStringLiteral("-singlefile")};
  const QByteArray info = toolOutput(QStandardPaths::findExecutable(QStringLiteral("pdfinfo")),
      {QStringLiteral("-f"), QString::number(qMax(1, page)), QStringLiteral("-l"),
       QString::number(qMax(1, page)), path}, 10000);
  static const QRegularExpression geometry(
      QStringLiteral(R"(^(?:Page\s+\d+\s+size|Page size):\s+([\d.]+)\s+x\s+([\d.]+))"),
      QRegularExpression::MultilineOption);
  const auto match = geometry.match(QString::fromLocal8Bit(info));
  qreal width = match.captured(1).toDouble();
  qreal height = match.captured(2).toDouble();
  static const QRegularExpression rotation(
      QStringLiteral(R"(^(?:Page\s+\d+\s+rot|Page rot):\s+(-?\d+))"),
      QRegularExpression::MultilineOption);
  const int degrees = rotation.match(QString::fromLocal8Bit(info)).captured(1).toInt();
  if (qAbs(degrees % 180) == 90) std::swap(width, height);
  if (!match.hasMatch() || !std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0) {
    return {};
  }
  qreal scale;
  if (target.width() > 0 && target.height() > 0) {
    scale = qBound(128, qMax(target.width(), target.height()), 3840) / qMax(width, height);
  } else if (target.width() > 0) {
    scale = qBound(128, target.width(), 3840) / width;
  } else {
    scale = qBound(128, target.height(), 3840) / height;
  }
  scale = qMin(scale, 3840.0 / qMax(width, height));
  scale = qMin(scale, std::sqrt(qreal(kPixelLimit - 2 * 3840) / width / height));
  const int rasterWidth = qMax(1, int(std::floor(width * scale + 0.000001)));
  const int rasterHeight = qMax(1, int(std::floor(height * scale + 0.000001)));
  arguments << QStringLiteral("-scale-dimension-before-rotation")
            << QStringLiteral("-scale-to-x") << QString::number(rasterWidth)
            << QStringLiteral("-scale-to-y") << QString::number(rasterHeight)
            << QStringLiteral("-png") << path << prefix;
  // Both raster edges and their product are bounded before Poppler allocates.
  if (toolOutput(executable, arguments, 12000).isNull()) {
    return {};
  }
  return QImage(prefix + QStringLiteral(".png"));
}

} // namespace PdfSupport
