#pragma once

#include "waveformrenderersignalbase.h"

class ControlObject;

class QtVSyncTestRenderer : public WaveformRendererSignalBase {
  public:
    explicit QtVSyncTestRenderer(WaveformWidgetRenderer* waveformWidgetRenderer);
    virtual ~QtVSyncTestRenderer();

    virtual void onSetup(const QDomNode &node);
    virtual void draw(QPainter* painter, QPaintEvent* event);
    void appendDrawState(WaveformDrawState* pState) const override {
        // Shows something else with every frame
        WaveformRendererAbstract::appendDrawState(pState);
    }

  private:
    int m_drawcount;
};
