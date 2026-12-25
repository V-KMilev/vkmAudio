#pragma once

#include <atomic>
#include <cstdint>
#include <limits>
#include <vector>

namespace Vkm::Audio {

/**
 * @brief A voice's low-pass of one pole, which falls 6 dB an octave as sound through a wall does, and its gain after it.
 *
 * The main thread sets both, as atomics. The mixer's thread moves to them in a straight line across its next block, so neither steps. After prepare(), it alone uses everything else.
 */
class VoiceFilter {
    public:
        static constexpr float OPEN = std::numeric_limits<float>::infinity();  ///< The cutoff at which every sample passes as it is.

    public:
        VoiceFilter() = default;
        ~VoiceFilter() = default;

        VoiceFilter(const VoiceFilter& other) = delete;
        VoiceFilter& operator=(const VoiceFilter& other) = delete;

        VoiceFilter(VoiceFilter && other) = delete;
        VoiceFilter& operator=(VoiceFilter && other) = delete;

    public:
        /**
         * @brief Set up the filter.
         *
         * It allocates, so call it before the mixer's thread reads the filter.
         *
         * @param sampleRate The rate that the filter runs at.
         * @param channels   How many interleaved channels go in and come out.
         */
        void prepare(uint32_t sampleRate, uint32_t channels);

        /// Set the linear gain, which must be finite.
        void setGain(float gain) { m_gain.store(gain, std::memory_order_relaxed); }

        /// Set the cutoff, in hertz, or OPEN.
        void setCutoff(float cutoff);

        /**
         * @brief Filter the next block.
         *
         * The first one starts at what is set, and each later one where the last ended.
         *
         * @param in     Interleaved, with the channel count given to prepare(). A sample that is not finite spoils only its own block.
         * @param out    Interleaved. It may be the same memory as @p in.
         * @param frames How many frames to process.
         */
        void process(const float* in, float* out, uint32_t frames);

    private:
        uint32_t           m_rate = 48000;
        std::vector<float> m_last;            ///< What the pole gave last, for each channel.
        std::atomic<float> m_gain{1.0f};
        std::atomic<float> m_pole{0.0f};      ///< The share of the last output in the next one.
        bool               m_heard     = false;  ///< Whether a block has been filtered, so that the two below are set.
        float              m_heardGain = 0.0f;   ///< Where the last block ended.
        float              m_heardPole = 0.0f;
};

} // namespace Vkm::Audio
