// What the ear hears of a voice, where the voice seems to be, and the room's reverb.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "vkm_audio/detail/occlusion.h"
#include "vkm_audio/device.h"

#include "vkm_test/check.h"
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

TEST("a voice gets quieter from its near distance to its far one along its rolloff") {
    const auto bent = [](float nearDistance, float distance, float farDistance) {
        return (nearDistance / distance - nearDistance / farDistance) / (1.0f - nearDistance / farDistance);
    };
    const struct {
        Rolloff rolloff;
        float   nearDistance;
        float   farDistance;
        float   distance;
        float   share;
    } places[] = {
        {Rolloff::Linear, 2.0f, 10.0f, 0.5f, 1.0f},
        {Rolloff::Linear, 2.0f, 10.0f, 4.0f, 0.75f},
        {Rolloff::Linear, 2.0f, 10.0f, 6.0f, 0.5f},
        {Rolloff::Linear, 2.0f, 10.0f, 8.0f, 0.25f},
        {Rolloff::Inverse, 1.0f, 11.0f, 0.5f, 1.0f},
        {Rolloff::Inverse, 1.0f, 11.0f, 2.0f, bent(1.0f, 2.0f, 11.0f)},
        {Rolloff::Inverse, 1.0f, 11.0f, 5.0f, bent(1.0f, 5.0f, 11.0f)},
        {Rolloff::Inverse, 1.0f, 11.0f, 9.0f, bent(1.0f, 9.0f, 11.0f)},
        // A near distance below a centimeter counts as a centimeter.
        {Rolloff::Inverse, 0.001f, 11.0f, 0.02f, bent(0.01f, 0.02f, 11.0f)},
        // A far distance that is not above the near one, so the voice does not fade.
        {Rolloff::Inverse, 1.0f, 0.5f, 100.0f, 1.0f},
    };
    const Vkm::Audio::Clip clip = steady(1.0f);
    const float full = levelOf(clip, at({0.0f, 0.0f, -1.0f}));
    REQUIRE(full > 0.1f);
    for (const auto& place : places) {
        std::printf("  %s at %g m\n", place.rolloff == Rolloff::Linear ? "linear" : "inverse", place.distance);
        VoiceParams params = at({0.0f, 0.0f, -place.distance}, place.nearDistance, place.farDistance);
        params.rolloff = place.rolloff;
        CHECK_NEAR(levelOf(clip, params) / full, place.share, 0.01f);
    }
}

TEST("a voice with a place in the world is heard only by an ear within its far distance") {
    const Vkm::Audio::Clip clip = steady(1.0f);
    // The ear of a new device is at the origin. Without an ear, nothing is out of earshot.
    Device ears;
    CHECK(ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, 10.0f)));
    ears.listen(std::nullopt);
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, 10.0f)));
    ears.listen(Vkm::Audio::Listener{{0.0f, 0.0f, 50.0f}});
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, 45.0f}, 1.0f, 10.0f)));
    ears.listen(Vkm::Audio::Listener{});

    // A far distance under a centimeter silences a voice too, and so does being exactly at it, or at a place that is not finite.
    const struct {
        glm::vec3 position;
        float     farDistance;
        bool      heard;
    } places[] = {
        {{0.0f, 0.0f, -8.0f}, 10.0f, true},
        {{0.0f, 0.0f, -10.0f}, 10.0f, false},
        {{0.0f, 0.0f, -12.0f}, 10.0f, false},
        {{0.0f, 0.0f, -0.003f}, 0.005f, true},
        {{0.0f, 0.0f, -0.007f}, 0.005f, false},
        {{NOT_A_NUMBER, 0.0f, -2.0f}, 10.0f, false},
        {{INFINITE, 0.0f, -2.0f}, 10.0f, false},
    };
    for (const Rolloff rolloff : {Rolloff::Linear, Rolloff::Inverse}) {
        for (const auto& place : places) {
            std::printf("  %s\n", Vkm::Test::show(place.position).c_str());
            VoiceParams params = at(place.position, 0.0f, place.farDistance);
            params.rolloff = rolloff;
            CHECK(ears.isOutOfEarshot(params) == !place.heard);
            const float level = levelOf(clip, params);
            CHECK(level >= 0.0f);
            CHECK((level > 0.0f) == place.heard);
        }
    }

    // A voice that nobody updates falls silent once the ear moves to its far distance, and while there is no ear.
    Device moved;
    openMix(moved);
    REQUIRE(moved.play(clip, at({0.0f, 0.0f, -10.0f}, 0.0f, 10.0f)) != 0u);
    for (const bool gone : {true, false}) {
        moved.listen(Vkm::Audio::Listener{{0.0f, 0.0f, -5.0f}});
        render(moved, 2048);
        CHECK(render(moved, 2048).level() > 1e-3f);
        moved.listen(gone ? std::nullopt : std::optional(Vkm::Audio::Listener{}));
        render(moved, 2048);
        CHECK(render(moved, 4096).level() == 0.0f);
    }
    // A voice with no place in the world needs no ear.
    moved.listen(std::nullopt);
    REQUIRE(moved.play(clip, flat()) != 0u);
    CHECK(render(moved, 4096).level() > 0.1f);

    VoiceParams flatAway = flat();
    flatAway.position    = {0.0f, 0.0f, -100.0f};
    flatAway.maxDistance = 10.0f;
    CHECK(!ears.isOutOfEarshot(flatAway));
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, 0.5f)));
    // A far distance of NaN counts as 0, so the voice keeps its gain at any distance.
    CHECK(!ears.isOutOfEarshot(at({0.0f, 0.0f, -100.0f}, 1.0f, NOT_A_NUMBER)));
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

TEST("a mixer opens with everything that was set while none was open") {
    Device device;
    device.listen(Vkm::Audio::Listener{{0.0f, 0.0f, 100.0f}});
    device.setMasterGain(0.5f);
    device.setBusGain(3, 0.25f);
    device.setRoomReverb(1.0f, 0.5f);
    CHECK(device.masterGain() == 0.5f);

    VoiceParams onBus   = flat();
    VoiceParams ringing = flat();
    onBus.bus      = 3;
    ringing.reverb = true;
    // The second mixer opens after the first has closed.
    for (int mixer = 0; mixer < 2; ++mixer) {
        REQUIRE(device.openOffline(RATE, CHANNELS));
        REQUIRE(device.play(steady(0.1f), onBus) != 0u);
        REQUIRE(device.play(steady(0.1f), at({0.0f, 0.0f, -2.0f}, 1.0f, 10.0f)) != 0u);
        render(device, 1024);
        // steady() is at half of full scale, and the voice with a place is too far from the ear to add to it.
        CHECK_NEAR(render(device, 2048).level(), 0.0625f, 1e-4f);

        render(device, 4800);
        REQUIRE(device.play(tone(400.0f, 0.05f), ringing) != 0u);
        render(device, 4800);
        // After the tone, only the room is heard.
        CHECK(render(device, 9600).level() > 1e-3f);
        device.close();
    }
}

TEST("a voice goes through its clip as fast as its pitch says, within the limits") {
    const float slowest = VoiceParams::MIN_PITCH;
    const float fastest = VoiceParams::MAX_PITCH;
    const Vkm::Audio::Clip clip = steady(2 * fastest);
    // How far a voice gets into its clip.
    const auto cursorAfter = [&clip](uint32_t seconds, float pitch) {
        Device device;
        openMix(device);
        VoiceParams params = flat();
        params.pitch = pitch;
        const auto voice = device.play(clip, params);
        REQUIRE(voice != 0u);
        render(device, seconds * RATE);
        CHECK(device.isVoiceActive(voice));
        return device.voiceCursor(voice);
    };
    for (const float pitch : {0.5f, 2.0f}) CHECK_NEAR(cursorAfter(1, pitch), pitch, 0.02f);

    // The mixer reads 512 frames ahead, and the slowest voice needs more than a second for them.
    const float atSlowest = cursorAfter(4, slowest);
    CHECK_NEAR(atSlowest, 4 * slowest, 0.01f);
    for (const float pitch : {0.0f, -1.0f, slowest / 2, NOT_A_NUMBER}) CHECK(cursorAfter(4, pitch) == atSlowest);
    const float atFastest = cursorAfter(1, fastest);
    CHECK_NEAR(atFastest, fastest, 0.02f);
    for (const float pitch : {2 * fastest, 1e9f, INFINITE}) CHECK(cursorAfter(1, pitch) == atFastest);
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

TEST("a change of a voice's volume or occlusion, or of the master gain, does not click") {
    constexpr size_t BLOCK   = 480;
    const VoiceParams open   = flat();
    const VoiceParams silent = flat(0.0f);
    VoiceParams occluded     = flat();
    occluded.occlusion = 1.0f;
    const struct {
        const char* name;
        VoiceParams from;
        VoiceParams to;
        float       master;  ///< The gain that the change sets. It is 1 before.
    } changes[] = {
        {"louder", silent, open, 1.0f},
        {"quieter", open, silent, 1.0f},
        {"occluded", open, occluded, 1.0f},
        {"in the open", occluded, open, 1.0f},
        {"master gain", open, open, 0.0f},
    };
    for (const auto& change : changes) {
        std::printf("  %s\n", change.name);
        // The clip changes by at most this much from one frame to the next.
        const float own = 0.5f * 2.0f * glm::pi<float>() * 100.0f / RATE;
        Device device;
        openMix(device);
        const auto voice = device.play(tone(100.0f, 1.0f), change.from);
        REQUIRE(voice != 0u);
        // To a peak of the tone, where a step would be the largest.
        Block heard = render(device, 5 * BLOCK + BLOCK / 4);
        device.updateVoice(voice, change.to);
        device.setMasterGain(change.master);
        const Block after = render(device, 4 * BLOCK);
        heard.samples.insert(heard.samples.end(), after.samples.begin(), after.samples.end());
        float step = 0.0f;
        for (size_t f = 1; f < heard.frames(); ++f) step = std::max(step, std::abs(heard.at(f, 0) - heard.at(f - 1, 0)));
        CHECK(step < own + 2.0f * 0.5f / BLOCK);
        CHECK(step >= 0.5f * own);
        if (change.master == 0.0f) CHECK(after.at(after.frames() - 1, 0) == 0.0f);

        // A change that is made while nothing plays is over before the next sound.
        device.stopVoice(voice);
        render(device, 4 * BLOCK);
        device.setMasterGain(0.0f);
        render(device, 4 * BLOCK);
        REQUIRE(device.play(steady(1.0f), flat()) != 0u);
        CHECK(render(device, 4 * BLOCK).peak() == 0.0f);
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

TEST("a voice in the room rings on after it ends, for the decay and at the level that were set") {
    struct Heard {
        float voice = 0.0f;  ///< The level while the voice plays, with the room's.
        float tail  = 0.0f;  ///< The level well after it, when only the room is heard.
    };
    const auto heardIn = [](bool reverb, float decaySeconds, float wet) {
        Device device;
        openMix(device);
        device.setRoomReverb(decaySeconds, wet);
        VoiceParams params = flat();
        params.reverb = reverb;
        REQUIRE(device.play(tone(400.0f, 0.05f), params) != 0u);
        const float voice = render(device, 4800).level();
        return Heard{voice, render(device, 9600).level()};
    };
    const Heard outside = heardIn(false, 1.0f, 0.5f);
    CHECK(outside.tail == 0.0f);
    const float tail = heardIn(true, 1.0f, 0.5f).tail;
    CHECK(tail > 1e-3f);
    CHECK_NEAR(heardIn(true, 1.0f, 0.25f).tail / tail, 0.5f, 0.01f);
    CHECK(heardIn(true, 2.0f, 0.5f).tail > 1.2f * tail);
    // At a level of zero only the voice itself is heard, as loud as outside the room.
    const Heard dry = heardIn(true, 1.0f, 0.0f);
    CHECK(dry.tail == 0.0f);
    CHECK_NEAR(dry.voice / outside.voice, 1.0f, 1e-4f);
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
