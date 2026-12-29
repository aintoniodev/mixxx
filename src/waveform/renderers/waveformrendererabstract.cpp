#include "waveformrendererabstract.h"

#include "waveform/renderers/waveformdrawstate.h"

WaveformRendererAbstract::WaveformRendererAbstract(WaveformWidgetRenderer* waveformWidgetRenderer)
        : m_waveformRenderer(waveformWidgetRenderer),
          m_dirty(true),
          m_scaleFactor(1.0) {
}

WaveformRendererAbstract::~WaveformRendererAbstract() {
}

void WaveformRendererAbstract::appendDrawState(WaveformDrawState* pState) const {
    pState->setAlwaysRedraw();
}
