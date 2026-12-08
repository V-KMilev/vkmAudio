#include "vkm_audio/clip.h"

#include <utility>

namespace Vkm::Audio {

std::string Clip::make(uint32_t sampleRate, uint32_t channels, std::vector<int16_t> samples, Clip& out) {
    if (channels == 0 || channels > MAX_CHANNELS) {
        const std::string most = std::to_string(MAX_CHANNELS);
        return std::to_string(channels) + " channels is outside the 1.." + most + " a sound may have";
    }
    if (sampleRate == 0 || sampleRate > MAX_SAMPLE_RATE) {
        const std::string rate    = std::to_string(sampleRate);
        const std::string fastest = std::to_string(MAX_SAMPLE_RATE);
        return "a sample rate of " + rate + " is outside the 1.." + fastest + " a sound may have";
    }
    if (samples.empty()) return "it holds no samples";
    if (samples.size() % channels != 0) {
        const std::string count = std::to_string(samples.size());
        return count + " samples do not divide into " + std::to_string(channels) + " channels";
    }
    // Made in the library and not in the header, because the control block refers to the code that frees the samples. In a plugin, that code would go away when the plugin is unloaded before the last voice ends.
    out.m_sound = std::make_shared<const Sound>(Sound{sampleRate, channels, std::move(samples)});
    return {};
}

const std::vector<int16_t>& Clip::samples() const {
    static const std::vector<int16_t> s_none;
    return m_sound ? m_sound->samples : s_none;
}

} // namespace Vkm::Audio
