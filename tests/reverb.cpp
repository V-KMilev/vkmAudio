// The reverb tank on its own, without a mixer.

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include "vkm_audio/detail/reverb_tank.h"
#include "vkm_audio/device.h"

#include "vkm_test/check.h"

namespace {

using Vkm::Audio::ReverbTank;

constexpr uint32_t RATE  = 48000;
constexpr uint32_t BLOCK = 480;

std::vector<std::vector<float>> tailOfClick(
    ReverbTank& tank,
    uint32_t channels,
    float seconds,
    int channel = -1
) {
    std::vector<std::vector<float>> tail(channels);
    std::vector<float>              in(BLOCK * channels, 0.0f);
    std::vector<float>              out(BLOCK * channels, 0.0f);
    for (uint32_t c = 0; c < channels; ++c) {
        if (channel < 0 || static_cast<int>(c) == channel) in[c] = 1.0f;
    }
    const uint32_t blocks = static_cast<uint32_t>(seconds * RATE) / BLOCK;
    for (uint32_t b = 0; b < blocks; ++b) {
        tank.process(in.data(), out.data(), BLOCK);
        std::fill(in.begin(), in.end(), 0.0f);
        for (uint32_t f = 0; f < BLOCK; ++f) {
            for (uint32_t c = 0; c < channels; ++c) tail[c].push_back(out[f * channels + c]);
        }
    }
    return tail;
}

float decibelsAt(const std::vector<float>& samples, float seconds) {
    const size_t first = static_cast<size_t>(seconds * RATE);
    const size_t count = RATE / 20;
    double sum = 0.0;
    const size_t last = std::min(first + count, samples.size());
    for (size_t i = first; i < last; ++i) sum += static_cast<double>(samples[i]) * samples[i];
    return 10.0f * static_cast<float>(std::log10(sum / static_cast<double>(count) + 1e-30));
}

std::vector<float> tailOf(float decay, float wet, float seconds = 1.0f) {
    ReverbTank tank;
    tank.prepare(RATE, 2);
    tank.setDecay(decay);
    tank.setWet(wet);
    return tailOfClick(tank, 2, seconds)[0];
}

} // namespace

TEST("the reverb of a click has fallen by 60 dB after the decay time, but not after half of it") {
    // The lowest frequencies fall by 60 dB in this time, and the others sooner.
    for (const float decay : {Vkm::Audio::SHORTEST_DECAY, 1.0f, Vkm::Audio::LONGEST_DECAY}) {
        const std::vector<float> tail = tailOf(decay, 1.0f, 0.2f + decay + 0.1f);
        CHECK(decibelsAt(tail, 0.2f) - decibelsAt(tail, 0.2f + decay) >= 60.0f);
        CHECK(decibelsAt(tail, 0.2f) - decibelsAt(tail, 0.2f + decay / 2) < 60.0f);
    }
}

TEST("a level that is no positive number gives no reverb, and a decay past its range is held to it") {
    const float notANumber = std::numeric_limits<float>::quiet_NaN();
    for (const float wet : {0.0f, -1.0f, notANumber, std::numeric_limits<float>::infinity()}) {
        float most = 0.0f;
        for (const float s : tailOf(1.0f, wet, 0.2f)) most = std::max(most, std::abs(s));
        CHECK(most == 0.0f);
    }
    // The level scales the reverb and changes nothing else.
    const std::vector<float> full = tailOf(1.0f, 1.0f, 0.2f);
    const std::vector<float> half = tailOf(1.0f, 0.5f, 0.2f);
    float apart = 0.0f;
    for (size_t i = 0; i < full.size(); ++i) apart = std::max(apart, std::abs(half[i] - 0.5f * full[i]));
    CHECK(apart < 1e-6f);

    const float longest  = Vkm::Audio::LONGEST_DECAY;
    const float shortest = Vkm::Audio::SHORTEST_DECAY;
    CHECK(tailOf(10 * longest, 1.0f) == tailOf(longest, 1.0f));
    CHECK(tailOf(longest, 1.0f) != tailOf(longest / 2, 1.0f));
    CHECK(tailOf(shortest / 100, 1.0f) == tailOf(shortest, 1.0f));
    CHECK(tailOf(notANumber, 1.0f) == tailOf(shortest, 1.0f));
    CHECK(tailOf(shortest, 1.0f) != tailOf(2 * shortest, 1.0f));
}

TEST("a reverb dies away to exact silence and never goes through subnormal floats") {
    ReverbTank tank;
    tank.prepare(RATE, 2);
    tank.setDecay(0.5f);
    tank.setWet(1.0f);
    const auto tail = tailOfClick(tank, 2, 10.0f);

    size_t subnormal  = 0;
    float  lastSecond = 0.0f;
    for (const std::vector<float>& channel : tail) {
        for (size_t i = 0; i < channel.size(); ++i) {
            if (std::fpclassify(channel[i]) == FP_SUBNORMAL) ++subnormal;
            if (i + RATE >= channel.size()) lastSecond = std::max(lastSecond, std::abs(channel[i]));
        }
    }
    CHECK(subnormal == 0u);
    CHECK(lastSecond == 0.0f);
}

TEST("a sound in any input channel rings in every output channel") {
    for (const uint32_t channels : {2u, 3u}) {
        for (uint32_t in = 0; in < channels; ++in) {
            ReverbTank tank;
            tank.prepare(RATE, channels);
            tank.setDecay(1.0f);
            tank.setWet(1.0f);
            const auto tail = tailOfClick(tank, channels, 0.3f, static_cast<int>(in));
            for (uint32_t c = 0; c < channels; ++c) CHECK(decibelsAt(tail[c], 0.1f) > -60.0f);
        }
    }
}
