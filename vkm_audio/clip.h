#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Vkm::Audio {

/**
 * @brief A sound: fully decoded interleaved PCM, and the rate and layout it was written at.
 *
 * Valid by construction: make() alone fills one, refusing what a sound may not be, and decodeFile() makes one by it; what one holds is never changed after, only replaced whole. Any other clip is empty, and plays nothing.
 */
class Clip {
    public:
        static constexpr uint32_t MAX_CHANNELS = 8;  ///< Channel count past which a sound is refused as corrupt rather than read. A rejection threshold, not a capability: 7.1 is the outer edge of authored source material.

        static constexpr uint32_t MAX_SAMPLE_RATE = 384000;  ///< Sample rate past which a clip is refused as corrupt rather than read, well above any rate a sound is recorded at. The rate gives the clip's duration, so a wild one makes the length wrong everywhere it is read.

    public:
        Clip() = default;
        ~Clip() = default;

        Clip(const Clip& other) = default;
        Clip& operator=(const Clip& other) = default;

        Clip(Clip && other) = default;
        Clip& operator=(Clip && other) = default;

    public:
        /**
         * @brief Make @p out a clip of @p samples, when a sound may be so.
         *
         * Refused: a rate or a channel count outside what a sound may have (MAX_SAMPLE_RATE, MAX_CHANNELS), no samples, or samples not in whole frames.
         *
         * @param sampleRate Frames per second, as authored; the mixer resamples if it differs.
         * @param channels   1 = mono, 2 = stereo, up to MAX_CHANNELS.
         * @param samples    Interleaved PCM, moved in.
         * @param out        Made; untouched when refused.
         * @return Why not, worded to follow "cannot be played - "; empty when @p out was made.
         */
        static std::string make(
            uint32_t sampleRate,
            uint32_t channels,
            std::vector<int16_t> samples,
            Clip& out
        );

    public:
        /// Frames per second, as authored; zero for an empty clip.
        uint32_t sampleRate() const { return m_sound ? m_sound->sampleRate : 0; }

        /// 1 = mono, 2 = stereo, up to MAX_CHANNELS; zero for an empty clip.
        uint32_t channels() const { return m_sound ? m_sound->channels : 0; }

        /// Interleaved PCM; none for an empty clip.
        const std::vector<int16_t>& samples() const;

        /// Total samples across all channels; 0 for an empty clip.
        size_t sampleCount() const { return m_sound ? m_sound->samples.size() : 0; }

        /// Length in sample frames, one sample per channel each.
        uint64_t frameCount() const { return m_sound ? sampleCount() / m_sound->channels : 0; }

        /// Length in seconds; 0 for an empty clip.
        float duration() const {
            const float frames = static_cast<float>(frameCount());
            return m_sound ? frames / static_cast<float>(m_sound->sampleRate) : 0.0f;
        }

    private:
        friend class Device;

        /// What make() made, all of it at once: a clip has every part or none.
        struct Sound {
            uint32_t             sampleRate = 0;
            uint32_t             channels   = 0;
            std::vector<int16_t> samples;
        };

    private:
        std::shared_ptr<const Sound> m_sound;  ///< Shared with the voices playing it: a voice on the mixer's thread outlives its clip's owner freeing it. Null for an empty clip, a moved-from one included.
};

} // namespace Vkm::Audio
