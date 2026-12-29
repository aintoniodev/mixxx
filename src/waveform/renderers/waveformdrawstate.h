#pragma once

#include <vector>

/// The values a waveform picture depends on. Two equal states give the same
/// picture, so a frame can be skipped if the state is the same as the state of
/// the frame that is on screen.
class WaveformDrawState {
  public:
    void clear() {
        // Keeps the capacity, to not allocate for every frame.
        m_values.clear();
        m_alwaysRedraw = false;
    }

    void append(double value) {
        m_values.push_back(value);
    }

    /// For content that changes with time, like blinking, or that is not
    /// covered by the appended values.
    void setAlwaysRedraw() {
        m_alwaysRedraw = true;
    }

    bool isSamePicture(const WaveformDrawState& other) const {
        return !m_alwaysRedraw && !other.m_alwaysRedraw && m_values == other.m_values;
    }

  private:
    std::vector<double> m_values;
    bool m_alwaysRedraw{false};
};
