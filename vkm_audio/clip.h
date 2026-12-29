#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace Vkm::Audio {

/**
 * @brief A sound: its decoded, interleaved PCM samples, with their rate and channel count.
 *
 * It is always either valid or empty. Only make() and makeUnheard() fill one, and the contents never change afterwards. A clip without samples plays nothing.
 */
class Clip {
    public:
        static constexpr uint32_t MAX_CHANNELS = 8;  ///< As many as a 7.1 sound has. More is refused as corrupt.

        static constexpr uint32_t MAX_SAMPLE_RATE = 384000;  ///< In hertz, miniaudio's highest standard rate. A higher one is refused as corrupt.

    public:
        Clip() = default;
        ~Clip() = default;

        Clip(const Clip& other) = default;
        Clip& operator=(const Clip& other) = default;

        Clip(Clip && other) = default;
        Clip& operator=(Clip && other) = default;

    public:
        /**
         * @brief Make @p out a clip of @p samples, if they can be a sound.
         *
         * @param sampleRate Frames per second, as recorded, up to MAX_SAMPLE_RATE. The mixer resamples when its own rate differs.
         * @param channels   1 for mono, 2 for stereo, up to MAX_CHANNELS.
         * @param samples    The interleaved PCM samples, which are moved in. At least one, in whole frames.
         * @param out        The clip made. It is untouched when the sound is refused.
         * @return Why the sound was refused, worded to follow "cannot be played - ", or an empty string when @p out was made.
         */
        static std::string make(
            uint32_t sampleRate,
            uint32_t channels,
            std::vector<int16_t> samples,
            Clip& out
        );

        /**
         * @brief Make @p out a clip that tells a sound's length and holds no samples, for a program that plays nothing, such as a game's server.
         *
         * @param sampleRate  As make() takes it.
         * @param channels    As make() takes it.
         * @param sampleCount How many samples make() would take.
         * @param out         The clip made. It is untouched when the sound is refused.
         * @return What make() returns for such samples.
         */
        static std::string makeUnheard(
            uint32_t sampleRate,
            uint32_t channels,
            uint64_t sampleCount,
            Clip& out
        );

    public:
        /// Frames per second, as recorded, or zero for an empty clip.
        uint32_t sampleRate() const { return m_sound ? m_sound->sampleRate : 0; }

        /// 1 for mono, 2 for stereo, up to MAX_CHANNELS, or zero for an empty clip.
        uint32_t channels() const { return m_sound ? m_sound->channels : 0; }

        /**
         * @brief The interleaved PCM samples.
         *
         * An empty clip has none, and neither has one of makeUnheard().
         */
        const std::vector<int16_t>& samples() const;

        /// The number of samples that it holds, across all channels.
        size_t sampleCount() const { return m_sound ? m_sound->samples.size() : 0; }

        /// The length in frames, where a frame holds one sample for each channel.
        uint64_t frameCount() const { return m_sound ? m_sound->frames : 0; }

        /// The length in seconds, or 0 for an empty clip.
        float duration() const {
            const float frames = static_cast<float>(frameCount());
            return m_sound ? frames / static_cast<float>(m_sound->sampleRate) : 0.0f;
        }

    private:
        friend class Device;

        /// What make() or makeUnheard() made, as one object, so that a clip has every part or none.
        struct Sound {
            uint32_t             sampleRate = 0;
            uint32_t             channels   = 0;
            uint64_t             frames     = 0;
            std::vector<int16_t> samples;  ///< Empty in a clip of makeUnheard().
        };

    private:
        std::shared_ptr<const Sound> m_sound;  ///< Shared with the voices that play it, which may outlive the clip. Null for an empty clip.
};

} // namespace Vkm::Audio
