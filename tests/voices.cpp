// Voices: their ids, pauses, positions and stops, the limit on how many play, and a device that is not open.

#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "vkm_audio/device.h"

#include "vkm_test/check.h"
#include "vkm_test/scratch.h"
#include "mixing.h"

using namespace Mixing;
using Vkm::Audio::Clip;
using Vkm::Audio::DEFAULT_VOICE_LIMIT;
using Vkm::Audio::Device;
using Vkm::Audio::Rolloff;
using Vkm::Audio::VoiceId;
using Vkm::Audio::VoiceParams;

namespace {

VoiceParams once(int priority = 0, float volume = 1.0f) {
    VoiceParams params = flat(volume);
    params.priority = priority;
    return params;
}

VoiceParams looping(int priority = 0, float volume = 1.0f) {
    VoiceParams params = once(priority, volume);
    params.loop = true;
    return params;
}

float settledLevel(Device& device) {
    // The first block lets a change settle. The clip is one that steady() made, so its level is the same in each.
    render(device, 2048);
    return render(device, 1024).level();
}

std::vector<VoiceId> fill(
    Device& device,
    const Clip& clip,
    const std::vector<VoiceParams>& first,
    const VoiceParams& rest
) {
    std::vector<VoiceId> voices;
    for (size_t i = 0; i < DEFAULT_VOICE_LIMIT; ++i) {
        voices.push_back(device.play(clip, i < first.size() ? first[i] : rest));
        CHECK(voices.back() != 0u);
    }
    return voices;
}

} // namespace

TEST("play() never gives an id twice, and gives none for an empty clip or a closed device") {
    Device     device;
    const Clip clip = tone(300.0f, 0.01f);
    CHECK(device.play(clip, flat()) == 0u);

    openMix(device);
    std::set<VoiceId> seen;
    for (int round = 0; round < 5; ++round) {
        for (int i = 0; i < 4; ++i) {
            const VoiceId voice = device.play(clip, flat());
            CHECK(voice != 0u);
            CHECK(seen.insert(voice).second);
        }
        // Freed ids are not used again.
        render(device, 2048);
        device.update();
        CHECK(device.voiceCount() == 0u);
    }

    CHECK(device.play(Clip{}, flat()) == 0u);
    device.close();
    CHECK(device.play(clip, flat()) == 0u);
}

TEST("an id from before a close names no voice of the next mixer") {
    Device     device;
    const Clip clip = steady(1.0f);
    openMix(device);
    const VoiceId before = device.play(clip, flat());
    REQUIRE(before != 0u);
    device.close();

    openMix(device);
    const VoiceId after = device.play(clip, flat());
    CHECK(after != 0u);
    CHECK(after != before);
    CHECK(!device.isVoiceActive(before));
}

TEST("a paused voice is silent and goes on from where it stopped") {
    Device device;
    openMix(device);
    const VoiceId voice = device.play(steady(2.0f), flat());
    REQUIRE(voice != 0u);
    render(device, RATE / 4);
    // The mixer reads a little more than it has given out.
    CHECK_NEAR(device.voiceCursor(voice), 0.25f, 0.01f);

    device.pauseVoice(voice);
    CHECK(device.isVoicePaused(voice));
    CHECK(device.isVoiceActive(voice));
    render(device, 1024);
    const float held = device.voiceCursor(voice);
    // The pause fades the voice out over a few milliseconds.
    CHECK(held < 0.25f + 0.02f);
    const Block quiet = render(device, RATE / 4);
    CHECK(quiet.peak() == 0.0f);
    CHECK(device.voiceCursor(voice) == held);
    device.update();
    CHECK(device.voiceCount() == 1u);

    device.resumeVoice(voice);
    CHECK(!device.isVoicePaused(voice));
    const Block again = render(device, RATE / 4);
    CHECK(again.level(1024) > 0.1f);
    CHECK_NEAR(device.voiceCursor(voice), held + 0.25f, 0.01f);
}

TEST("a voice that no mix has read is silent at once when it is paused or gives way, and later plays from its clip's start") {
    const Clip clip = tone(300.0f, 1.0f);
    const Clip shot = steady(1.0f);
    const auto heardOf = [](const Clip& played, const VoiceParams& params) {
        Device device;
        openMix(device);
        REQUIRE(device.play(played, params) != 0u);
        return render(device, 1024).samples;
    };

    Device device;
    openMix(device);
    const VoiceId paused = device.play(clip, looping());
    REQUIRE(paused != 0u);
    device.pauseVoice(paused);
    CHECK(render(device, 1024).peak() == 0.0f);
    device.resumeVoice(paused);
    CHECK(render(device, 1024).samples == heardOf(clip, looping()));

    // The loop is pushed out by the louder sound, which is then heard as if it played alone.
    Device full;
    full.setVoiceLimit(1);
    openMix(full);
    const VoiceId loop   = full.play(clip, looping(0, 0.2f));
    const VoiceId louder = full.play(shot, once());
    REQUIRE(loop != 0u);
    REQUIRE(louder != 0u);
    CHECK(render(full, 1024).samples == heardOf(shot, once()));
    full.stopVoice(louder);
    render(full, 1024);
    full.update();
    CHECK(render(full, 1024).samples == heardOf(clip, looping(0, 0.2f)));
}

TEST("a voice that is resumed while it still fades for the pause comes back without a jump") {
    // Once before the mixer runs again, and once in the middle of the pause's fade of 240 frames.
    for (const size_t into : {size_t{0}, size_t{120}}) {
        Device device;
        openMix(device);
        const VoiceId voice = device.play(steady(1.0f), looping());
        REQUIRE(voice != 0u);
        const float level = render(device, 2048).at(2047, 0);
        REQUIRE(level > 0.1f);

        device.pauseVoice(voice);
        const float last = into > 0 ? render(device, into).at(into - 1, 0) : level;
        device.resumeVoice(voice);
        const Block after = render(device, 2048);
        float jump = std::abs(after.at(0, 0) - last);
        for (size_t f = 1; f < after.frames(); ++f) {
            jump = std::max(jump, std::abs(after.at(f, 0) - after.at(f - 1, 0)));
        }
        CHECK(jump < level / 60.0f);
        CHECK_NEAR(after.at(2047, 0), level, 1e-6f);
    }
}

TEST("a voice that ends while it fades for a pause stays ended when it is resumed") {
    Device device;
    openMix(device);
    const Clip    clip = steady(0.1f);
    const VoiceId own  = device.play(clip, flat());
    const VoiceId bulk = device.play(clip, flat());
    REQUIRE(own != 0u);
    REQUIRE(bulk != 0u);
    // A hundred frames before the end, which is less than the pause's fade of 240.
    render(device, clip.frameCount() - 100);
    device.pauseVoice(own);
    device.pauseAllVoices();
    render(device, 1024);

    device.resumeVoice(own);
    device.resumeAllVoices();
    CHECK(!device.isVoicePaused(own));
    CHECK(!device.isVoicePaused(bulk));
    CHECK(render(device, 2048).peak() == 0.0f);
    CHECK(!device.isVoiceActive(own));
    CHECK(!device.isVoiceActive(bulk));
    device.update();
    CHECK(device.voiceCount() == 0u);
}

TEST("resumeAllVoices() leaves a voice paused that was also paused on its own") {
    Device device;
    openMix(device);
    const Clip clip    = steady(4.0f, 4000);
    const VoiceId kept = device.play(clip, looping());
    const VoiceId own  = device.play(clip, looping());
    const VoiceId both = device.play(clip, looping());
    REQUIRE(kept != 0u);
    REQUIRE(own != 0u);
    REQUIRE(both != 0u);
    device.pauseVoice(own);
    render(device, 1024);

    device.pauseAllVoices();
    CHECK(device.isVoicePaused(kept));
    // Paused by pauseAllVoices() and then by its own pauseVoice(), so only its own resumeVoice() lets it go.
    device.pauseVoice(both);
    // A voice that is started after the pause plays.
    const VoiceId later = device.play(clip, looping());
    render(device, 1024);
    const float laterAlone = render(device, 2048).level();
    CHECK(laterAlone > 0.1f);

    device.resumeAllVoices();
    CHECK(!device.isVoicePaused(kept));
    CHECK(device.isVoicePaused(own));
    CHECK(device.isVoicePaused(both));
    CHECK(!device.isVoicePaused(later));
    render(device, 1024);
    CHECK_NEAR(render(device, 2048).level() / laterAlone, 2.0f, 0.02f);

    device.resumeVoice(both);
    device.resumeVoice(own);
    render(device, 1024);
    CHECK_NEAR(render(device, 2048).level() / laterAlone, 4.0f, 0.04f);
}

TEST("a seek outside the clip goes to its nearest end, and the cursor shows any seek at once") {
    Device device;
    openMix(device);
    const Clip    clip  = steady(1.0f);
    const VoiceId voice = device.play(clip, flat());
    REQUIRE(voice != 0u);
    render(device, 4800);

    device.seekVoice(voice, 0.5f);
    CHECK_NEAR(device.voiceCursor(voice), 0.5f, 1e-4f);
    render(device, 4800);
    CHECK_NEAR(device.voiceCursor(voice), 0.6f, 0.01f);

    device.seekVoice(voice, -3.0f);
    CHECK(device.voiceCursor(voice) == 0.0f);
    render(device, 480);
    device.seekVoice(voice, std::numeric_limits<float>::quiet_NaN());
    CHECK(device.voiceCursor(voice) == 0.0f);
    render(device, 480);

    device.seekVoice(voice, 100.0f);
    CHECK(device.voiceCursor(voice) <= clip.duration());
    render(device, 1024);
    CHECK(!device.isVoiceActive(voice));
    device.update();
    CHECK(device.voiceCount() == 0u);

    // More than a frame count can hold.
    const VoiceId beyond = device.play(clip, flat());
    REQUIRE(beyond != 0u);
    device.seekVoice(beyond, 1e15f);
    CHECK(device.voiceCursor(beyond) <= clip.duration());
    render(device, 1024);
    CHECK(!device.isVoiceActive(beyond));
}

TEST("a stopped voice fades out without a jump, and update() frees it") {
    Device device;
    openMix(device);
    const VoiceId voice = device.play(steady(1.0f), looping());
    REQUIRE(voice != 0u);
    const Block before = render(device, 2048);
    const float level  = before.at(2047, 0);
    REQUIRE(level > 0.1f);

    device.stopVoice(voice);
    CHECK(!device.isVoiceActive(voice));
    CHECK(device.voiceCount() == 1u);

    const Block after = render(device, 2048);
    float jump = std::abs(after.at(0, 0) - level);
    size_t quiet = after.frames();
    for (size_t f = 1; f < after.frames(); ++f) {
        jump = std::max(jump, std::abs(after.at(f, 0) - after.at(f - 1, 0)));
        if (quiet == after.frames() && after.at(f, 0) == 0.0f) quiet = f;
    }
    // The fade is 240 frames.
    CHECK(quiet > 120u);
    CHECK(quiet < 480u);
    CHECK(jump < level / 60.0f);

    device.update();
    CHECK(device.voiceCount() == 0u);
    // Neither a stop again nor one of an id that was never given does anything.
    device.stopVoice(voice);
    device.stopVoice(9999);
    CHECK(device.voiceCount() == 0u);
}

TEST("resumeAllVoices() does not bring back a voice that was stopped while paused") {
    Device device;
    openMix(device);
    const Clip    clip = steady(1.0f);
    const VoiceId own  = device.play(clip, looping());
    const VoiceId bulk = device.play(clip, looping());
    REQUIRE(own != 0u);
    REQUIRE(bulk != 0u);
    device.pauseVoice(own);
    device.pauseAllVoices();
    render(device, 1024);

    device.stopVoice(own);
    device.stopVoice(bulk);
    device.resumeAllVoices();
    render(device, 1024);
    device.update();
    CHECK(device.voiceCount() == 0u);
}

TEST("at the voice limit, a new voice replaces the one with the lowest priority below its own") {
    Device device;
    openMix(device);
    const Clip clip   = steady(2.0f);
    const auto voices = fill(device, clip, {once(1), once(-2), once(-1)}, once(0));

    const VoiceId newer = device.play(clip, once(0));
    CHECK(newer != 0u);
    CHECK(!device.isVoiceActive(voices[1]));
    CHECK(device.isVoiceActive(voices[2]));
    CHECK(device.isVoiceActive(voices[0]));

    // No voice below -1 is left, and one at -1 is as loud as the new one.
    CHECK(device.play(clip, once(-1)) == 0u);
    CHECK(device.isVoiceActive(voices[2]));
}

TEST("at the voice limit, a new voice replaces the quietest of its own priority, the oldest first") {
    Device device;
    openMix(device);
    const Clip clip   = steady(2.0f);
    const auto voices = fill(device, clip, {once(0, 0.2f), once(0, 0.1f), once(0, 0.1f)}, once());

    CHECK(device.play(clip, once(0, 0.5f)) != 0u);
    CHECK(device.isVoiceActive(voices[0]));
    CHECK(!device.isVoiceActive(voices[1]));
    CHECK(device.isVoiceActive(voices[2]));

    CHECK(device.play(clip, once(0, 0.5f)) != 0u);
    CHECK(!device.isVoiceActive(voices[2]));
    CHECK(device.play(clip, once(0, 0.5f)) != 0u);
    CHECK(!device.isVoiceActive(voices[0]));

    // No quieter voice is left.
    CHECK(device.play(clip, once(0, 0.5f)) == 0u);
}

TEST("at the voice limit with no listener, a positioned voice counts as silent") {
    Device device;
    openMix(device);
    const Clip clip   = steady(2.0f);
    const auto voices = fill(device, clip, {once(0, 0.1f), at({0.0f, 0.0f, -0.5f})}, once());
    device.listen(std::nullopt);

    // The flat voice is heard at a tenth, and the positioned one not at all.
    CHECK(device.play(clip, once(0, 0.5f)) != 0u);
    CHECK(device.isVoiceActive(voices[0]));
    CHECK(!device.isVoiceActive(voices[1]));
}

TEST("at the voice limit, a positioned voice counts as loud as it is heard at its distance") {
    for (const Rolloff rolloff : {Rolloff::Linear, Rolloff::Inverse}) {
        Device device;
        openMix(device);
        const Clip clip = steady(2.0f);
        const auto placedAt = [rolloff](float distance) {
            VoiceParams params = at({0.0f, 0.0f, -distance}, 1.0f, 20.0f);
            params.rolloff = rolloff;
            return params;
        };
        // Two are quieter than the new one's 0.9, and the farther of them is the quieter one.
        const auto voices = fill(device, clip, {placedAt(4.0f), placedAt(12.0f)}, once());
        CHECK(device.play(clip, once(0, 0.9f)) != 0u);
        CHECK(device.isVoiceActive(voices[0]));
        CHECK(!device.isVoiceActive(voices[1]));
    }
}

TEST("at the voice limit, a paused voice is never replaced, and a refusal is logged once") {
    Device device;
    openMix(device);
    const Clip clip   = steady(2.0f);
    const auto voices = fill(device, clip, {once(-5)}, once(0));
    device.pauseVoice(voices[0]);

    CHECK(device.play(clip, once(0)) == 0u);
    CHECK(device.play(clip, once(0)) == 0u);
    CHECK(device.isVoiceActive(voices[0]));
    CHECK(Vkm::Test::countInLog("voice limit") == 1);

    // There is room again, and then the limit is reached again, so the warning is logged again.
    device.stopVoice(voices[5]);
    render(device, 1024);
    device.update();
    CHECK(device.play(clip, once(0)) != 0u);
    CHECK(device.play(clip, once(0)) == 0u);
    CHECK(Vkm::Test::countInLog("voice limit") == 2);
}

TEST("the voice limit is the caller's") {
    Device device;
    device.setVoiceLimit(2);
    openMix(device);
    const Clip clip = steady(2.0f);
    CHECK(device.play(clip, once()) != 0u);
    CHECK(device.play(clip, once()) != 0u);
    CHECK(device.play(clip, once()) == 0u);

    device.setVoiceLimit(3);
    CHECK(device.play(clip, once()) != 0u);
    CHECK(device.play(clip, once()) == 0u);
}

TEST("a lower voice limit fades out the weakest voices that play, down to it, and keeps those that are paused") {
    Device device;
    openMix(device);
    const Clip clip = steady(2.0f);
    device.setVoiceLimit(8);
    std::vector<VoiceId> voices;
    for (int priority = 0; priority < 8; ++priority) voices.push_back(device.play(clip, once(priority)));
    render(device, 1024);
    device.pauseVoice(voices[0]);

    device.setVoiceLimit(3);
    CHECK(device.isVoiceActive(voices[0]));
    for (size_t i = 1; i < 6; ++i) CHECK(!device.isVoiceActive(voices[i]));
    CHECK(device.isVoiceActive(voices[6]));
    CHECK(device.isVoiceActive(voices[7]));

    // Each new sound takes one place, so the limit holds.
    for (int priority = 10; priority < 30; ++priority) CHECK(device.play(clip, once(priority)) != 0u);
    render(device, 1024);
    device.update();
    CHECK(device.voiceCount() == 3u);
    CHECK(device.isVoiceActive(voices[0]));
}

TEST("at the voice limit, a voice on a bus that is turned down counts as quieter") {
    Device device;
    openMix(device);
    const Clip  clip  = steady(2.0f);
    VoiceParams music = once();
    music.bus = 1;
    const auto voices = fill(device, clip, {music}, once(0, 0.5f));
    device.setBusGain(1, 0.25f);

    CHECK(device.play(clip, once(0, 0.4f)) != 0u);
    CHECK(!device.isVoiceActive(voices[0]));
    CHECK(device.isVoiceActive(voices[1]));
}

TEST("a loop that gives way waits in silence, and plays on from where it was once it has a place again") {
    Device device;
    device.setVoiceLimit(1);
    openMix(device);
    const Clip    clip = steady(2.0f);
    const VoiceId loop = device.play(clip, looping(0, 0.2f));
    REQUIRE(loop != 0u);
    render(device, RATE / 4);

    const VoiceId shot = device.play(clip, once(0, 0.5f));
    REQUIRE(shot != 0u);
    CHECK(device.isVoiceActive(loop));
    CHECK(!device.isVoicePaused(loop));
    // steady() is at half of full scale, so the shot alone is heard at a quarter.
    CHECK_NEAR(settledLevel(device), 0.25f, 1e-4f);
    const float held = device.voiceCursor(loop);
    render(device, RATE / 4);
    device.update();
    CHECK(device.voiceCursor(loop) == held);
    CHECK(device.voiceCount() == 2u);

    device.stopVoice(shot);
    render(device, 1024);
    device.update();
    CHECK_NEAR(settledLevel(device), 0.1f, 1e-4f);
    // The mixer reads a little more than it has given out.
    CHECK_NEAR(device.voiceCursor(loop), held + 3072.0f / RATE, 0.01f);
}

TEST("a loop that no voice gives way to at its start waits for a place, and a sound that plays once is refused") {
    Device device;
    device.setVoiceLimit(1);
    openMix(device);
    const Clip    clip  = steady(2.0f);
    const VoiceId first = device.play(clip, once(1, 0.5f));
    REQUIRE(first != 0u);
    CHECK(device.play(clip, once(0)) == 0u);

    const VoiceId loop = device.play(clip, looping(0));
    REQUIRE(loop != 0u);
    CHECK(device.isVoiceActive(loop));
    CHECK_NEAR(settledLevel(device), 0.25f, 1e-4f);
    CHECK(device.voiceCursor(loop) == 0.0f);

    device.stopVoice(first);
    render(device, 1024);
    device.update();
    CHECK_NEAR(settledLevel(device), 0.5f, 1e-4f);
}

TEST("a waiting loop takes the place of the weakest voice once it is heard above it, and that one waits in turn") {
    Device device;
    device.setVoiceLimit(1);
    openMix(device);
    const Clip  clip  = steady(2.0f);
    VoiceParams music = looping();
    music.bus = 1;
    device.setBusGain(1, 0.2f);
    const VoiceId song = device.play(clip, music);
    const VoiceId rain = device.play(clip, looping(0, 0.4f));
    REQUIRE(song != 0u);
    REQUIRE(rain != 0u);
    CHECK_NEAR(settledLevel(device), 0.2f, 1e-4f);

    // As loud as the rain is not enough.
    device.setBusGain(1, 0.4f);
    device.update();
    CHECK_NEAR(settledLevel(device), 0.2f, 1e-4f);

    device.setBusGain(1, 0.8f);
    device.update();
    CHECK_NEAR(settledLevel(device), 0.4f, 1e-4f);
    CHECK(device.isVoiceActive(rain));
    CHECK(device.voiceCount() == 2u);
}

TEST("a place that frees goes to the strongest waiting loop, and no weaker one sounds before it") {
    Device device;
    device.setVoiceLimit(1);
    openMix(device);
    const Clip clip = steady(2.0f);
    const VoiceId loud   = device.play(clip, once(1, 0.5f));
    const VoiceId quiet  = device.play(clip, looping(0, 0.2f));
    const VoiceId strong = device.play(clip, looping(0, 0.4f));
    REQUIRE(loud != 0u);
    REQUIRE(quiet != 0u);
    REQUIRE(strong != 0u);

    device.stopVoice(loud);
    render(device, 1024);
    device.update();
    // steady() is at half of full scale, so the strong loop alone peaks at a fifth.
    CHECK_NEAR(render(device, 1024).peak(), 0.2f, 1e-4f);
    CHECK(device.isVoiceActive(quiet));
}

TEST("a waiting loop that is paused takes no place until it is resumed, and one that is stopped is gone") {
    Device device;
    device.setVoiceLimit(1);
    openMix(device);
    const Clip clip = steady(2.0f);
    const VoiceId loud   = device.play(clip, once(1, 0.5f));
    const VoiceId loop   = device.play(clip, looping(0));
    const VoiceId second = device.play(clip, looping(0, 0.5f));
    REQUIRE(loud != 0u);
    REQUIRE(loop != 0u);
    REQUIRE(second != 0u);

    device.pauseVoice(loop);
    CHECK(device.isVoicePaused(loop));
    device.pauseAllVoices();
    device.resumeAllVoices();
    CHECK(device.isVoicePaused(loop));
    // Resumed, it still waits while the louder sound plays.
    device.resumeVoice(loop);
    CHECK(!device.isVoicePaused(loop));
    device.update();
    CHECK_NEAR(settledLevel(device), 0.25f, 1e-4f);

    device.pauseVoice(loop);
    device.stopVoice(second);
    CHECK(!device.isVoiceActive(second));
    device.stopVoice(loud);
    render(device, 1024);
    device.update();
    CHECK(device.isVoicePaused(loop));
    CHECK(settledLevel(device) == 0.0f);

    device.resumeVoice(loop);
    device.update();
    CHECK(device.voiceCount() == 1u);
    CHECK_NEAR(settledLevel(device), 0.5f, 1e-4f);
}

TEST("a lower voice limit makes the weakest loops wait, and a higher one gives them their places at the next update()") {
    Device device;
    openMix(device);
    const Clip clip = steady(2.0f);
    device.setVoiceLimit(2);
    const VoiceId weak   = device.play(clip, looping(0, 0.2f));
    const VoiceId strong = device.play(clip, looping(1, 0.4f));
    REQUIRE(weak != 0u);
    REQUIRE(strong != 0u);

    device.setVoiceLimit(1);
    CHECK(device.isVoiceActive(weak));
    CHECK_NEAR(settledLevel(device), 0.2f, 1e-4f);

    device.setVoiceLimit(2);
    device.update();
    CHECK_NEAR(settledLevel(device), 0.3f, 1e-4f);
}

TEST("a voice that no mix has read leaves at once, so many sounds in one frame do not pile up") {
    Device device;
    openMix(device);
    const Clip clip = steady(2.0f);
    fill(device, clip, {}, once(0));
    fill(device, clip, {}, once(1));
    CHECK(device.voiceCount() == DEFAULT_VOICE_LIMIT);

    // These were heard, so they fade out while the new ones play.
    render(device, 1024);
    fill(device, clip, {}, once(2));
    fill(device, clip, {}, once(3));
    CHECK(device.voiceCount() == 2 * DEFAULT_VOICE_LIMIT);

    render(device, 1024);
    device.update();
    CHECK(device.voiceCount() == DEFAULT_VOICE_LIMIT);
}

TEST("a voice keeps its clip's samples alive after the clip is gone") {
    Device device;
    openMix(device);
    VoiceId voice = 0;
    {
        const Clip clip = steady(1.0f, 12000);
        voice = device.play(clip, looping());
        REQUIRE(voice != 0u);
    }
    // Freed samples would probably be overwritten by these blocks.
    std::vector<std::vector<int16_t>> others;
    for (int i = 0; i < 8; ++i) others.emplace_back(static_cast<size_t>(RATE), static_cast<int16_t>(-30000));

    const Block block = render(device, 4096);
    CHECK_NEAR(block.at(4095, 0), 12000.0f / 32768.0f, 1e-4f);
    CHECK_NEAR(block.at(2000, 1), 12000.0f / 32768.0f, 1e-4f);
    CHECK(device.isVoiceActive(voice));
}

TEST("every call on a device that is not open does nothing") {
    Device     device;
    const Clip clip = tone(300.0f, 0.1f);
    CHECK(!device.isOpen());
    CHECK(device.play(clip, flat()) == 0u);
    CHECK(!device.isVoiceActive(1));
    CHECK(!device.isVoicePaused(1));
    CHECK(device.voiceCount() == 0u);
    CHECK(device.voiceCursor(1) == 0.0f);
    device.updateVoice(1, flat());
    device.pauseVoice(1);
    device.resumeVoice(1);
    device.seekVoice(1, 0.5f);
    device.stopVoice(1);
    device.pauseAllVoices();
    device.resumeAllVoices();
    device.stopAllVoices();
    device.update();
    device.listen(Vkm::Audio::Listener{{1.0f, 2.0f, 3.0f}});
    device.listen(std::nullopt);
    device.setRoomReverb(2.0f, 0.5f);
    device.setMasterGain(0.5f);
    device.setBusGain(1, 0.5f);
    device.close();
    std::vector<float> frames(64, 1.0f);
    CHECK(device.render(frames.data(), 32) == 0u);
    CHECK(frames[0] == 1.0f);

    // After another open and close, the device is closed as before.
    openMix(device);
    REQUIRE(device.play(clip, flat()) != 0u);
    device.close();
    CHECK(!device.isOpen());
    CHECK(device.voiceCount() == 0u);
    CHECK(device.play(clip, flat()) == 0u);
}
