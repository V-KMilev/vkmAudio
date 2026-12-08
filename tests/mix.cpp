// What the ear hears of a voice, where the voice seems to be, and the room's reverb.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "vkm_log/assert.h"

#include "vkm_audio/detail/occlusion.h"
#include "vkm_audio/detail/reverb_tank.h"
#include "vkm_audio/detail/voice_filter.h"
#include "vkm_audio/device.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"
#include "mixing.h"

using namespace Mixing;
using Vkm::Audio::Device;
using Vkm::Audio::Rolloff;
using Vkm::Audio::VoiceParams;

namespace {

constexpr float NOT_A_NUMBER = std::numeric_limits<float>::quiet_NaN();
constexpr float INFINITE     = std::numeric_limits<float>::infinity();

std::vector<int16_t> sineOf(size_t length) {
    // Whole periods, so the end meets the start.
    std::vector<int16_t> samples(length);
    for (size_t i = 0; i < length; ++i) {
        const float phase = 2.0f * glm::pi<float>() * 4.0f * static_cast<float>(i) / static_cast<float>(length);
        samples[i] = static_cast<int16_t>(std::lround(16384.0f * std::sin(phase)));
    }
    return samples;
}

std::vector<int16_t> passes(const std::vector<int16_t>& pass, size_t count) {
    std::vector<int16_t> samples;
    for (size_t i = 0; i < count; ++i) samples.insert(samples.end(), pass.begin(), pass.end());
    return samples;
}

Block playedFrom(const Vkm::Audio::Clip& clip, const VoiceParams& params, size_t frames) {
    Device device;
    openMix(device);
    REQUIRE(device.play(clip, params) != 0u);
    return render(device, frames);
}

int firstDifference(const Block& a, const Block& b) {
    for (size_t f = 0; f < std::min(a.frames(), b.frames()); ++f) {
        if (a.at(f, 0) != b.at(f, 0) || a.at(f, 1) != b.at(f, 1)) return static_cast<int>(f);
    }
    return a.frames() == b.frames() ? -1 : static_cast<int>(std::min(a.frames(), b.frames()));
}

} // namespace

TEST("an offline mix with a voice makes sound, and one without is silent") {
    Device device;
    std::vector<float> frames(256 * CHANNELS, 1.0f);
    CHECK(device.render(frames.data(), 256) == 0u);

    openMix(device);
    const Block quiet = render(device, 4800);
    CHECK(quiet.peak() == 0.0f);

    REQUIRE(device.play(tone(440.0f, 1.0f), flat()) != 0u);
    const Block heard = render(device, 4800);
    CHECK(heard.rms(0) > 0.2f);
    CHECK(heard.rms(1) > 0.2f);
}

TEST("a positioned voice is louder in the nearer ear and crosses over as it passes the listener") {
    Device device;
    openMix(device);
    VoiceParams params = at({8.0f, 0.0f, -1.0f});
    const auto  voice  = device.play(tone(300.0f, 2.0f), params);
    REQUIRE(voice != 0u);

    // From the right, past the front, to the left.
    float lastShare = 2.0f;
    int rising = 0;
    float first = 0.0f;
    for (float x = 8.0f; x >= -8.0f; x -= 2.0f) {
        params.position.x = x;
        device.updateVoice(voice, params);
        render(device, 1024);
        const Block block = render(device, 2048);
        const float share = block.rms(1) / (block.rms(0) + block.rms(1));
        if (x == 8.0f) first = share;
        if (share > lastShare + 1e-4f) ++rising;
        lastShare = share;
    }
    CHECK(first > 0.7f);
    CHECK(lastShare < 0.3f);
    CHECK(rising == 0);
}

TEST("a stereo clip leans as it moves, but its right channel is never heard from the left") {
    // Only the right channel holds a tone.
    std::vector<int16_t> samples(2 * RATE);
    for (size_t f = 0; f < RATE; ++f) {
        const float phase = 2.0f * glm::pi<float>() * 500.0f * static_cast<float>(f) / RATE;
        samples[2 * f + 1] = static_cast<int16_t>(12000.0f * std::sin(phase));
    }
    Device device;
    openMix(device);
    VoiceParams params = at({-6.0f, 0.0f, -1.0f});
    params.loop = true;
    const auto voice = device.play(clipOf(samples, 2), params);
    REQUIRE(voice != 0u);

    float leftHeard = 0.0f;
    float quietest  = 1.0f;
    float loudest   = 0.0f;
    for (const float x : {-6.0f, -2.0f, 0.0f, 2.0f, 6.0f}) {
        params.position.x = x;
        device.updateVoice(voice, params);
        const Block block = render(device, 4096);
        leftHeard = std::max(leftHeard, block.rms(0));
        quietest  = std::min(quietest, block.rms(1, 1024));
        loudest   = std::max(loudest, block.rms(1, 1024));
    }
    CHECK(leftHeard == 0.0f);
    CHECK(quietest > 0.0f);
    CHECK(loudest > quietest * 1.2f);
}

TEST("linear rolloff falls in a straight line from the near distance to silence at the far one") {
    const Vkm::Audio::Clip clip = steady(1.0f);
    const float full = levelOf(clip, at({0.0f, 0.0f, -2.0f}, 2.0f, 10.0f));
    REQUIRE(full > 0.1f);
    CHECK_NEAR(levelOf(clip, at({0.0f, 0.0f, -0.5f}, 2.0f, 10.0f)) / full, 1.0f, 0.01f);
    CHECK_NEAR(levelOf(clip, at({0.0f, 0.0f, -4.0f}, 2.0f, 10.0f)) / full, 0.75f, 0.01f);
    CHECK_NEAR(levelOf(clip, at({0.0f, 0.0f, -6.0f}, 2.0f, 10.0f)) / full, 0.5f, 0.01f);
    CHECK_NEAR(levelOf(clip, at({0.0f, 0.0f, -8.0f}, 2.0f, 10.0f)) / full, 0.25f, 0.01f);
    CHECK(levelOf(clip, at({0.0f, 0.0f, -10.0f}, 2.0f, 10.0f)) < full * 1e-3f);
    CHECK(levelOf(clip, at({0.0f, 0.0f, -30.0f}, 2.0f, 10.0f)) < full * 1e-3f);
}

TEST("inverse rolloff falls as one over the distance and still ends in silence at the far one") {
    const auto bent = [](float nearDistance, float distance, float farDistance) {
        return (nearDistance / distance - nearDistance / farDistance) / (1.0f - nearDistance / farDistance);
    };
    const auto ahead = [](VoiceParams params, float distance) {
        params.position = {0.0f, 0.0f, -distance};
        return params;
    };
    VoiceParams params = at({0.0f, 0.0f, -1.0f}, 1.0f, 11.0f);
    params.rolloff = Rolloff::Inverse;
    const Vkm::Audio::Clip clip = steady(1.0f);
    const float full = levelOf(clip, params);
    REQUIRE(full > 0.1f);
    CHECK_NEAR(levelOf(clip, ahead(params, 0.5f)) / full, 1.0f, 0.01f);
    for (const float distance : {2.0f, 5.0f, 9.0f}) {
        CHECK_NEAR(levelOf(clip, ahead(params, distance)) / full, bent(1.0f, distance, 11.0f), 0.01f);
    }
    CHECK(levelOf(clip, ahead(params, 11.0f)) < full * 1e-3f);
    CHECK(levelOf(clip, ahead(params, 40.0f)) < full * 1e-3f);

    // A near distance below a centimeter counts as a centimeter.
    VoiceParams close = params;
    close.minDistance = 0.001f;
    CHECK_NEAR(levelOf(clip, ahead(close, 0.02f)) / full, bent(0.01f, 0.02f, 11.0f), 0.01f);

    // A far distance that is not above the near one, so the voice does not fade.
    VoiceParams endless = params;
    endless.maxDistance = 0.5f;
    CHECK_NEAR(levelOf(clip, ahead(endless, 100.0f)) / full, 1.0f, 0.01f);

    // The ear moves away from a voice that nobody updates.
    Device device;
    openMix(device);
    REQUIRE(device.play(clip, params) != 0u);
    render(device, 2048);
    const float atStart = render(device, 2048).level();
    device.listen(Vkm::Audio::Listener{{0.0f, 0.0f, 4.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}});
    render(device, 2048);
    CHECK_NEAR(render(device, 2048).level() / atStart, bent(1.0f, 5.0f, 11.0f), 0.01f);
}

TEST("a positioned voice is out of earshot once it is past its far distance") {
    const Vkm::Audio::Clip clip = steady(1.0f);
    // The ear of a new device is at the origin. Without an ear, nothing is out of earshot.
    Device ears;
    CHECK(ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, 10.0f)));
    ears.listen(std::nullopt);
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, 10.0f)));
    ears.listen(Vkm::Audio::Listener{{0.0f, 0.0f, 50.0f}});
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, 45.0f}, 1.0f, 10.0f)));
    ears.listen(Vkm::Audio::Listener{});
    for (const Rolloff rolloff : {Rolloff::Linear, Rolloff::Inverse}) {
        VoiceParams inside = at({0.0f, 0.0f, -8.0f}, 1.0f, 10.0f);
        inside.rolloff = rolloff;
        VoiceParams beyond = inside;
        beyond.position.z = -12.0f;
        CHECK(!ears.isOutOfEarshot(inside));
        CHECK(levelOf(clip, inside) > 1e-3f);
        CHECK(ears.isOutOfEarshot(beyond));
        CHECK(levelOf(clip, beyond) == 0.0f);
    }

    // A far distance under a centimeter silences a voice too, and so does being exactly at it.
    for (const Rolloff rolloff : {Rolloff::Linear, Rolloff::Inverse}) {
        for (const auto& [distance, far] : {std::pair{0.007f, 0.005f}, std::pair{0.003f, 0.005f}, std::pair{10.0f, 10.0f}}) {
            VoiceParams params = at({0.0f, 0.0f, -distance}, 0.0f, far);
            params.rolloff = rolloff;
            CHECK(ears.isOutOfEarshot(params) == (distance >= far));
            CHECK(ears.isOutOfEarshot(params) == (levelOf(clip, params) == 0.0f));
        }
    }

    // A voice that nobody updates falls silent once the ear moves to its far distance.
    Device moved;
    openMix(moved);
    moved.listen(Vkm::Audio::Listener{{0.0f, 0.0f, -5.0f}});
    REQUIRE(moved.play(clip, at({0.0f, 0.0f, -10.0f}, 0.0f, 10.0f)) != 0u);
    render(moved, 2048);
    CHECK(render(moved, 2048).level() > 1e-3f);
    moved.listen(Vkm::Audio::Listener{});
    render(moved, 2048);
    CHECK(render(moved, 4096).level() == 0.0f);

    VoiceParams flatAway = flat();
    flatAway.position    = {0.0f, 0.0f, -100.0f};
    flatAway.maxDistance = 10.0f;
    CHECK(!ears.isOutOfEarshot(flatAway));
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, 0.5f)));
    // A far distance of NaN counts as 0, so the voice keeps its gain at any distance. The mixer silences a voice whose place is not finite.
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, NOT_A_NUMBER)));
    CHECK(ears.isOutOfEarshot(at({NOT_A_NUMBER, 0.0f, -8.0f}, 1.0f, 10.0f)));
    CHECK(ears.isOutOfEarshot(at({INFINITE, 0.0f, -8.0f}, 1.0f, 10.0f)));
}

TEST("without a listener a positioned voice is silent and a flat one plays on") {
    Device device;
    openMix(device);
    device.listen(std::nullopt);
    REQUIRE(device.play(steady(1.0f), at({0.0f, 0.0f, -2.0f})) != 0u);
    render(device, 2048);
    CHECK(render(device, 2048).peak() == 0.0f);

    REQUIRE(device.play(steady(1.0f), flat()) != 0u);
    render(device, 1024);
    CHECK(render(device, 2048).level() > 0.1f);

    // With an ear again, the positioned voice is heard beside the other one.
    const float flatOnly = render(device, 2048).level();
    device.listen(Vkm::Audio::Listener{});
    render(device, 2048);
    CHECK(render(device, 2048).level() > flatOnly * 1.2f);
}

TEST("a volume, a distance or an occlusion that is negative or not finite never breaks the mix") {
    for (const float bad : {-1.0f, INFINITE, -INFINITE, NOT_A_NUMBER}) {
        Device device;
        openMix(device);
        VoiceParams loud = flat();
        loud.volume = bad;
        REQUIRE(device.play(steady(1.0f), loud) != 0u);
        render(device, 1024);
        CHECK(render(device, 2048).peak() == 0.0f);

        for (int field = 0; field < 3; ++field) {
            VoiceParams params = at({1.0f, 0.0f, -3.0f}, 1.0f, 20.0f);
            if (field == 0) params.minDistance = bad;
            if (field == 1) params.maxDistance = bad;
            if (field == 2) params.occlusion = bad;
            REQUIRE(device.play(tone(200.0f, 1.0f), params) != 0u);
        }
        REQUIRE(device.play(tone(250.0f, 1.0f), flat()) != 0u);
        const Block block = render(device, 4096);
        CHECK(block.finite());
        CHECK(block.level() > 0.1f);
        CHECK(block.peak() < 8.0f);
    }

    // Such a master gain is silence, and so is such a bus gain.
    for (const float bad : {-0.5f, INFINITE, NOT_A_NUMBER}) {
        Device device;
        openMix(device);
        device.setMasterGain(bad);
        CHECK(device.masterGain() == 0.0f);
        REQUIRE(device.play(steady(1.0f), flat()) != 0u);
        const Block block = render(device, 2048);
        CHECK(block.finite());
        CHECK(block.peak() == 0.0f);

        Device bus;
        openMix(bus);
        bus.setBusGain(0, bad);
        REQUIRE(bus.play(steady(1.0f), flat()) != 0u);
        const Block onBus = render(bus, 2048);
        CHECK(onBus.finite());
        CHECK(onBus.peak() == 0.0f);
    }
}

TEST("a voice plays under its bus's gain and the master gain, and the voices that play follow a change at once") {
    Device device;
    openMix(device);
    const Vkm::Audio::Clip clip = steady(2.0f);
    VoiceParams music = flat(0.5f);
    music.bus = 1;
    REQUIRE(device.play(clip, music) != 0u);
    REQUIRE(device.play(clip, flat()) != 0u);
    const auto settled = [&device] {
        render(device, 1024);
        return render(device, 1024).level();
    };
    // steady() is at half of full scale.
    CHECK_NEAR(settled(), 0.75f, 1e-4f);

    device.setBusGain(1, 0.5f);
    CHECK_NEAR(settled(), 0.625f, 1e-4f);
    // A voice that names no bus is on bus 0.
    device.setBusGain(0, 0.0f);
    CHECK_NEAR(settled(), 0.125f, 1e-4f);
    device.setMasterGain(0.5f);
    CHECK_NEAR(settled(), 0.0625f, 1e-4f);
    device.setBusGain(2, 0.0f);
    CHECK_NEAR(settled(), 0.0625f, 1e-4f);
}

TEST("a mixer opens with the ear and the master gain that were set while none was open") {
    Device device;
    device.listen(Vkm::Audio::Listener{{0.0f, 0.0f, 100.0f}});
    device.setMasterGain(0.5f);
    CHECK(device.masterGain() == 0.5f);
    REQUIRE(device.openOffline(RATE, CHANNELS));
    REQUIRE(device.play(steady(1.0f), flat()) != 0u);
    REQUIRE(device.play(steady(1.0f), at({0.0f, 0.0f, -2.0f}, 1.0f, 10.0f)) != 0u);
    render(device, 1024);
    // steady() is at half of full scale, and the voice with a place is too far from the ear to add to it.
    CHECK_NEAR(render(device, 2048).level(), 0.25f, 1e-4f);
}

TEST("a mixer opens with the bus gains that were set while none was open") {
    Device device;
    device.setBusGain(3, 0.5f);
    REQUIRE(device.openOffline(RATE, CHANNELS));
    VoiceParams params = flat();
    params.bus = 3;
    REQUIRE(device.play(steady(1.0f), params) != 0u);
    render(device, 1024);
    CHECK_NEAR(render(device, 1024).level(), 0.25f, 1e-4f);
}

TEST("a voice that gets quieter with distance is silent at a place that is not finite, with either rolloff") {
    for (const Rolloff rolloff : {Rolloff::Linear, Rolloff::Inverse}) {
        for (const float bad : {INFINITE, NOT_A_NUMBER}) {
            VoiceParams params = at({bad, 0.0f, -2.0f}, 1.0f, 20.0f);
            params.rolloff = rolloff;
            Device device;
            openMix(device);
            REQUIRE(device.play(steady(1.0f), params) != 0u);
            render(device, 1024);
            const Block block = render(device, 2048);
            CHECK(block.finite());
            CHECK(block.peak() == 0.0f);
        }
    }
}

TEST("a voice goes through its clip as fast as its pitch says") {
    for (const float pitch : {0.5f, 2.0f}) {
        Device device;
        openMix(device);
        VoiceParams params = flat();
        params.pitch = pitch;
        const auto voice = device.play(steady(2.0f), params);
        REQUIRE(voice != 0u);
        render(device, RATE / 2);
        CHECK_NEAR(device.voiceCursor(voice), 0.5f * pitch, 0.02f);
    }
}

TEST("a pitch below MIN_PITCH or above MAX_PITCH plays at that limit") {
    const float slowest = VoiceParams::MIN_PITCH;
    const float fastest = VoiceParams::MAX_PITCH;
    // How far a voice gets into its clip in one second of the mix, and whether it still plays.
    const auto heardAt = [&](float pitch, bool* playing = nullptr) {
        Device device;
        openMix(device);
        VoiceParams params = flat();
        params.pitch = pitch;
        const auto voice = device.play(steady(2 * fastest), params);
        REQUIRE(voice != 0u);
        render(device, RATE);
        if (playing) *playing = device.isVoiceActive(voice);
        return device.voiceCursor(voice);
    };
    const float atSlowest = heardAt(slowest);
    CHECK(atSlowest > 0.0f);
    CHECK(heardAt(2 * slowest) > atSlowest);
    for (const float pitch : {0.0f, -1.0f, slowest / 2, NOT_A_NUMBER}) {
        bool playing = false;
        CHECK(heardAt(pitch, &playing) == atSlowest);
        CHECK(playing);
    }
    const float atFastest = heardAt(fastest);
    CHECK(heardAt(fastest / 2) < atFastest);
    for (const float pitch : {2 * fastest, 1e9f, INFINITE}) {
        bool playing = false;
        CHECK(heardAt(pitch, &playing) == atFastest);
        CHECK(playing);
    }
}

TEST("a looping voice goes from its clip's end back to the start and plays on") {
    Device device;
    openMix(device);
    VoiceParams params = flat();
    params.loop = true;
    const auto voice = device.play(steady(0.25f), params);
    REQUIRE(voice != 0u);
    // In 1.1 seconds, a clip of a quarter second plays four times and is a tenth of a second into the fifth.
    render(device, RATE + RATE / 10);
    CHECK_NEAR(device.voiceCursor(voice), 0.1f, 0.02f);
    CHECK(render(device, 1024).level() > 0.1f);
    device.update();
    CHECK(device.isVoiceActive(voice));

    // A seek to the end starts the next pass.
    device.seekVoice(voice, 10.0f);
    render(device, 480);
    CHECK(device.voiceCursor(voice) < 0.02f);
    CHECK(device.isVoiceActive(voice));
}

TEST("a looping voice's cursor is always below its clip's length, and that of an ended one is the length") {
    const Vkm::Audio::Clip clip = steady(0.05f);
    for (const bool loops : {true, false}) {
        Device device;
        openMix(device);
        VoiceParams params = flat();
        params.loop = loops;
        const auto voice = device.play(clip, params);
        REQUIRE(voice != 0u);
        // Blocks shorter than the 512 frames that the mixer reads ahead, so some end between the read of the clip's last frame and that of its first.
        int   seams  = 0;
        float before = 0.0f;
        for (int block = 0; block < 200; ++block) {
            render(device, 64);
            const float cursor = device.voiceCursor(voice);
            if (loops) CHECK(cursor < clip.duration());
            if (cursor < before) ++seams;
            before = cursor;
        }
        // Five passes and a third.
        CHECK(seams == (loops ? 5 : 0));
        if (loops) continue;
        CHECK(before == clip.duration());
        // The voice has ended, so a loop that is switched on now starts no pass.
        params.loop = true;
        device.updateVoice(voice, params);
        CHECK(!device.isVoiceActive(voice));
        CHECK(device.voiceCursor(voice) == clip.duration());
    }

    // Over twelve minutes. The seek goes to the last frame, whose time as a float is the same as the clip's length.
    const Vkm::Audio::Clip lasting = clipOf(std::vector<int16_t>(size_t{1} << 25), 1, 44100);
    Device device;
    openMix(device);
    VoiceParams params = flat();
    params.loop = true;
    const auto voice = device.play(lasting, params);
    REQUIRE(voice != 0u);
    device.seekVoice(voice, lasting.duration());
    CHECK(device.voiceCursor(voice) < lasting.duration());
}

TEST("a looping voice joins its clip's end to its start without a gap, at every rate and pitch") {
    // The loop must sound like a clip that holds the same passes one after the other. One length is shorter than the 512 frames that miniaudio reads at a time.
    for (const uint32_t rate : {48000u, 44100u, 24000u}) {
        for (const float pitch : {0.5f, 1.0f, 1.3f}) {
            for (const size_t length : {size_t{100}, size_t{512}, size_t{1000}}) {
                for (const bool sine : {false, true}) {
                    std::vector<int16_t> pass(length, 16384);
                    if (sine) pass = sineOf(length);
                    VoiceParams params = flat();
                    params.pitch = pitch;
                    const Block written = playedFrom(clipOf(passes(pass, 8000 / length + 1), 1, rate), params, 4800);
                    params.loop = true;
                    const Block looped = playedFrom(clipOf(pass, 1, rate), params, 4800);
                    CHECK(looped.peak() > 0.49f);
                    CHECK(firstDifference(looped, written) == -1);
                }
            }
        }
    }
}

TEST("a loop that is switched on or off as the clip ends takes effect without a gap") {
    const std::vector<int16_t> pass = sineOf(1000);
    for (const bool loops : {true, false}) {
        Device device;
        openMix(device);
        VoiceParams params = flat();
        params.loop = !loops;
        const auto voice = device.play(clipOf(pass, 1), params);
        REQUIRE(voice != 0u);
        // The mixer has read the clip's last frames by now, and plays them soon.
        Block heard = render(device, 990);
        params.loop = loops;
        device.updateVoice(voice, params);
        const Block after = render(device, 3000);
        heard.samples.insert(heard.samples.end(), after.samples.begin(), after.samples.end());

        const Block written = playedFrom(clipOf(passes(pass, loops ? 5 : 1), 1), flat(), 3990);
        CHECK(firstDifference(heard, written) == -1);
        CHECK(device.isVoiceActive(voice) == loops);
    }
}

TEST("an occluded voice is quieter and duller") {
    namespace Acoustics = Vkm::Audio::Acoustics;
    for (const float occlusion : {0.5f, 1.0f}) {
        VoiceParams open     = flat();
        VoiceParams occluded = flat();
        occluded.occlusion = occlusion;
        const Vkm::Audio::Clip low  = tone(46.875f, 1.0f);
        const Vkm::Audio::Clip high = tone(9375.0f, 1.0f);
        const float lowKept  = levelOf(low, occluded) / levelOf(low, open);
        const float highKept = levelOf(high, occluded) / levelOf(high, open);
        CHECK_NEAR(lowKept, Acoustics::occludedGain(occlusion), 0.02f);
        // Far above its cutoff, a one-pole low-pass keeps about cutoff / frequency of the sound.
        const float above = Acoustics::occludedCutoff(occlusion) / 9375.0f;
        CHECK(highKept < Acoustics::occludedGain(occlusion) * std::min(1.0f, 1.5f * above));
        CHECK(highKept < lowKept * 0.8f);
    }
    // Without occlusion there is no filter.
    CHECK_NEAR(levelOf(tone(9375.0f, 1.0f), flat()) / levelOf(tone(46.875f, 1.0f), flat()), 1.0f, 0.01f);

    // An occlusion outside 0..1 sounds like the nearest end of that range.
    const Vkm::Audio::Clip clip = tone(46.875f, 1.0f);
    for (const auto& [beyond, end] : {std::pair{3.0f, 1.0f}, std::pair{-2.0f, 0.0f}}) {
        VoiceParams past = flat();
        VoiceParams held = flat();
        past.occlusion = beyond;
        held.occlusion = end;
        CHECK_NEAR(levelOf(clip, past), levelOf(clip, held), 1e-6f);
    }
}

TEST("a voice at full volume that nothing occludes is heard sample for sample") {
    // Every value that a sample can have, starting with one that is not silent.
    std::vector<int16_t> samples(size_t{1} << 16);
    for (size_t i = 0; i < samples.size(); ++i) samples[i] = static_cast<int16_t>(static_cast<uint16_t>(i * 40503 + 1));
    const Block heard = playedFrom(clipOf(samples, 1), flat(), samples.size() + 64);
    size_t first = 0;
    while (first < 64 && heard.at(first, 0) == 0.0f) ++first;
    size_t wrong = 0;
    for (size_t i = 0; i < samples.size(); ++i) {
        const float sample = static_cast<float>(samples[i]) / 32768.0f;
        if (heard.at(first + i, 0) != sample || heard.at(first + i, 1) != sample) ++wrong;
    }
    CHECK(wrong == 0u);
}

TEST("a change of a voice's volume or occlusion is spread over a block, so that it does not click") {
    constexpr size_t BLOCK = 480;
    VoiceParams open     = flat();
    VoiceParams silent   = flat(0.0f);
    VoiceParams occluded = flat();
    occluded.occlusion = 1.0f;
    for (const auto& [from, to] : {std::pair{silent, open}, std::pair{open, silent}, std::pair{open, occluded}, std::pair{occluded, open}}) {
        // The clip changes by at most this much from one frame to the next.
        const float own = 0.5f * 2.0f * glm::pi<float>() * 100.0f / RATE;
        Device device;
        openMix(device);
        const auto voice = device.play(tone(100.0f, 1.0f), from);
        REQUIRE(voice != 0u);
        // To a peak of the tone, where a step would be the largest.
        Block heard = render(device, 5 * BLOCK + BLOCK / 4);
        device.updateVoice(voice, to);
        const Block after = render(device, 4 * BLOCK);
        heard.samples.insert(heard.samples.end(), after.samples.begin(), after.samples.end());
        float step = 0.0f;
        for (size_t f = 1; f < heard.frames(); ++f) step = std::max(step, std::abs(heard.at(f, 0) - heard.at(f - 1, 0)));
        CHECK(step < own + 2.0f * 0.5f / BLOCK);
        CHECK(step >= 0.5f * own);
    }
}

TEST("a change of the master gain is spread over a block, and one made while nothing plays is over before the next sound") {
    constexpr size_t BLOCK = 480;
    Device device;
    openMix(device);
    const auto voice = device.play(steady(1.0f), flat());
    REQUIRE(voice != 0u);
    render(device, 4 * BLOCK);
    device.setMasterGain(0.0f);
    const Block fall = render(device, 4 * BLOCK);
    // steady() is at half of full scale.
    float step = 0.5f - fall.at(0, 0);
    for (size_t f = 1; f < fall.frames(); ++f) step = std::max(step, fall.at(f - 1, 0) - fall.at(f, 0));
    CHECK(step < 2.0f * 0.5f / BLOCK);
    CHECK(fall.at(fall.frames() - 1, 0) == 0.0f);

    device.stopVoice(voice);
    device.setMasterGain(1.0f);
    render(device, 4 * BLOCK);
    device.setMasterGain(0.0f);
    render(device, 4 * BLOCK);
    REQUIRE(device.play(steady(1.0f), flat()) != 0u);
    CHECK(render(device, 4 * BLOCK).peak() == 0.0f);
}

TEST("a voice's filter falls to exactly zero in silence, and forgets a sample that is not finite") {
    constexpr uint32_t BLOCK  = 512;
    const float        cutoff = Vkm::Audio::Acoustics::occludedCutoff(1.0f);
    // The frames in which a sample of 1 falls below the smallest normal float, at the slowest fall.
    const double pole   = std::exp(-2.0 * glm::pi<double>() * cutoff / RATE);
    const auto   frames = static_cast<size_t>(std::log(std::numeric_limits<float>::min()) / std::log(pole));
    for (const float first : {1.0f, std::numeric_limits<float>::quiet_NaN()}) {
        Vkm::Audio::VoiceFilter filter;
        filter.prepare(RATE, 1);
        filter.setCutoff(cutoff);
        std::vector<float> block(BLOCK, 0.0f);
        block[0] = first;
        filter.process(block.data(), block.data(), BLOCK);
        for (size_t done = BLOCK; done <= frames + 2 * BLOCK; done += BLOCK) {
            std::fill(block.begin(), block.end(), 0.0f);
            filter.process(block.data(), block.data(), BLOCK);
        }
        CHECK(block.back() == 0.0f);
    }
}

TEST("a clip is heard to its last sample, whatever its length") {
    // Only the clip's last sample is loud. miniaudio reads a clip 512 frames at a time.
    for (const uint32_t channels : {1u, 2u}) {
        for (const size_t length : {size_t{1}, size_t{2}, size_t{511}, size_t{512}, size_t{513}, size_t{1000}, size_t{RATE + 7}}) {
            for (const bool ringing : {false, true}) {
                Device device;
                openMix(device);
                device.setRoomReverb(1.0f, 0.5f);
                std::vector<int16_t> samples(length * channels, 0);
                for (uint32_t c = 0; c < channels; ++c) samples[(length - 1) * channels + c] = 32767;
                VoiceParams params = flat();
                params.reverb = ringing;
                REQUIRE(device.play(clipOf(std::move(samples), channels), params) != 0u);
                CHECK(render(device, length + 4800).peak() == 32767.0f / 32768.0f);
                if (ringing) CHECK(render(device, 4800).level() > 0.0f);
            }
        }
    }
}

TEST("a voice in the room rings on after it ends, until stopAllVoices() silences it") {
    const auto tailAfterBurst = [](float wet, bool reverb, Block* after) {
        Device device;
        openMix(device);
        device.setRoomReverb(1.0f, wet);
        VoiceParams params = flat();
        params.reverb = reverb;
        REQUIRE(device.play(tone(400.0f, 0.05f), params) != 0u);
        render(device, 4800);
        // Well after the burst, so only the room is heard.
        const Block tail = render(device, 9600);
        if (after) {
            device.stopAllVoices();
            render(device, 1024);
            *after = render(device, 4800);
        }
        return tail.level();
    };

    CHECK(tailAfterBurst(0.5f, false, nullptr) == 0.0f);
    Block       stopped;
    const float full = tailAfterBurst(0.5f, true, &stopped);
    CHECK(full > 1e-3f);
    CHECK(stopped.peak() == 0.0f);
    CHECK_NEAR(tailAfterBurst(0.25f, true, nullptr) / full, 0.5f, 0.01f);
    CHECK(tailAfterBurst(0.0f, true, nullptr) == 0.0f);
}

TEST("the room rings with the decay and the level that were set") {
    // What the device adds to a click, one sample at full level, must equal what a tank alone gives with the same settings.
    Device device;
    openMix(device);
    device.setRoomReverb(1.0f, 0.5f);
    VoiceParams params = flat();
    params.reverb = true;
    REQUIRE(device.play(clipOf(std::vector<int16_t>{32767}, 1), params) != 0u);
    const Block heard = render(device, RATE);

    Vkm::Audio::ReverbTank tank;
    tank.prepare(RATE, CHANNELS);
    tank.setDecay(1.0f);
    tank.setWet(0.5f);
    // The voice's resampler delays the click.
    size_t at = 0;
    while (at < heard.frames() && heard.at(at, 0) != 32767.0f / 32768.0f) ++at;
    REQUIRE(at < heard.frames());
    std::vector<float> click(RATE * CHANNELS, 0.0f);
    std::vector<float> ringing(RATE * CHANNELS, 0.0f);
    click[at * CHANNELS] = click[at * CHANNELS + 1] = 32767.0f / 32768.0f;
    tank.process(click.data(), ringing.data(), RATE);
    float apart = 0.0f;
    float most  = 0.0f;
    for (size_t i = 0; i < click.size(); ++i) {
        apart = std::max(apart, std::abs(heard.samples[i] - click[i] - ringing[i]));
        most  = std::max(most, std::abs(ringing[i]));
    }
    REQUIRE(most > 0.0f);
    CHECK(apart == 0.0f);
}

TEST("a mixer opens with the room that was set while none was open") {
    const auto tail = [](Device& device) {
        VoiceParams params = flat();
        params.reverb = true;
        REQUIRE(device.play(tone(400.0f, 0.05f), params) != 0u);
        render(device, 4800);
        return render(device, 9600).level();
    };
    Device device;
    device.setRoomReverb(1.0f, 0.5f);
    openMix(device);
    CHECK(tail(device) > 1e-3f);
    device.close();
    openMix(device);
    CHECK(tail(device) > 1e-3f);
}

TEST("a voice in the room is itself as loud as one outside it") {
    const auto heardIn = [](bool reverb) {
        Device device;
        openMix(device);
        // At a level of zero, only the voice itself is heard.
        device.setRoomReverb(1.0f, 0.0f);
        VoiceParams params = flat();
        params.reverb = reverb;
        REQUIRE(device.play(tone(400.0f, 1.0f), params) != 0u);
        render(device, 2048);
        return render(device, 4096).level();
    };
    const float out = heardIn(false);
    REQUIRE(out > 0.0f);
    CHECK_NEAR(heardIn(true) / out, 1.0f, 1e-4f);
}

TEST("stopAllVoices() silences the room, however short the mixer's blocks are") {
    // Two are shorter than the fade of a stop, which is 240 frames, and one is longer.
    for (const size_t block : {64u, 128u, 1024u}) {
        Device device;
        openMix(device);
        device.setRoomReverb(1.0f, 0.5f);
        VoiceParams params = flat();
        params.reverb = true;
        REQUIRE(device.play(tone(400.0f, 1.0f), params) != 0u);
        for (size_t frame = 0; frame < 4800; frame += block) render(device, block);
        device.stopAllVoices();
        // Longer than the fade.
        for (size_t frame = 0; frame < 1024; frame += block) render(device, block);
        float after = 0.0f;
        for (size_t frame = 0; frame < 4800; frame += block) {
            after = std::max(after, render(device, block).peak());
        }
        CHECK(after == 0.0f);
    }
}

TEST("a voice that is taken out of the room stops feeding its reverb") {
    const auto tailAfterStop = [](bool ringing) {
        Device device;
        openMix(device);
        device.setRoomReverb(0.5f, 0.5f);
        VoiceParams params = flat();
        params.loop   = true;
        params.reverb = true;
        const auto voice = device.play(tone(400.0f, 1.0f), params);
        REQUIRE(voice != 0u);
        render(device, 4800);

        params.reverb = ringing;
        device.updateVoice(voice, params);
        // After one second at a decay of half a second, what the voice put in before is 120 dB down.
        render(device, RATE);
        device.stopVoice(voice);
        render(device, 1024);
        return render(device, 4800).level();
    };
    CHECK(tailAfterStop(true) > 1e-3f);
    CHECK(tailAfterStop(false) < 1e-5f);
}

TEST("opening a mixer of another kind is refused, or stops the program with asserts on") {
    // The same mixer again succeeds in every build.
    Device same;
    REQUIRE(same.openOffline(RATE, 6));
    CHECK(same.openOffline(RATE, 6));

    // Another shape, or a device, does not. Each runs in a child process, because an assert stops the program.
    const std::vector<std::pair<std::function<bool(Device&)>, std::string>> others = {
        {[](Device& device) { return device.openOffline(RATE, 2); }, "Another mixer is open"},
        {[](Device& device) { return device.open(); }, "A mixer with no device is open"},
    };
    for (const auto& other : others) {
        const auto ended = Vkm::Test::inChild([&other] {
            Device device;
            REQUIRE(device.openOffline(RATE, 6));
            if (other.first(device)) std::_Exit(1);
        });
        if (Vkm::Log::ASSERTS) {
            CHECK(ended == Vkm::Test::Ended::Stopped);
        } else {
            CHECK(ended == Vkm::Test::Ended::Returned);
            CHECK(Vkm::Test::countInLog(other.second) == 1);
        }
    }
}

TEST("a render into no buffer is refused, or stops the program with asserts on") {
    // Zero frames need no buffer, in any build.
    Device device;
    openMix(device);
    CHECK(device.render(nullptr, 0) == 0u);

    const auto ended = Vkm::Test::inChild([] {
        Device child;
        openMix(child);
        if (child.render(nullptr, 16) != 0u) std::_Exit(1);
    });
    if (Vkm::Log::ASSERTS) {
        CHECK(ended == Vkm::Test::Ended::Stopped);
    } else {
        CHECK(ended == Vkm::Test::Ended::Returned);
        CHECK(Vkm::Test::countInLog("render() into no buffer") == 1);
    }
}
