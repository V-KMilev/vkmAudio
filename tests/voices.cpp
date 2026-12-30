// Voices: their ids, pauses, positions and stops, the limit on how many play, and a device that is not open.

#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <set>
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

} // namespace

TEST("play() never gives an id twice, and gives none for a clip without samples or a closed device") {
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

    Clip unheard;
    REQUIRE(Clip::makeUnheard(8000, 1, 80, unheard) == "");
    CHECK(device.play(unheard, flat()) == 0u);
    CHECK(device.play(Clip{}, flat()) == 0u);
    const VoiceId before = device.play(clip, flat());
    CHECK(before != 0u);
    device.close();
    CHECK(device.play(clip, flat()) == 0u);

    // An id from before the close names no voice of the next mixer.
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

TEST("resumeAllVoices() resumes only what pauseAllVoices() paused and nobody stopped") {
    Device device;
    openMix(device);
    const Clip clip = steady(4.0f, 4000);
    const VoiceId kept    = device.play(clip, looping());
    const VoiceId own     = device.play(clip, looping());
    const VoiceId both    = device.play(clip, looping());
    const VoiceId stopped = device.play(clip, looping());
    const VoiceId ended   = device.play(clip, looping());
    for (const VoiceId voice : {kept, own, both, stopped, ended}) REQUIRE(voice != 0u);
    device.pauseVoice(own);
    device.pauseVoice(ended);
    render(device, 1024);

    device.pauseAllVoices();
    CHECK(device.isVoicePaused(kept));
    // Paused by pauseAllVoices() and then by its own pauseVoice(), so only its own resumeVoice() lets it go.
    device.pauseVoice(both);
    device.stopVoice(stopped);
    device.stopVoice(ended);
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
    device.update();
    CHECK(device.voiceCount() == 4u);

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

TEST("at the voice limit, the weakest voice gives way, and a sound that is no stronger is refused") {
    const auto placedAt = [](float distance, Rolloff rolloff) {
        VoiceParams params = at({0.0f, 0.0f, -distance}, 1.0f, 20.0f);
        params.rolloff = rolloff;
        return params;
    };
    VoiceParams music = once();
    music.bus = 1;
    const struct {
        const char*              name;
        std::vector<VoiceParams> playing;
        size_t                   weakest;         ///< The first of them to give way.
        VoiceParams              newer;
        bool                     taken  = true;   ///< Whether the newer sound is strong enough for its place.
        bool                     hears  = true;   ///< Whether there is an ear.
        bool                     paused = false;  ///< Whether the first one is paused.
    } rows[] = {
        {"the lowest priority", {once(1), once(-2), once(-1), once()}, 1, once()},
        {"no lower priority, and as loud", {once(1), once(-1), once()}, 1, once(-1), false},
        {"the quietest, the oldest first", {once(0, 0.2f), once(0, 0.1f), once(0, 0.1f), once()}, 1, once(0, 0.5f)},
        {"none that is quieter", {once(), once()}, 0, once(0, 0.5f), false},
        {"the farthest", {placedAt(4.0f, Rolloff::Linear), placedAt(12.0f, Rolloff::Linear), once()}, 1, once(0, 0.9f)},
        {"the farthest, by its rolloff", {placedAt(4.0f, Rolloff::Inverse), placedAt(12.0f, Rolloff::Inverse), once()}, 1, once(0, 0.9f)},
        {"one that no ear hears", {once(0, 0.1f), placedAt(0.5f, Rolloff::Linear), once()}, 1, once(0, 0.5f), true, false},
        {"one on a bus that is turned down", {once(0, 0.5f), music}, 1, once(0, 0.4f)},
        {"never a paused one", {once(-5), once(1), once()}, 2, once(), false, true, true},
    };
    const Clip clip = steady(2.0f);
    int said = 0;
    for (const auto& row : rows) {
        std::printf("  %s\n", row.name);
        const auto start = [&](Device& device) {
            openMix(device);
            device.setVoiceLimit(row.playing.size());
            device.setBusGain(1, 0.25f);
            if (!row.hears) device.listen(std::nullopt);
            std::vector<VoiceId> voices;
            for (const VoiceParams& params : row.playing) voices.push_back(device.play(clip, params));
            if (row.paused) device.pauseVoice(voices[0]);
            return voices;
        };
        const auto gone = [](const Device& device, const std::vector<VoiceId>& voices) {
            std::vector<size_t> places;
            for (size_t i = 0; i < voices.size(); ++i) {
                if (!device.isVoiceActive(voices[i])) places.push_back(i);
            }
            return places;
        };
        const std::vector<size_t> weakest = {row.weakest};

        Device device;
        const std::vector<VoiceId> voices = start(device);
        CHECK((device.play(clip, row.newer) != 0u) == row.taken);
        CHECK(gone(device, voices) == (row.taken ? weakest : std::vector<size_t>{}));
        CHECK(device.voiceCount() == row.playing.size());

        // The log says once that the limit is reached, and again after there was room.
        device.play(clip, row.newer);
        CHECK(Vkm::Test::countInLog("voice limit") == ++said);
        device.setVoiceLimit(row.playing.size() + 1);
        CHECK(device.play(clip, row.newer) != 0u);
        device.play(clip, row.newer);
        CHECK(Vkm::Test::countInLog("voice limit") == ++said);

        // A lower limit takes the place of the weakest too, and one of zero that of all but a paused one.
        Device lowered;
        const std::vector<VoiceId> fewer = start(lowered);
        lowered.setVoiceLimit(row.playing.size() - 1);
        CHECK(gone(lowered, fewer) == weakest);
        lowered.setVoiceLimit(0);
        CHECK(lowered.voiceCount() == (row.paused ? 1u : 0u));
    }
}

TEST("a loop that has no place waits in silence, and plays on from where it was once it has one") {
    Device device;
    device.setVoiceLimit(1);
    openMix(device);
    const Clip  clip  = steady(4.0f);
    VoiceParams music = looping();
    music.bus = 1;
    device.setBusGain(1, 0.2f);
    const VoiceId song = device.play(clip, music);
    REQUIRE(song != 0u);
    render(device, RATE / 4);

    // A louder sound takes the song's place. steady() is at half of full scale, so the shot alone is heard at 0.4.
    const VoiceId shot = device.play(clip, once(0, 0.8f));
    REQUIRE(shot != 0u);
    CHECK(device.isVoiceActive(song));
    CHECK(!device.isVoicePaused(song));
    CHECK_NEAR(settledLevel(device), 0.4f, 1e-4f);
    const float held = device.voiceCursor(song);
    render(device, RATE / 4);
    device.update();
    CHECK(device.voiceCursor(song) == held);

    // A loop that finds no place at its start waits too.
    const VoiceId rain = device.play(clip, looping(0, 0.4f));
    REQUIRE(rain != 0u);
    CHECK(device.isVoiceActive(rain));
    CHECK_NEAR(settledLevel(device), 0.4f, 1e-4f);
    CHECK(device.voiceCursor(rain) == 0.0f);

    // The place that frees goes to the louder loop, and the other one does not sound before it.
    device.stopVoice(shot);
    render(device, 1024);
    device.update();
    CHECK_NEAR(render(device, 1024).peak(), 0.2f, 1e-4f);
    CHECK(device.voiceCursor(song) == held);

    // A higher limit has a place for both. The mixer reads a little more than it has given out.
    device.setVoiceLimit(2);
    device.update();
    CHECK_NEAR(settledLevel(device), 0.3f, 1e-4f);
    CHECK_NEAR(device.voiceCursor(song), held + 3072.0f / RATE, 0.01f);
    device.setVoiceLimit(1);
    CHECK(device.isVoiceActive(song));
    CHECK_NEAR(settledLevel(device), 0.2f, 1e-4f);

    // The song takes the rain's place once it is louder. As loud is not enough.
    const float waiting = device.voiceCursor(song);
    device.setBusGain(1, 0.4f);
    device.update();
    CHECK_NEAR(settledLevel(device), 0.2f, 1e-4f);
    CHECK(device.voiceCursor(song) == waiting);
    device.setBusGain(1, 0.8f);
    device.update();
    CHECK_NEAR(settledLevel(device), 0.4f, 1e-4f);
    CHECK(device.isVoiceActive(rain));
    CHECK(device.voiceCount() == 2u);
}

TEST("a voice that no mix has read leaves at once, so many sounds in one frame do not pile up") {
    Device device;
    openMix(device);
    const Clip clip = steady(2.0f);
    const auto fill = [&](int priority) {
        for (size_t i = 0; i < DEFAULT_VOICE_LIMIT; ++i) CHECK(device.play(clip, once(priority)) != 0u);
    };
    fill(0);
    fill(1);
    CHECK(device.voiceCount() == DEFAULT_VOICE_LIMIT);

    // These were heard, so they fade out while the new ones play.
    render(device, 1024);
    fill(2);
    fill(3);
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
