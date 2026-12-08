#include "vkm_audio/detail/reverb_tank.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "vkm_audio/device.h"

namespace Vkm::Audio {

namespace {

constexpr std::array<uint32_t, 4> COMB_SAMPLES    = {1116, 1188, 1277, 1356};  ///< The lengths of each channel's combs, and then of its all-passes, in samples at 44.1 kHz. These, the spread and the all-passes' feedback are Jezar's.
constexpr std::array<uint32_t, 2> ALLPASS_SAMPLES = {556, 441};
constexpr double                  TUNED_RATE      = 44100.0;

constexpr uint32_t SPREAD_SAMPLES = 23;  ///< How much longer each next channel's lines are, which makes the reverb sound wide.

constexpr float DAMPING = 0.25f;  ///< How strongly the low-pass in a comb's feedback works. A higher one makes the reverb dull sooner, as soft walls do.

constexpr float ALLPASS_FEEDBACK = 0.5f;

constexpr float INPUT_GAIN = 0.12f;  ///< On the way into the combs, whose echoes are added together.

constexpr float INAUDIBLE = 1e-20f;  ///< A value below this is set to zero, so that no gain in the tank makes a subnormal float.

uint32_t scaled(uint32_t samples, uint32_t rate) {
    const double length = std::round(static_cast<double>(samples) * static_cast<double>(rate) / TUNED_RATE);
    return std::max<uint32_t>(1, static_cast<uint32_t>(length));
}

float flushed(float value) {
    // A fading reverb would end in subnormal floats, which are slow on x86 for as long as the mixer runs.
    return std::abs(value) < INAUDIBLE ? 0.0f : value;
}

} // namespace

void ReverbTank::prepare(uint32_t sampleRate, uint32_t channels) {
    m_rate     = sampleRate;
    m_channels = channels;
    m_combs.assign(static_cast<size_t>(channels) * COMB_SAMPLES.size(), Line{});
    m_allpasses.assign(static_cast<size_t>(channels) * ALLPASS_SAMPLES.size(), Line{});
    for (uint32_t c = 0; c < channels; ++c) {
        const uint32_t spread = c * SPREAD_SAMPLES;
        for (size_t i = 0; i < COMB_SAMPLES.size(); ++i) {
            Line& line = m_combs[c * COMB_SAMPLES.size() + i];
            line.buffer.assign(scaled(COMB_SAMPLES[i] + spread, m_rate), 0.0f);
        }
        for (size_t i = 0; i < ALLPASS_SAMPLES.size(); ++i) {
            Line& line = m_allpasses[c * ALLPASS_SAMPLES.size() + i];
            line.buffer.assign(scaled(ALLPASS_SAMPLES[i] + spread, m_rate), 0.0f);
        }
    }
    m_tunedDecay = -1.0f;
    retune();
}

void ReverbTank::setDecay(float seconds) {
    const float held = std::isfinite(seconds) ? std::clamp(seconds, SHORTEST_DECAY, LONGEST_DECAY) : SHORTEST_DECAY;
    m_decay.store(held, std::memory_order_relaxed);
}

void ReverbTank::setWet(float wet) {
    m_wet.store(std::isfinite(wet) ? std::max(0.0f, wet) : 0.0f, std::memory_order_relaxed);
}

void ReverbTank::retune() {
    const float decay = m_decay.load(std::memory_order_relaxed);
    if (decay == m_tunedDecay) return;
    m_tunedDecay = decay;
    // A comb of d samples falls by 60 dB in the decay's seconds when each pass keeps 10^(-3 d / (decay * rate)) of it.
    for (Line& comb : m_combs) {
        const float d = static_cast<float>(comb.buffer.size());
        comb.feedback = std::pow(10.0f, -3.0f * d / (decay * static_cast<float>(m_rate)));
    }
}

void ReverbTank::process(const float* in, float* out, uint32_t frames) {
    retune();
    const float wet = m_wet.load(std::memory_order_relaxed);
    // Pairs with the release in silence().
    const bool silencing = m_silencing.exchange(false, std::memory_order_acquire);
    const size_t combs   = COMB_SAMPLES.size();
    const size_t alls    = ALLPASS_SAMPLES.size();
    for (uint32_t f = 0; f < frames; ++f) {
        // A sudden cut would click.
        const float fade = silencing ? 1.0f - static_cast<float>(f + 1) / static_cast<float>(frames) : 1.0f;
        float mono = 0.0f;
        if (in != nullptr) {
            for (uint32_t c = 0; c < m_channels; ++c) mono += in[f * m_channels + c];
        }
        // One bad sample would stay in the lines for good.
        mono = std::isfinite(mono) ? mono * INPUT_GAIN : 0.0f;
        for (uint32_t c = 0; c < m_channels; ++c) {
            float sum = 0.0f;
            for (size_t i = 0; i < combs; ++i) {
                Line& comb = m_combs[c * combs + i];
                const float echo = comb.buffer[comb.at];
                comb.damped          = flushed(echo * (1.0f - DAMPING) + comb.damped * DAMPING);
                comb.buffer[comb.at] = mono + comb.damped * comb.feedback;
                comb.at              = (comb.at + 1) % static_cast<uint32_t>(comb.buffer.size());
                sum += echo;
            }
            for (size_t i = 0; i < alls; ++i) {
                Line& pass = m_allpasses[c * alls + i];
                const float echo = pass.buffer[pass.at];
                pass.buffer[pass.at] = flushed(sum + echo * ALLPASS_FEEDBACK);
                pass.at              = (pass.at + 1) % static_cast<uint32_t>(pass.buffer.size());
                sum                  = echo - sum;
            }
            out[f * m_channels + c] = sum * wet * fade;
        }
    }
    if (!silencing) return;
    for (Line& comb : m_combs) {
        std::fill(comb.buffer.begin(), comb.buffer.end(), 0.0f);
        comb.damped = 0.0f;
    }
    for (Line& pass : m_allpasses) std::fill(pass.buffer.begin(), pass.buffer.end(), 0.0f);
}

} // namespace Vkm::Audio
