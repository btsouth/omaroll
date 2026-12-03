#pragma once

#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>

// The page count of the PDF in the library's preview, read with pdfinfo off
// the GUI thread. Reading the PDF itself is the document viewer's job.
class PdfInspector final : public QObject {
  Q_OBJECT
  Q_PROPERTY(QString path READ path NOTIFY changed)
  Q_PROPERTY(int pageCount READ pageCount NOTIFY changed)
  Q_PROPERTY(bool loading READ loading NOTIFY changed)
  Q_PROPERTY(QString error READ error NOTIFY changed)
  Q_PROPERTY(bool available READ available CONSTANT)

public:
  explicit PdfInspector(QObject* parent = nullptr);
  ~PdfInspector() override;
  [[nodiscard]] QString path() const { return m_path; }
  [[nodiscard]] int pageCount() const { return m_pageCount; }
  [[nodiscard]] bool loading() const { return m_loading; }
  [[nodiscard]] QString error() const { return m_error; }
  [[nodiscard]] bool available() const;
  Q_INVOKABLE void inspect(const QString& path);
  Q_INVOKABLE void clear();

signals:
  void changed();

private:
  void stop();

  QProcess m_process;
  QTimer m_timeout;
  QString m_path;
  QString m_version;
  QByteArray m_output;
  QByteArray m_diagnostics;
  QString m_failure;
  int m_pageCount = 0;
  bool m_loading = false;
  QString m_error;
};
