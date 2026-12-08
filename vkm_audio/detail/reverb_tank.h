#pragma once

#include <atomic>
#include <cstdint>
#include <vector>

namespace Vkm::Audio {

/**
 * @brief A room's reverb: Schroeder's design with Jezar's tunings, damped combs in parallel and then all-passes in series.
 *
 * The main thread sets the decay, the level and the request for silence, which are atomics. After prepare(), the mixer's thread alone uses everything else.
 */
class ReverbTank {
    public:
        ReverbTank() = default;
        ~ReverbTank() = default;

        ReverbTank(const ReverbTank& other) = delete;
        ReverbTank& operator=(const ReverbTank& other) = delete;

        ReverbTank(ReverbTank && other) = delete;
        ReverbTank& operator=(ReverbTank && other) = delete;

    public:
        /**
         * @brief Set up the delay lines, and clear any reverb left in them.
         *
         * It allocates, so call it before the mixer's thread reads the tank.
         *
         * @param sampleRate The rate that the tank runs at.
         * @param channels   How many interleaved channels go in and come out.
         */
        void prepare(uint32_t sampleRate, uint32_t channels);

        /**
         * @brief Set how long the lowest frequencies of the reverb take to fall by 60 dB.
         *
         * The higher ones fall sooner.
         *
         * @param seconds Held to SHORTEST_DECAY..LONGEST_DECAY. A non-finite one counts as the shortest.
         */
        void setDecay(float seconds);

        /**
         * @brief Set the reverb's level beside the dry sound.
         *
         * @param wet A linear level. One that is not above 0, or not finite, silences the reverb.
         */
        void setWet(float wet);

        /**
         * @brief End the reverb: the next block fades it out, and then the delay lines are empty.
         *
         * Sound that goes in after that block makes reverb again, so first disconnect what feeds the tank.
         */
        void silence() { m_silencing.store(true, std::memory_order_release); }

        /**
         * @brief Write the reverb of @p in into @p out, without the dry sound, scaled by the level.
         *
         * Every input channel feeds every output channel.
         *
         * @param in     Interleaved, with the channel count given to prepare(). Null counts as silence, and so does a frame with a sample that is not finite.
         * @param out    Interleaved. It must not be the same memory as @p in.
         * @param frames How many frames to process.
         */
        void process(const float* in, float* out, uint32_t frames);

    private:
        struct Line {
            std::vector<float> buffer;
            uint32_t           at       = 0;
            float              feedback = 0.0f;  ///< For a comb, how much of each echo goes round again.
            float              damped   = 0.0f;  ///< For a comb, the state of its one-pole low-pass.
        };

    private:
        /// Work out the combs' feedback again, if the decay has changed.
        void retune();

    private:
        uint32_t           m_rate       = 48000;
        uint32_t           m_channels   = 0;
        std::vector<Line>  m_combs;      ///< All of the first channel, then those of the next.
        std::vector<Line>  m_allpasses;  ///< The same.
        std::atomic<float> m_decay{1.0f};
        std::atomic<float> m_wet{0.0f};
        std::atomic<bool>  m_silencing{false};
        float              m_tunedDecay = -1.0f;
};

} // namespace Vkm::Audio
