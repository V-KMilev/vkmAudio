#pragma once

// Clips that the tests make, and a mix rendered offline into a buffer.

#include <cmath>
#include <cstdint>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include "vkm_audio/clip.h"
#include "vkm_audio/device.h"

#include "vkm_test/check.h"

namespace Mixing {

constexpr uint32_t RATE     = 48000;
constexpr uint32_t CHANNELS = 2;

/// A clip of the interleaved @p samples.
inline Vkm::Audio::Clip clipOf(std::vector<int16_t> samples, uint32_t channels, uint32_t rate = RATE) {
    Vkm::Audio::Clip clip;
    REQUIRE(Vkm::Audio::Clip::make(rate, channels, std::move(samples), clip) == "");
    return clip;
}

/// A mono sine that lasts @p seconds, where an @p amplitude of 1 is full scale.
inline Vkm::Audio::Clip tone(float hz, float seconds, float amplitude = 0.5f, uint32_t rate = RATE) {
    std::vector<int16_t> samples(static_cast<size_t>(seconds * static_cast<float>(rate)));
    for (size_t i = 0; i < samples.size(); ++i) {
        const float phase = 2.0f * glm::pi<float>() * hz * static_cast<float>(i) / static_cast<float>(rate);
        samples[i] = static_cast<int16_t>(std::lround(32767.0f * amplitude * std::sin(phase)));
    }
    return clipOf(std::move(samples), 1, rate);
}

/// A mono clip in which every sample is @p value, so any sample of the mix shows the voice's gain.
inline Vkm::Audio::Clip steady(float seconds, int16_t value = 16384) {
    return clipOf(std::vector<int16_t>(static_cast<size_t>(seconds * RATE), value), 1);
}

/// Interleaved stereo frames from the mixer.
struct Block {
    std::vector<float> samples;

    size_t frames() const { return samples.size() / CHANNELS; }
    float  at(size_t frame, int channel) const { return samples[frame * CHANNELS + channel]; }

    /// The root mean square of @p channel, from frame number @p first on.
    float rms(int channel, size_t first = 0) const {
        double sum = 0.0;
        for (size_t f = first; f < frames(); ++f) sum += static_cast<double>(at(f, channel)) * at(f, channel);
        if (frames() <= first) return 0.0f;
        return static_cast<float>(std::sqrt(sum / static_cast<double>(frames() - first)));
    }

    /// The root mean square of both channels together.
    float level(size_t first = 0) const {
        const float left  = rms(0, first);
        const float right = rms(1, first);
        return std::sqrt(0.5f * (left * left + right * right));
    }

    float peak() const {
        float most = 0.0f;
        for (const float s : samples) most = std::max(most, std::abs(s));
        return most;
    }

    bool finite() const {
        for (const float s : samples) {
            if (!std::isfinite(s)) return false;
        }
        return true;
    }
};

/// The next @p frames frames of @p device's mix.
inline Block render(Vkm::Audio::Device& device, size_t frames) {
    Block block;
    block.samples.assign(frames * CHANNELS, 0.0f);
    const uint64_t written = device.render(block.samples.data(), frames);
    CHECK(written == frames);
    return block;
}

/// Opens an offline mixer with the ear at the origin, looking down -Z, with Y up.
inline void openMix(Vkm::Audio::Device& device) {
    REQUIRE(device.openOffline(RATE, CHANNELS));
    device.listen(Vkm::Audio::Listener{});
}

/// A voice with no place in the world, which is heard as it is.
inline Vkm::Audio::VoiceParams flat(float volume = 1.0f) {
    Vkm::Audio::VoiceParams params;
    params.spatial = false;
    params.volume  = volume;
    return params;
}

/// A voice at @p position that gets quieter between @p nearDistance and @p farDistance.
inline Vkm::Audio::VoiceParams at(glm::vec3 position, float nearDistance = 1.0f, float farDistance = 50.0f) {
    Vkm::Audio::VoiceParams params;
    params.position    = position;
    params.minDistance = nearDistance;
    params.maxDistance = farDistance;
    return params;
}

/// The level of @p clip, played once, after the mixer has had one block to settle.
inline float levelOf(const Vkm::Audio::Clip& clip, const Vkm::Audio::VoiceParams& params) {
    Vkm::Audio::Device device;
    openMix(device);
    const Vkm::Audio::VoiceId voice = device.play(clip, params);
    REQUIRE(voice != 0u);
    render(device, 2048);
    return render(device, 4096).level();
}

} // namespace Mixing
