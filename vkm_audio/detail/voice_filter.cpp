#include "vkm_audio/detail/voice_filter.h"

#include <cmath>
#include <limits>

#include <glm/gtc/constants.hpp>

namespace Vkm::Audio {

void VoiceFilter::prepare(uint32_t sampleRate, uint32_t channels) {
    m_rate = sampleRate;
    m_last.assign(channels, 0.0f);
}

void VoiceFilter::setCutoff(float cutoff) {
    // An infinite cutoff gives a pole of exactly zero.
    const double turns = static_cast<double>(cutoff) / static_cast<double>(m_rate);
    m_pole.store(static_cast<float>(std::exp(-glm::two_pi<double>() * turns)), std::memory_order_relaxed);
}

void VoiceFilter::process(const float* in, float* out, uint32_t frames) {
    if (frames == 0) return;
    const float gain = m_gain.load(std::memory_order_relaxed);
    const float pole = m_pole.load(std::memory_order_relaxed);
    if (!m_heard) {
        m_heard     = true;
        m_heardGain = gain;
        m_heardPole = pole;
    }
    const float  gainStep = (gain - m_heardGain) / static_cast<float>(frames);
    const float  poleStep = (pole - m_heardPole) / static_cast<float>(frames);
    const size_t channels = m_last.size();
    for (uint32_t f = 0; f < frames; ++f) {
        const float at   = static_cast<float>(f + 1);
        const float loud = m_heardGain + gainStep * at;
        const float kept = m_heardPole + poleStep * at;
        for (size_t c = 0; c < channels; ++c) {
            float& last = m_last[c];
            last = (1.0f - kept) * in[f * channels + c] + kept * last;
            out[f * channels + c] = loud * last;
        }
    }
    // A subnormal would never reach zero, and a NaN would never leave.
    for (float& last : m_last) {
        if (!(std::fabs(last) >= std::numeric_limits<float>::min())) last = 0.0f;
    }
    m_heardGain = gain;
    m_heardPole = pole;
}

} // namespace Vkm::Audio
