// The mix: what the ear hears of a voice, where it stands, and the room it rings in.

#include <cmath>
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

} // namespace

TEST("an offline mix of one voice makes sound, of none silence, and says how many frames it wrote") {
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

TEST("a positioned mono voice is louder in the ear it is beside, and crosses over as it passes the listener") {
    Device device;
    openMix(device);
    VoiceParams params = at({8.0f, 0.0f, -1.0f});
    const auto  voice  = device.play(tone(300.0f, 2.0f), params);
    REQUIRE(voice != 0u);

    // From the right, across the front, to the left: the right ear's share falls all the way.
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
    // Silence on the left, a tone on the right.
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

TEST("linear rolloff: full volume inside the near distance, a straight line to silence at the far one") {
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

TEST("inverse rolloff: full volume inside the near distance, then as 1/distance bent to silence at the far one, as the ear moves too") {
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

    // A near distance under a centimeter is taken as one.
    VoiceParams close = params;
    close.minDistance = 0.001f;
    CHECK_NEAR(levelOf(clip, ahead(close, 0.02f)) / full, bent(0.01f, 0.02f, 11.0f), 0.01f);

    // A range with no far is not faded.
    VoiceParams endless = params;
    endless.maxDistance = 0.5f;
    CHECK_NEAR(levelOf(clip, ahead(endless, 100.0f)) / full, 1.0f, 0.01f);

    // The ear walks off from a voice nothing updates.
    Device device;
    openMix(device);
    REQUIRE(device.play(clip, params) != 0u);
    render(device, 2048);
    const float atStart = render(device, 2048).level();
    device.listen(Vkm::Audio::Listener{{0.0f, 0.0f, 4.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}}, 1.0f);
    render(device, 2048);
    CHECK_NEAR(render(device, 2048).level() / atStart, bent(1.0f, 5.0f, 11.0f), 0.01f);
}

TEST("a positioned voice past its far distance from the ear is out of earshot, as the mix hears it, and a flat one, one with no far or one with no ear never is") {
    const Vkm::Audio::Clip clip = steady(1.0f);
    // A new device's ear is at the origin; with none, nothing is out of earshot.
    Device ears;
    CHECK(ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, 10.0f)));
    ears.listen(std::nullopt, 1.0f);
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, 10.0f)));
    ears.listen(Vkm::Audio::Listener{{0.0f, 0.0f, 50.0f}}, 1.0f);
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, 45.0f}, 1.0f, 10.0f)));
    ears.listen(Vkm::Audio::Listener{}, 1.0f);
    for (const Rolloff rolloff : {Rolloff::Linear, Rolloff::Inverse}) {
        VoiceParams inside = at({0.0f, 0.0f, -8.0f}, 1.0f, 10.0f);
        inside.rolloff = rolloff;
        VoiceParams beyond = inside;
        beyond.position.z = -12.0f;
        CHECK(!ears.isOutOfEarshot(inside));
        CHECK(levelOf(clip, inside) > 1e-3f);
        CHECK(ears.isOutOfEarshot(beyond));
        CHECK(levelOf(clip, beyond) < 1e-5f);
    }

    VoiceParams flatAway = flat();
    flatAway.position    = {0.0f, 0.0f, -100.0f};
    flatAway.maxDistance = 10.0f;
    CHECK(!ears.isOutOfEarshot(flatAway));
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, 0.5f)));
    // A NaN far distance is read as the mixer reads it: no far. A place not finite is as far as the mixer hears it.
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, NOT_A_NUMBER)));
    CHECK(ears.isOutOfEarshot(at({NOT_A_NUMBER, 0.0f, -8.0f}, 1.0f, 10.0f)));
    CHECK(ears.isOutOfEarshot(at({INFINITE, 0.0f, -8.0f}, 1.0f, 10.0f)));
}

TEST("with no listener a positioned voice is silent and a flat one plays on") {
    Device device;
    openMix(device);
    device.listen(std::nullopt, 1.0f);
    REQUIRE(device.play(steady(1.0f), at({0.0f, 0.0f, -2.0f})) != 0u);
    render(device, 2048);
    CHECK(render(device, 2048).peak() == 0.0f);

    REQUIRE(device.play(steady(1.0f), flat()) != 0u);
    render(device, 1024);
    CHECK(render(device, 2048).level() > 0.1f);

    // An ear again, and the positioned one is heard beside it.
    const float flatOnly = render(device, 2048).level();
    device.listen(Vkm::Audio::Listener{}, 1.0f);
    render(device, 2048);
    CHECK(render(device, 2048).level() > flatOnly * 1.2f);
}

TEST("a negative, infinite or NaN gain, distance or occlusion is heard as silence or nothing, never as a broken mix") {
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

    // The master gain likewise: anything but a finite non-negative number is silence.
    for (const float bad : {-0.5f, INFINITE, NOT_A_NUMBER}) {
        Device device;
        openMix(device);
        device.listen(Vkm::Audio::Listener{}, bad);
        CHECK(device.masterVolume() == 0.0f);
        REQUIRE(device.play(steady(1.0f), flat()) != 0u);
        const Block block = render(device, 2048);
        CHECK(block.finite());
        CHECK(block.peak() == 0.0f);
    }
    // Set with no mixer open, the ear and the gain are the ones it opens with.
    Device device;
    device.listen(Vkm::Audio::Listener{{0.0f, 0.0f, 100.0f}}, 0.5f);
    CHECK(device.masterVolume() == 0.5f);
    REQUIRE(device.openOffline(RATE, CHANNELS));
    REQUIRE(device.play(steady(1.0f), flat()) != 0u);
    REQUIRE(device.play(steady(1.0f), at({0.0f, 0.0f, -2.0f}, 1.0f, 10.0f)) != 0u);
    render(device, 1024);
    const float half = render(device, 2048).level();
    device.listen(Vkm::Audio::Listener{{0.0f, 0.0f, 100.0f}}, 1.0f);
    render(device, 1024);
    CHECK_NEAR(half / render(device, 2048).level(), 0.5f, 0.01f);
}

TEST("a fading voice at a place that is not finite is silent, whatever its rolloff") {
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

TEST("a voice's cursor runs at its pitch: half as fast at 0.5, twice as fast at 2") {
    for (const float pitch : {0.5f, 2.0f}) {
        Device device;
        openMix(device);
        VoiceParams params = flat();
        params.pitch = pitch;
        const auto voice = device.play(steady(2.0f), params);
        REQUIRE(voice != 0u);
        // Half a second of the mix: a quarter of a second into the clip at 0.5, a second at 2.
        render(device, RATE / 2);
        CHECK_NEAR(device.voiceCursor(voice), 0.5f * pitch, 0.02f);
    }
}

TEST("a pitch is held to MIN_PITCH..MAX_PITCH: zero, one below it or NaN plays at MIN_PITCH and one past MAX_PITCH at it, so no voice's clock stops or races") {
    const float slowest = VoiceParams::MIN_PITCH;
    const float fastest = VoiceParams::MAX_PITCH;
    // How far into its clip a voice alone is after a second of the mix, and whether it plays on: the clip longer than the fastest reaches.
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

TEST("a looping voice wraps past its clip's end to the start and plays on, active") {
    Device device;
    openMix(device);
    VoiceParams params = flat();
    params.loop = true;
    const auto voice = device.play(steady(0.25f), params);
    REQUIRE(voice != 0u);
    // 1.1 seconds of a quarter-second clip: four times through, and a tenth of a second into the fifth.
    render(device, RATE + RATE / 10);
    CHECK_NEAR(device.voiceCursor(voice), 0.1f, 0.02f);
    CHECK(render(device, 1024).level() > 0.1f);
    device.update();
    CHECK(device.isVoiceActive(voice));
}

TEST("an occluded voice is quieter by occludedGain and duller: what is above its cutoff falls further") {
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
        // A one-pole low-pass keeps about cutoff / frequency of what is far above it.
        const float above = Acoustics::occludedCutoff(occlusion) / 9375.0f;
        CHECK(highKept < Acoustics::occludedGain(occlusion) * std::min(1.0f, 1.5f * above));
        CHECK(highKept < lowKept * 0.8f);
    }
    // No occlusion, no filter: a high tone passes as whole as a low one.
    CHECK_NEAR(levelOf(tone(9375.0f, 1.0f), flat()) / levelOf(tone(46.875f, 1.0f), flat()), 1.0f, 0.01f);

    // Past either end, an occlusion is heard as that end.
    const Vkm::Audio::Clip clip = tone(46.875f, 1.0f);
    for (const auto& [beyond, end] : {std::pair{3.0f, 1.0f}, std::pair{-2.0f, 0.0f}}) {
        VoiceParams past = flat();
        VoiceParams held = flat();
        past.occlusion = beyond;
        held.occlusion = end;
        CHECK_NEAR(levelOf(clip, past), levelOf(clip, held), 1e-6f);
    }
}

TEST("a clip is heard to its last sample, dry and in the room, whatever its length: under a mix block, one block, and past whole blocks") {
    // Its last sample at full level, the rest silent: what a mixer that drops a clip's end would lose. miniaudio mixes a block of 512 frames.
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

TEST("a voice ringing in the room rings on after it ends, at the level set, and stopAllVoices silences the tail") {
    const auto tailAfterBurst = [](float wet, bool reverb, Block* after) {
        Device device;
        openMix(device);
        device.setRoomReverb(1.0f, wet);
        VoiceParams params = flat();
        params.reverb = reverb;
        REQUIRE(device.play(tone(400.0f, 0.05f), params) != 0u);
        render(device, 4800);
        // Well past the burst: what is heard is the room.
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

    // Its decay and level are the ones set: over a second, what the device adds to a click, one sample at full level, is the tail a tank alone set to them gives it, which tests/reverb.cpp holds to its decay.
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
    // The click where the mix put it, behind the voice's resampler.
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

TEST("a room set with no mixer open is the one a mixer opens with, after a close too") {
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

TEST("a voice ringing in the room is heard dry as loud as one out of it") {
    const auto heardIn = [](bool reverb) {
        Device device;
        openMix(device);
        // No tail: what is heard is the voice alone.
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

TEST("stopAllVoices silences the room under a voice still sounding, however short the mixer's blocks") {
    // Shorter than a stop's ramp, and longer.
    for (const size_t block : {64u, 128u, 1024u}) {
        Device device;
        openMix(device);
        device.setRoomReverb(1.0f, 0.5f);
        VoiceParams params = flat();
        params.reverb = true;
        REQUIRE(device.play(tone(400.0f, 1.0f), params) != 0u);
        for (size_t frame = 0; frame < 4800; frame += block) render(device, block);
        device.stopAllVoices();
        // Past the ramp, with room to spare.
        for (size_t frame = 0; frame < 1024; frame += block) render(device, block);
        float after = 0.0f;
        for (size_t frame = 0; frame < 4800; frame += block) {
            after = std::max(after, render(device, block).peak());
        }
        CHECK(after == 0.0f);
    }
}

TEST("a playing voice taken out of the room stops feeding its reverb, so the tail it left dies away") {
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
        // A second at half a second's decay: what it put in before is 120 dB down.
        render(device, RATE);
        device.stopVoice(voice);
        render(device, 1024);
        return render(device, 4800).level();
    };
    CHECK(tailAfterStop(true) > 1e-3f);
    CHECK(tailAfterStop(false) < 1e-5f);
}

TEST("a second open of another mixer is refused and said, or stops the program where asserts run") {
    // The same mixer again is the one open, in every build.
    Device same;
    REQUIRE(same.openOffline(RATE, 6));
    CHECK(same.openOffline(RATE, 6));

    // Another shape, or a device, is not: each in a child of its own, as an assert stops it at once.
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

TEST("a render into no buffer is refused and said, or stops the program where asserts run") {
    // No frames need none, in every build.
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
