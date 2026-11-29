#pragma once

#include <QGuiApplication>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QString>
#include <QtGlobal>

// Qt 6.12.1 with the offscreen platform, GLX and the OpenGL scene graph draws
// only into a 100x100 region at the bottom-left of the window, the size of the
// offscreen plugin's GLX dummy window. The rest of grabWindow() is undefined,
// and later frames stay that way. Qt 6.12.0 draws correctly with the same
// Mesa, as do xcb and a real GPU on 6.12.1. The upstream report text is in the
// pull request that added this. Assertions that read pixels outside that
// corner are expected to fail only there, with Abort, so they run normally on
// any other Qt and an unexpected pass on 6.12.1 shows up as a failure.
// The window's own renderer is asked, since the static
// QQuickWindow::graphicsApi() does not reflect QT_QUICK_BACKEND=software.
inline bool qt6121OffscreenGlDrawsOnlyACorner(QQuickWindow* window) {
  QSGRendererInterface* renderer = window ? window->rendererInterface() : nullptr;
  return QLatin1String(qVersion()) == QLatin1String("6.12.1") &&
         QGuiApplication::platformName() == QLatin1String("offscreen") && renderer &&
         renderer->graphicsApi() == QSGRendererInterface::OpenGL;
}

#define OMAROLL_XFAIL_QT6121_OFFSCREEN_GL(window, dataTag)                                           \
  do {                                                                                              \
    if (qt6121OffscreenGlDrawsOnlyACorner(window))                                                  \
      QEXPECT_FAIL(dataTag, "Qt 6.12.1 offscreen GLX draws only a 100x100 corner", Abort);          \
  } while (false)
