#include "pdf/PdfInspector.h"

#include "pdf/PdfSupport.h"
#include "sources/FileVersion.h"

#include <QFileInfo>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStandardPaths>

PdfInspector::PdfInspector(QObject* parent) : QObject(parent) {
  PdfSupport::limitProcess(m_process);
  m_timeout.setSingleShot(true);
  m_timeout.setInterval(10'000);
  const auto drain = [this] {
    const QByteArray bytes = m_process.readAllStandardOutput();
    if (m_output.size() + bytes.size() > 64 * 1024) {
      m_failure = QStringLiteral("PDF details are too large");
      m_process.kill();
    } else if (m_failure.isEmpty()) {
      m_output += bytes;
    }
    m_diagnostics = (m_diagnostics + m_process.readAllStandardError()).right(4096);
  };
  connect(&m_process, &QProcess::readyReadStandardOutput, this, drain);
  connect(&m_process, &QProcess::readyReadStandardError, this, drain);
  // Drain the final bytes before the completion handler below.
  connect(&m_process, &QProcess::finished, this, drain);
  connect(&m_timeout, &QTimer::timeout, this, [this] {
    m_failure = QStringLiteral("Reading this PDF timed out");
    m_process.kill();
  });
  connect(&m_process, &QProcess::finished, this,
          [this](int exitCode, QProcess::ExitStatus status) {
            m_timeout.stop();
            m_loading = false;
            if (m_path.isEmpty()) return;
            // Changed while pdfinfo read it: read the new version.
            if (FileVersion::key(m_path) != m_version) {
              inspect(m_path);
              return;
            }
            if (status != QProcess::NormalExit || exitCode != 0 || !m_failure.isEmpty()) {
              m_error = m_failure.isEmpty() ? QString::fromLocal8Bit(m_diagnostics).trimmed() : m_failure;
              if (m_error.isEmpty()) m_error = QStringLiteral("Could not read PDF details");
              emit changed();
              return;
            }
            static const QRegularExpression pages(QStringLiteral(R"(^Pages:\s+(\d+)\s*$)"),
                                                  QRegularExpression::MultilineOption);
            const auto match = pages.match(QString::fromLocal8Bit(m_output));
            m_pageCount = match.hasMatch() ? match.captured(1).toInt() : 0;
            if (m_pageCount <= 0) m_error = QStringLiteral("This PDF has no readable pages");
            emit changed();
          });
  connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
    if (error == QProcess::FailedToStart) {
      m_timeout.stop();
      m_loading = false;
      m_error = QStringLiteral("PDF support needs Poppler");
      emit changed();
    }
  });
}

PdfInspector::~PdfInspector() { stop(); }

void PdfInspector::stop() {
  m_timeout.stop();
  const QSignalBlocker blocked(m_process);
  if (m_process.state() != QProcess::NotRunning) {
    m_process.kill();
    m_process.waitForFinished(1000);
  }
}

bool PdfInspector::available() const {
  return !QStandardPaths::findExecutable(QStringLiteral("pdfinfo")).isEmpty();
}

void PdfInspector::inspect(const QString& path) {
  const QString version = FileVersion::key(path);
  if (m_path == path && m_version == version && (m_loading || m_pageCount > 0)) {
    return;
  }
  stop();
  m_path = path;
  m_version = version;
  m_output.clear();
  m_diagnostics.clear();
  m_failure.clear();
  m_pageCount = 0;
  m_error.clear();
  if (!QFileInfo(path).isFile()) {
    m_loading = false;
    m_error = QStringLiteral("That PDF is no longer available");
    emit changed();
    return;
  }
  m_loading = true;
  emit changed();
  m_process.start(QStandardPaths::findExecutable(QStringLiteral("pdfinfo")), {path});
  m_timeout.start();
}

void PdfInspector::clear() {
  stop();
  m_path.clear();
  m_version.clear();
  m_pageCount = 0;
  m_loading = false;
  m_error.clear();
  emit changed();
}
