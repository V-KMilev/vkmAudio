#include "vkm_audio/clip.h"

#include <utility>

namespace Vkm::Audio {

namespace {

std::string findFault(uint32_t sampleRate, uint32_t channels, uint64_t sampleCount) {
    if (channels == 0 || channels > Clip::MAX_CHANNELS) {
        const std::string most = std::to_string(Clip::MAX_CHANNELS);
        return std::to_string(channels) + " channels is outside the 1.." + most + " a sound may have";
    }
    if (sampleRate == 0 || sampleRate > Clip::MAX_SAMPLE_RATE) {
        const std::string rate    = std::to_string(sampleRate);
        const std::string fastest = std::to_string(Clip::MAX_SAMPLE_RATE);
        return "a sample rate of " + rate + " is outside the 1.." + fastest + " a sound may have";
    }
    if (sampleCount == 0) return "it holds no samples";
    if (sampleCount % channels != 0) {
        const std::string count = std::to_string(sampleCount);
        return count + " samples do not divide into " + std::to_string(channels) + " channels";
    }
    return {};
}

} // namespace

std::string Clip::make(uint32_t sampleRate, uint32_t channels, std::vector<int16_t> samples, Clip& out) {
    std::string fault = findFault(sampleRate, channels, samples.size());
    if (!fault.empty()) return fault;
    const uint64_t frames = samples.size() / channels;
    // Made in the library and not in the header, because the control block refers to the code that frees the samples. In a plugin, that code would go away when the plugin is unloaded before the last voice ends.
    out.m_sound = std::make_shared<const Sound>(Sound{sampleRate, channels, frames, std::move(samples)});
    return {};
}

std::string Clip::makeUnheard(uint32_t sampleRate, uint32_t channels, uint64_t sampleCount, Clip& out) {
    std::string fault = findFault(sampleRate, channels, sampleCount);
    if (!fault.empty()) return fault;
    out.m_sound = std::make_shared<const Sound>(Sound{sampleRate, channels, sampleCount / channels, {}});
    return {};
}

const std::vector<int16_t>& Clip::samples() const {
    static const std::vector<int16_t> s_none;
    return m_sound ? m_sound->samples : s_none;
}

} // namespace Vkm::Audio
