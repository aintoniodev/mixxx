#pragma once

#ifndef WGLWIDGET_H
#error "Do not include this file, include wglwidget.h instead"
#endif

#include <QGLWidget>

class WGLWidget : public QGLWidget {
  public:
    WGLWidget(QWidget* pParent);

    bool isContextValid() const;
    bool shouldRender() const;
    void makeCurrentIfNeeded();

    /// There is no notification when the content is lost, because updates are
    /// disabled. So it must always be drawn again.
    bool takeContentInvalidated() {
        return true;
    }

  protected:
    QPaintDevice* paintDevice() {
        return this;
    }
};
