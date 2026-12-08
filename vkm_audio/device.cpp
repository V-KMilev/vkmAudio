#define VKM_LOG_CATEGORY "AUDIO"

#include "vkm_audio/device.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "miniaudio.h"

#include "vkm_log/assert.h"
#include "vkm_log/logger.h"

#include "vkm_audio/detail/occlusion.h"
#include "vkm_audio/detail/reverb_tank.h"
#include "vkm_audio/detail/voice_filter.h"

namespace Vkm::Audio {

namespace {

struct FilterNode {
    ma_node_base base;  ///< First, so that the graph's pointer to the node is also a pointer to this struct.
    VoiceFilter  filter;
};

void processFilter(
    ma_node* node,
    const float** in,
    [[maybe_unused]] ma_uint32* inFrames,
    float** out,
    ma_uint32* outFrames
) {
    static_cast<FilterNode*>(node)->filter.process(in[0], out[0], *outFrames);
}

const ma_node_vtable FILTER_VTABLE = {processFilter, nullptr, 1, 1, 0};

struct ReverbNode {
    ma_node_base base;  ///< First, as in FilterNode.
    ReverbTank   tank;
};

void processReverb(
    ma_node* node,
    const float** in,
    [[maybe_unused]] ma_uint32* inFrames,
    float** out,
    ma_uint32* outFrames
) {
    auto* reverb     = static_cast<ReverbNode*>(node);
    const float* dry = in != nullptr ? in[0] : nullptr;
    reverb->tank.process(dry, out[0], *outFrames);
    // The dry voices pass through this node and are added here. A path of their own would take a second output on each voice, and miniaudio writes too many frames to a second output that is read for fewer frames than the first.
    if (dry == nullptr) return;
    const size_t samples = static_cast<size_t>(*outFrames) * ma_node_get_output_channels(node, 0);
    for (size_t i = 0; i < samples; ++i) out[0][i] += dry[i];
}

const ma_node_vtable REVERB_VTABLE = {
    processReverb,
    nullptr,
    1,
    1,
    MA_NODE_FLAG_CONTINUOUS_PROCESSING | MA_NODE_FLAG_ALLOW_NULL_INPUT,
};  ///< Continuous, so that the reverb rings on after its sound stops.

// miniaudio's own conversion and loop would not play the clip's end as it is (docs/how-it-works.md, "The device").
struct ClipReader {
    ma_data_source_base    base;  ///< First, so that the mixer's pointer to the source is also a pointer to this struct.
    const int16_t*         samples  = nullptr;
    ma_uint64              frames   = 0;
    ma_uint64              trailing = 0;  ///< The silent frames after a clip that does not loop: as many as the sound's resampler holds back, so that the last frames come out.
    ma_uint32              channels = 0;
    ma_uint32              rate     = 0;
    std::atomic<bool>      looping{false};  ///< Set by the caller's thread and read by the mixer. miniaudio itself is never told to loop.
    std::atomic<ma_uint64> cursor{0};       ///< The next frame to read. The mixer moves it, and the caller's thread reads it. Past the clip's frames while the silence at the end is read.
};

ma_result readClip(ma_data_source* source, void* out, ma_uint64 frameCount, ma_uint64* taken) {
    auto& clip = *static_cast<ClipReader*>(source);
    // One read never goes past the clip's end, so what follows the last frame is decided when that frame is played. miniaudio would otherwise read up to 512 frames ahead.
    ma_uint64 at = clip.cursor.load(std::memory_order_relaxed);
    if (at >= clip.frames && clip.looping.load(std::memory_order_relaxed)) at = 0;
    ma_uint64 count = 0;
    if (at < clip.frames) {
        count = std::min(frameCount, clip.frames - at);
        ma_pcm_s16_to_f32(out, clip.samples + at * clip.channels, count * clip.channels, ma_dither_mode_none);
    } else {
        count = std::min(frameCount, clip.frames + clip.trailing - at);
        std::fill_n(static_cast<float*>(out), count * clip.channels, 0.0f);
    }
    clip.cursor.store(at + count, std::memory_order_relaxed);
    if (taken != nullptr) *taken = count;
    return count < frameCount || count == 0 ? MA_AT_END : MA_SUCCESS;
}

ma_result seekClip(ma_data_source* source, ma_uint64 frame) {
    auto& clip = *static_cast<ClipReader*>(source);
    if (frame > clip.frames) return MA_BAD_SEEK;
    clip.cursor.store(frame, std::memory_order_relaxed);
    return MA_SUCCESS;
}

ma_result clipFormat(
    ma_data_source* source,
    ma_format* format,
    ma_uint32* channels,
    ma_uint32* rate,
    ma_channel* map,
    size_t mapCap
) {
    const auto& clip = *static_cast<const ClipReader*>(source);
    *format   = ma_format_f32;
    *channels = clip.channels;
    *rate     = clip.rate;
    ma_channel_map_init_standard(ma_standard_channel_map_default, map, mapCap, clip.channels);
    return MA_SUCCESS;
}

ma_result clipCursor(ma_data_source* source, ma_uint64* cursor) {
    const auto& clip = *static_cast<const ClipReader*>(source);
    *cursor = std::min(clip.cursor.load(std::memory_order_relaxed), clip.frames);
    return MA_SUCCESS;
}

ma_result clipLength(ma_data_source* source, ma_uint64* length) {
    *length = static_cast<const ClipReader*>(source)->frames;
    return MA_SUCCESS;
}

const ma_data_source_vtable CLIP_VTABLE = {readClip, seekClip, clipFormat, clipCursor, clipLength, nullptr, 0};

constexpr uint32_t STOP_FADE_MS = 5;  ///< How long a stopped voice takes to become silent, so that it does not click.

constexpr float FADER_NOW = -1.0f;  ///< As a fade's start volume, the one the fader has when the mixer applies the fade.

constexpr float INVERSE_ROLLOFF_MIN_DISTANCE = 0.01f;  ///< The smallest minDistance that Rolloff::Inverse uses, because 1/distance has no value at zero.

using Clock = std::chrono::steady_clock;

constexpr ma_uint32 MIX_RATE     = 48000;  ///< Fixed, so that the mixer can be made before a device opens. A device converts them to its own.
constexpr ma_uint32 MIX_CHANNELS = 2;

constexpr const char* TRIED_AGAIN = "the default device is tried again, and a loop waits for it";  ///< Follows "No audio device plays - " when another attempt will be made.

constexpr const char* UNANSWERED = "opening one waits on its audio server, which has not answered; a loop waits for it";  ///< Follows it when an attempt has not answered within UNPULLED_LIMIT.

float nonNegative(float value) { return std::isfinite(value) ? std::max(0.0f, value) : 0.0f; }

VoiceParams sanitized(const VoiceParams& params) {
    VoiceParams taken = params;
    taken.volume = nonNegative(params.volume);
    // max and then min turn a NaN into MIN_PITCH, where std::clamp would return the NaN. The mixer reads pitch times as many frames as it makes, so a very high one would stall the device's callback.
    taken.pitch = std::min(VoiceParams::MAX_PITCH, std::max(VoiceParams::MIN_PITCH, params.pitch));
    // The attenuation curve guards its division with `min >= max`, which is false for a NaN.
    taken.minDistance = nonNegative(params.minDistance);
    taken.maxDistance = nonNegative(params.maxDistance);
    taken.occlusion   = std::isfinite(params.occlusion) ? std::clamp(params.occlusion, 0.0f, 1.0f) : 0.0f;
    return taken;
}

bool fades(const VoiceParams& params) { return params.maxDistance > params.minDistance; }

bool pastFar(const VoiceParams& params, float distance) {
    // Written so that a NaN distance, from a place that is not finite, is past the far one too.
    return fades(params) && !(distance < params.maxDistance);
}

float inverseRolloffGain(const VoiceParams& params, float distance) {
    if (!fades(params)) return 1.0f;
    // Before the near distance, which is at least a centimeter and may be the larger one here.
    if (pastFar(params, distance)) return 0.0f;
    const float lo = std::max(params.minDistance, INVERSE_ROLLOFF_MIN_DISTANCE);
    const float hi = params.maxDistance;
    if (distance <= lo) return 1.0f;
    const float floor = lo / hi;
    return (lo / distance - floor) / (1.0f - floor);
}

void sayOfAttempt(bool retried, const char* source, std::string_view text) {
    // An attempt that follows a failed one usually fails for the same reason, which is already logged.
    if (retried) {
        LOG_DEBUG("%s%.*s", source, static_cast<int>(text.size()), text.data());
        return;
    }
    LOG_WARNING("%s%.*s", source, static_cast<int>(text.size()), text.data());
}

void forwardBackendLog(void* userData, ma_uint32 level, const char* message) {
    // Below warnings, miniaudio lists the device's capabilities at every open.
    if (message == nullptr || (level != MA_LOG_LEVEL_WARNING && level != MA_LOG_LEVEL_ERROR)) return;

    // A newline at the end would break the log's line.
    std::string_view text(message);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
    if (text.empty()) return;

    // userData is Backend::retrying. This runs on the caller's thread, the device's and miniaudio's mixer thread. An error is logged as a warning, because it may be one backend of several that declined. update() reports when all of them have.
    const auto& retrying = *static_cast<const std::atomic<bool>*>(userData);
    sayOfAttempt(retrying.load(std::memory_order_relaxed), "miniaudio: ", text);
}

} // namespace

struct Device::Backend : std::enable_shared_from_this<Device::Backend> {
    enum class Output : uint8_t {
        Waiting,  ///< There is no device. The next attempt starts at openAt.
        Opening,  ///< The device's thread opens one (Work::Open).
        Started,  ///< A device is started. It counts as playing once it pulls the mix.
        Playing,
    };

    struct Voice {
        enum class State : uint8_t {
            Playing,      ///< Sounds, or has reached its end, which only the mixer knows.
            Paused,       ///< Held by pauseVoice(). Only resumeVoice() lets it go.
            PausedByAll,  ///< Held by pauseAllVoices(). resumeAllVoices() or resumeVoice() lets it go.
            Stopping,     ///< Fades out, and then update() frees it. find() does not return it, so callers see it as gone.
        };

        ma_sound            sound;
        ClipReader          reader;
        State               state   = State::Playing;
        VoiceParams         params;                    ///< As sanitized() gave them. An inverse rolloff's gain is worked out from them again as the ear moves.
        FilterNode          tone;                      ///< The voice's gain, and the occlusion's low-pass.
        bool                ringing = false;           ///< Whether the filter goes to the reverb node, and not straight to the mix.
        bool                waiting = false;           ///< Whether the loop is out of the mix because it gave way, or found no place at its start, until update() gives it one.

        std::shared_ptr<const Clip::Sound> source;  ///< Keeps the reader's samples alive.

        bool isPaused() const { return state == State::Paused || state == State::PausedByAll; }

        bool isPausedOrWaiting() const { return isPaused() || (waiting && state == State::Playing); }
    };

    struct Attempt {
        std::optional<uint64_t> started;   ///< The value of pulls when the device started, or nothing if it did not.
        std::string             noOutput;  ///< Why the backend had no output to open. update() logs it, because the device's thread may outlive close().
    };

    enum class Work : uint8_t {
        None,   ///< It waits. How the last attempt went is in lastAttempt.
        Open,   ///< Open a device in place of the last one.
        End,    ///< End the device and the mixer's graph. It comes after an attempt that is running.
        Ended,  ///< The thread uses nothing of the mixer any more.
    };

    ma_log    log;
    bool      hasLog = false;
    ma_engine engine;

    std::unique_ptr<ma_context> context;  ///< The backend that a device opens on, made anew by each attempt. Null after a failed one, and when the mixer has no device. Only the device's thread makes and releases it: on Windows miniaudio enters COM on the thread that does the one, and leaves it on the thread that does the other.
    std::unique_ptr<ma_device>  device;   ///< Only the device's thread changes it. Between two attempts, the caller's thread reads its state. Null for a mixer opened with no device.

    std::thread             deviceThread;  ///< Started by the first attempt. It lives until close().
    std::mutex              workLock;      ///< For work, lastAttempt and letGo. Never held while the audio server is asked.
    std::condition_variable workChanged;
    Work                    work = Work::None;
    Attempt                 lastAttempt;
    bool                    letGo = false;  ///< Whether close() has stopped waiting for the thread, which then releases the log when it ends.

    Output                output       = Output::Waiting;
    std::atomic<bool>     retrying{false};       ///< Whether the running attempt follows one that failed, so that its lines go to Debug (sayOfAttempt).
    std::atomic<uint64_t> pulls{0};              ///< The blocks the device has pulled, counted on miniaudio's thread.
    uint64_t              pulled       = 0;      ///< The value of pulls at the last update().
    Clock::duration       unpulled{};            ///< The caller's time since the last pull, or since the device started or its attempt began. Each update() adds at most as long as the frame before it took.
    Clock::time_point     tendedAt{};            ///< When update() last ran.
    Clock::duration       frameBefore{};         ///< The time between the last two update() calls.
    Clock::time_point     openAt{};              ///< When the next attempt may start.
    bool                  played       = false;  ///< Whether a device has played since open(). The next one is then logged as open again.
    bool                  saidNoDevice = false;  ///< Whether the log already says that no device plays (declareNoDevice), until one does.
    bool                  lastFailed   = false;  ///< Whether the last attempt failed to open or start a device.

    std::unordered_map<VoiceId, std::unique_ptr<Voice>> voices;  ///< On the heap, because a sound and its reader must not move once they are initialized.

    FilterNode                  master;  ///< The master gain, over the voices and the reverb. The reverb's silence runs through it while nothing plays, so a gain set then is reached before the next sound.
    std::unique_ptr<ReverbNode> reverb;  ///< Null when its node could not be made, and then only the reverb is missing.

    bool atLimit = false;  ///< Whether as many voices play as the caller's limit, logged once each time it is reached.

    BusGains busGains;  ///< As Device::setBusGain() set them.

    // Weakest first: by priority, then by the gain the voice is heard at, then the oldest. A voice yet to start has id 0, so it ranks above no voice that is as loud.
    struct Rank {
        int     priority = 0;
        float   gain     = 0.0f;
        VoiceId id       = 0;

        bool operator<(const Rank& other) const {
            if (priority != other.priority) return priority < other.priority;
            if (gain != other.gain) return gain < other.gain;
            return id < other.id;
        }
    };

    Voice* find(VoiceId id) const {
        auto it = voices.find(id);
        if (it == voices.end() || it->second->state == Voice::State::Stopping) return nullptr;
        return it->second.get();
    }

    static void release(Voice& voice) {
        // The reader goes last: the mixer may read it until the sound is detached.
        ma_sound_uninit(&voice.sound);
        ma_node_uninit(&voice.tone.base, nullptr);
        ma_data_source_uninit(&voice.reader.base);
    }

    ma_result addNode(const ma_node_vtable& vtable, ma_node_base& node, ma_node* to) {
        const ma_uint32 channels = ma_engine_get_channels(&engine);
        ma_node_config  config   = ma_node_config_init();
        config.vtable          = &vtable;
        config.pInputChannels  = &channels;
        config.pOutputChannels = &channels;
        const ma_result made = ma_node_init(ma_engine_get_node_graph(&engine), &config, nullptr, &node);
        if (made == MA_SUCCESS) ma_node_attach_output_bus(&node, 0, to, 0);
        return made;
    }

    bool initMaster() {
        master.filter.prepare(ma_engine_get_sample_rate(&engine), ma_engine_get_channels(&engine));
        return addNode(FILTER_VTABLE, master.base, ma_engine_get_endpoint(&engine)) == MA_SUCCESS;
    }

    bool route(Voice& voice) {
        voice.tone.filter.prepare(ma_engine_get_sample_rate(&engine), ma_engine_get_channels(&engine));
        if (addNode(FILTER_VTABLE, voice.tone.base, &master.base) != MA_SUCCESS) return false;
        // The sound last, so that nothing flows through a half-built chain.
        ma_node_attach_output_bus(&voice.sound, 0, &voice.tone.base, 0);
        return true;
    }

    void initReverb() {
        auto node = std::make_unique<ReverbNode>();
        node->tank.prepare(ma_engine_get_sample_rate(&engine), ma_engine_get_channels(&engine));
        if (addNode(REVERB_VTABLE, node->base, &master.base) != MA_SUCCESS) {
            LOG_WARNING("The room's reverb could not be set up - sounds play dry");
            return;
        }
        reverb = std::move(node);
    }

    // After the voices that feed them.
    void uninitNodes() {
        if (reverb) ma_node_uninit(&reverb->base, nullptr);
        reverb.reset();
        ma_node_uninit(&master.base, nullptr);
    }

    static bool rolledOffHere(const VoiceParams& params) {
        // miniaudio's inverse rolloff never reaches silence.
        return params.spatial && params.rolloff == Rolloff::Inverse;
    }

    float earDistance(const glm::vec3& position) const {
        const ma_vec3f ear = ma_engine_listener_get_position(&engine, 0);
        return glm::length(position - glm::vec3(ear.x, ear.y, ear.z));
    }

    float busGain(BusId bus) const {
        const auto it = busGains.find(bus);
        return it != busGains.end() ? it->second : 1.0f;
    }

    float ownGain(const VoiceParams& params) const {
        const float gain = params.volume * busGain(params.bus) * Acoustics::occludedGain(params.occlusion);
        if (!params.spatial) return gain;
        const float distance = earDistance(params.position);
        if (rolledOffHere(params)) return gain * inverseRolloffGain(params, distance);
        // miniaudio's linear curve may leave a trace of sound at the far distance, by how it rounds the distance.
        return ma_engine_listener_is_enabled(&engine, 0) == MA_TRUE && pastFar(params, distance) ? 0.0f : gain;
    }

    void applyGain(Voice& voice) const { voice.tone.filter.setGain(ownGain(voice.params)); }

    void setBusGain(BusId bus, float gain) {
        busGains[bus] = gain;
        for (auto& entry : voices) {
            if (entry.second->params.bus == bus) applyGain(*entry.second);
        }
    }

    void hear(const std::optional<Listener>& ear) {
        ma_engine_listener_set_enabled(&engine, 0, ear ? MA_TRUE : MA_FALSE);
        if (ear) {
            ma_engine_listener_set_position(&engine, 0, ear->position.x, ear->position.y, ear->position.z);
            ma_engine_listener_set_direction(&engine, 0, ear->forward.x, ear->forward.y, ear->forward.z);
            ma_engine_listener_set_world_up(&engine, 0, ear->up.x, ear->up.y, ear->up.z);
        }
        // For every voice, also one that nobody updates.
        for (auto& entry : voices) {
            if (entry.second->params.spatial) applyGain(*entry.second);
        }
    }

    void ring(float decaySeconds, float wet) {
        if (!reverb) return;
        reverb->tank.setDecay(decaySeconds);
        reverb->tank.setWet(wet);
    }

    float heardGain(const VoiceParams& params) const {
        float gain = ownGain(params);
        if (!params.spatial) return gain;
        if (ma_engine_listener_is_enabled(&engine, 0) == MA_FALSE) return 0.0f;
        if (fades(params) && !rolledOffHere(params)) {
            // miniaudio's linear curve, as the mixer applies it.
            const float full = params.minDistance;
            const float span = params.maxDistance - full;
            gain *= 1.0f - std::clamp((earDistance(params.position) - full) / span, 0.0f, 1.0f);
        }
        return std::isfinite(gain) ? gain : 0.0f;
    }

    static bool holdsAPlace(const Voice& voice) {
        return voice.state != Voice::State::Stopping && !voice.waiting
            && ma_sound_at_end(&voice.sound) == MA_FALSE;
    }

    size_t liveVoices() const {
        size_t live = 0;
        for (const auto& [id, voice] : voices) live += holdsAPlace(*voice) ? 1 : 0;
        return live;
    }

    Rank rankOf(
        const VoiceParams& params,
        VoiceId id = 0
    ) const { return {params.priority, heardGain(params), id}; }

    // The playing voice that gives way first, or 0. Given a rank, only one below it.
    VoiceId weakestVoice(const std::optional<Rank>& below = std::nullopt) const {
        std::optional<Rank> weakest;
        for (const auto& [id, voice] : voices) {
            if (voice->state != Voice::State::Playing || !holdsAPlace(*voice)) continue;
            const Rank rank = rankOf(voice->params, id);
            if (below && !(rank < *below)) continue;
            if (!weakest || rank < *weakest) weakest = rank;
        }
        return weakest ? weakest->id : 0;
    }

    std::optional<Rank> strongestWaiting() const {
        std::optional<Rank> strongest;
        for (const auto& [id, voice] : voices) {
            // A paused voice waits for its resume first.
            if (!voice->waiting || voice->state != Voice::State::Playing) continue;
            const Rank rank = rankOf(voice->params, id);
            if (!strongest || *strongest < rank) strongest = rank;
        }
        return strongest;
    }

    // A sound's clock moves only when the mix reads it.
    static bool isUnread(const Voice& voice) { return ma_sound_get_time_in_pcm_frames(&voice.sound) == 0; }

    static void fadeOut(Voice& voice) {
        // A fade would play the first milliseconds of a sound that has not been heard.
        if (isUnread(voice)) {
            ma_sound_stop(&voice.sound);
            return;
        }
        ma_sound_stop_with_fade_in_milliseconds(&voice.sound, STOP_FADE_MS);
    }

    void stop(VoiceId id) {
        auto it = voices.find(id);
        if (it == voices.end()) return;

        Voice& stopping = *it->second;
        // Stopping it again would start the fade again.
        if (stopping.state == Voice::State::Stopping) return;
        if (isUnread(stopping)) {
            // There is nothing to fade out.
            release(stopping);
            voices.erase(it);
            return;
        }

        // The mixer needs the sound until the fade ends. update() frees it.
        stopping.state = Voice::State::Stopping;
        fadeOut(stopping);
    }

    void giveWay(VoiceId id) {
        Voice& voice = *voices.at(id);
        // A sound that plays once would be heard after its moment.
        if (!voice.params.loop) {
            stop(id);
            return;
        }
        voice.waiting = true;
        fadeOut(voice);
    }

    void giveBackPlaces(size_t limit) {
        while (const std::optional<Rank> strongest = strongestWaiting()) {
            Voice& voice = *voices.at(strongest->id);
            if (liveVoices() >= limit) {
                const VoiceId weaker = weakestVoice(rankOf(voice.params));
                // No other waiting voice ranks above the strongest.
                if (weaker == 0) return;
                giveWay(weaker);
            }
            voice.waiting = false;
            resumeSound(voice);
        }
    }

    void apply(Voice& voice, const VoiceParams& params) {
        voice.params = params;
        applyGain(voice);

        ma_sound_set_pitch(&voice.sound, params.pitch);
        voice.reader.looping.store(params.loop, std::memory_order_relaxed);

        const float occlusion = params.occlusion;
        voice.tone.filter.setCutoff(occlusion > 0.0f ? Acoustics::occludedCutoff(occlusion) : VoiceFilter::OPEN);

        const bool ringing = params.reverb && reverb != nullptr;
        if (ringing != voice.ringing) {
            ma_node* to = ringing ? &reverb->base : &master.base;
            if (ma_node_attach_output_bus(&voice.tone.base, 0, to, 0) == MA_SUCCESS) {
                voice.ringing = ringing;
            }
        }

        ma_sound_set_spatialization_enabled(&voice.sound, params.spatial ? MA_TRUE : MA_FALSE);
        if (!params.spatial) return;

        ma_sound_set_position(&voice.sound, params.position.x, params.position.y, params.position.z);
        // The library's own curve needs a flat one in miniaudio. The model `none` would also drop the panning and the volume.
        ma_sound_set_rolloff(&voice.sound, rolledOffHere(params) ? 0.0f : 1.0f);
        ma_sound_set_min_distance(&voice.sound, params.minDistance);
        ma_sound_set_max_distance(&voice.sound, params.maxDistance);
    }

    static void pauseSound(Voice& voice, Voice::State state) {
        voice.state = state;
        fadeOut(voice);
    }

    static void resumeSound(Voice& voice) {
        voice.state = Voice::State::Playing;
        // update() gives a waiting voice its place.
        if (voice.waiting) return;
        // ma_sound_start rewinds a sound that is at its end, so one that ran out during the pause's fade would play again.
        if (ma_sound_at_end(&voice.sound) == MA_TRUE) return;

        // A pause leaves a stop time and a fader on its way to zero.
        ma_sound_set_stop_time_in_pcm_frames(&voice.sound, ~static_cast<ma_uint64>(0));
        // Not from 0: a sound that still fades out would jump to it first.
        ma_sound_set_fade_in_milliseconds(&voice.sound, FADER_NOW, 1.0f, STOP_FADE_MS);
        ma_sound_start(&voice.sound);
    }

    void initLog() {
        if (ma_log_init(nullptr, &log) != MA_SUCCESS) return;
        ma_log_register_callback(&log, ma_log_callback_init(forwardBackendLog, &retrying));
        hasLog = true;
    }

    void uninitLog() {
        if (!hasLog) return;
        ma_log_uninit(&log);
        hasLog = false;
    }

    bool initEngine(ma_uint32 sampleRate, ma_uint32 channels) {
        ma_engine_config config = ma_engine_config_init();
        // render() pulls the mixer, or the library's own device does (pullMix).
        config.pLog       = hasLog ? &log : nullptr;
        config.noDevice   = MA_TRUE;
        config.sampleRate = sampleRate;
        config.channels   = channels;
        // Each further listener would cost a spatializer pass even when unused.
        config.listenerCount = 1;
        if (ma_engine_init(&config, &engine) != MA_SUCCESS) return false;
        if (!initMaster()) {
            ma_engine_uninit(&engine);
            return false;
        }
        initReverb();
        return true;
    }

    static std::shared_ptr<Backend> make(ma_uint32 sampleRate, ma_uint32 channels, const Device& owner) {
        auto backend = std::make_shared<Backend>();
        // The log comes first, so that it also gets what miniaudio logs while the mixer starts.
        backend->initLog();
        if (!backend->initEngine(sampleRate, channels)) {
            backend->uninitLog();
            return nullptr;
        }
        backend->busGains = owner.m_busGains;
        backend->master.filter.setGain(owner.m_masterGain);
        backend->hear(owner.m_ear);
        backend->ring(owner.m_roomDecay, owner.m_roomWet);
        return backend;
    }

    static void pullMix(ma_device* device, void* out, [[maybe_unused]] const void* in, ma_uint32 frameCount) {
        auto* backend = static_cast<Backend*>(device->pUserData);
        backend->pulls.fetch_add(1, std::memory_order_relaxed);
        ma_engine_read_pcm_frames(&backend->engine, out, frameCount, nullptr);
    }

    bool initContext() {
        auto made = std::make_unique<ma_context>();
        ma_context_config config = ma_context_config_init();
        config.pLog = hasLog ? &log : nullptr;
        // With no backend named, miniaudio takes the first one in its order that answers.
        if (ma_context_init(nullptr, 0, &config, made.get()) != MA_SUCCESS) return false;
        context = std::move(made);
        return true;
    }

    void releaseContext() {
        if (!context) return;
        ma_context_uninit(context.get());
        context.reset();
    }

    bool listsOutput(std::string& noOutput) {
        bool listed = false;
        const auto playback = [](
            ma_context*,
            ma_device_type type,
            const ma_device_info*,
            void* found
        ) -> ma_bool32 {
            if (type != ma_device_type_playback) return MA_TRUE;
            *static_cast<bool*>(found) = true;
            return MA_FALSE;
        };
        const ma_result result = ma_context_enumerate_devices(context.get(), playback, &listed);
        if (listed) return true;
        const std::string backend = ma_get_backend_name(context->backend);
        if (result == MA_SUCCESS) {
            noOutput = backend + " lists no output";
        } else {
            noOutput = backend + " cannot list its outputs - " + ma_result_description(result);
        }
        return false;
    }

    bool initDevice() {
        ma_device_config config = ma_device_config_init(ma_device_type_playback);
        config.playback.format            = ma_format_f32;
        config.playback.channels          = MIX_CHANNELS;
        config.sampleRate                 = MIX_RATE;
        config.dataCallback               = pullMix;
        config.pUserData                  = this;
        config.noPreSilencedOutputBuffer  = MA_TRUE;
        config.noClip                     = MA_TRUE;
        // WASAPI's rerouting restarts the device from miniaudio's own thread, which would race the device's.
        config.wasapi.noAutoStreamRouting = MA_TRUE;
        return ma_device_init(context.get(), &config, device.get()) == MA_SUCCESS;
    }

    void endDevice() {
        // Before uninit, which alone would wait for a data loop that nothing wakes.
        ma_device_stop(device.get());
        ma_device_uninit(device.get());
    }

    Attempt openDevice(bool retry) {
        retrying.store(retry, std::memory_order_relaxed);
        endDevice();
        // A server that comes back may belong to another backend, and an old one may hold a connection to a server that is gone.
        releaseContext();
        Attempt attempt;
        // List the outputs before opening one. When PulseAudio has no sink, miniaudio's open leaks its connection to the server, and ma_context_get_device_info crashes.
        const bool opened  = initContext() && listsOutput(attempt.noOutput) && initDevice();
        const bool started = opened && ma_device_start(device.get()) == MA_SUCCESS;
        if (opened && !started) ma_device_uninit(device.get());
        if (!started) releaseContext();
        retrying.store(false, std::memory_order_relaxed);
        if (started) attempt.started = pulls.load(std::memory_order_relaxed);
        return attempt;
    }

    void liveWithDevice() {
        std::unique_lock<std::mutex> lock(workLock);
        for (;;) {
            workChanged.wait(lock, [this] { return work != Work::None; });
            if (work == Work::End) break;
            const bool retry = lastFailed;
            lock.unlock();
            Attempt attempt = openDevice(retry);
            lock.lock();
            lastAttempt = std::move(attempt);
            // close() may have asked for the end meanwhile.
            if (work == Work::Open) work = Work::None;
        }
        lock.unlock();
        // miniaudio's thread reads the mixer until the device has ended.
        endDevice();
        ma_engine_uninit(&engine);
        releaseContext();
        lock.lock();
        work = Work::Ended;
        workChanged.notify_one();
        if (!letGo) return;
        lock.unlock();
        uninitLog();
    }

    void ask(Work wanted) {
        const std::lock_guard<std::mutex> lock(workLock);
        work = wanted;
        workChanged.notify_one();
    }

    void startOpening(Clock::time_point now) {
        output = Output::Waiting;
        if (now < openAt) return;
        openAt   = now + REOPEN_INTERVAL;
        unpulled = Clock::duration::zero();
        if (!deviceThread.joinable()) {
            try {
                // The thread shares the mixer, which close() may have to leave to it.
                deviceThread = std::thread([self = shared_from_this()] { self->liveWithDevice(); });
            } catch (const std::system_error& error) {
                const std::string why = "no thread starts to open one (" + std::string(error.what()) + "); ";
                declareNoDevice((why + TRIED_AGAIN).c_str());
                return;
            }
        }
        ask(Work::Open);
        output = Output::Opening;
    }

    std::optional<Attempt> takeAttempt() {
        const std::lock_guard<std::mutex> lock(workLock);
        if (work == Work::Open) return std::nullopt;
        return std::move(lastAttempt);
    }

    void declareNoDevice(const char* why) {
        if (!saidNoDevice) LOG_WARNING("No audio device plays - %s", why);
        saidNoDevice = true;
        letGoUnheard();
    }

    bool heardLate() const { return device && output != Output::Playing && (played || saidNoDevice); }

    void letGoUnheard() {
        for (auto it = voices.begin(); it != voices.end();) {
            const Voice& voice = *it->second;
            const bool unheard = voice.state == Voice::State::Playing && !voice.params.loop && isUnread(voice);
            if (!unheard) {
                ++it;
                continue;
            }
            release(*it->second);
            it = voices.erase(it);
        }
    }

    void tend(Clock::time_point now) {
        // A process stopped at a breakpoint stops its device's thread too, so the long frame after it counts only as long as the frame before.
        const Clock::duration since = now - tendedAt;
        const Clock::duration frame = std::min(since, frameBefore);
        frameBefore = since;
        tendedAt    = now;

        if (output == Output::Waiting) {
            startOpening(now);
            return;
        }
        if (output == Output::Opening) {
            const std::optional<Attempt> attempt = takeAttempt();
            if (!attempt) {
                unpulled += frame;
                if (unpulled >= UNPULLED_LIMIT && !saidNoDevice) {
                    declareNoDevice(UNANSWERED);
                }
                return;
            }
            if (!attempt->noOutput.empty()) sayOfAttempt(lastFailed, "", attempt->noOutput);
            lastFailed = !attempt->started;
            if (!attempt->started) {
                declareNoDevice(TRIED_AGAIN);
                startOpening(now);
                return;
            }
            output   = Output::Started;
            pulled   = *attempt->started;
            unpulled = Clock::duration::zero();
            return;
        }

        // The start itself may already fill the stream, as PulseAudio's does, so only a later pull counts.
        const uint64_t seen  = pulls.load(std::memory_order_relaxed);
        const bool     fresh = seen != pulled;
        pulled   = seen;
        unpulled = fresh ? Clock::duration::zero() : unpulled + frame;
        if (output == Output::Started && fresh) {
            output       = Output::Playing;
            saidNoDevice = false;
            LOG_INFO(
                "Audio device open%s (%s, %u Hz, %u channel(s))",
                played ? " again" : "",
                ma_get_backend_name(context->backend),
                device->playback.internalSampleRate,
                device->playback.internalChannels
            );
            played = true;
        }

        // A device that was unplugged stops by itself. PulseAudio leaves a device started when its server or its sink goes away.
        const bool stopped = ma_device_get_state(device.get()) == ma_device_state_stopped;
        if (!stopped && unpulled < UNPULLED_LIMIT) return;
        if (output == Output::Playing) {
            LOG_WARNING("The audio device was lost (unplugged?) - opening the default device again");
            // Another device would play these one-shots late, and all at once.
            letGoUnheard();
        } else {
            declareNoDevice(TRIED_AGAIN);
        }
        startOpening(now);
    }

    bool end() {
        if (!deviceThread.joinable()) {
            ma_engine_uninit(&engine);
            return true;
        }
        ask(Work::End);
        std::unique_lock<std::mutex> lock(workLock);
        if (workChanged.wait_for(lock, CLOSE_LIMIT, [this] { return work == Work::Ended; })) {
            lock.unlock();
            deviceThread.join();
            return true;
        }
        // The thread's lines would reach the log after close() has returned. miniaudio holds its log's lock for each line, so this waits for one that is being written.
        if (hasLog) ma_log_unregister_callback(&log, ma_log_callback_init(forwardBackendLog, nullptr));
        letGo = true;
        lock.unlock();
        deviceThread.detach();
        return false;
    }
};

Device::Device()  = default;
Device::~Device() { close(); }

bool Device::open() {
    if (m_backend) {
        return VKM_GUARD(m_backend->device != nullptr, "A mixer with no device is open - close() it first");
    }

    m_backend = Backend::make(MIX_RATE, MIX_CHANNELS, *this);
    if (!m_backend) {
        LOG_WARNING("Audio mixer failed to initialize - nothing will play");
        return false;
    }
    m_backend->device   = std::make_unique<ma_device>();
    m_backend->tendedAt = Clock::now();
    m_backend->startOpening(m_backend->tendedAt);
    return true;
}

bool Device::openOffline(uint32_t sampleRate, uint32_t channels) {
    if (m_backend) {
        // Another rate or channel count would mix into a buffer of another shape.
        const bool shape = ma_engine_get_sample_rate(&m_backend->engine) == sampleRate
            && ma_engine_get_channels(&m_backend->engine) == channels;
        return VKM_GUARD(
            !m_backend->device && shape,
            "Another mixer is open - close() it before openOffline(%u, %u)",
            sampleRate,
            channels
        );
    }

    m_backend = Backend::make(sampleRate, channels, *this);
    if (!m_backend) {
        LOG_WARNING("Offline audio mixer failed to initialize");
        return false;
    }
    LOG_INFO("Audio mixer open with no device (%u Hz, %u channel(s))", sampleRate, channels);
    return true;
}

void Device::close() {
    if (!m_backend) return;

    // The voices go first, without a fade, because stopping the device may wait for the audio server. The device may still read the mix: the graph releases a node only between two reads. After this nothing holds a clip.
    for (auto& entry : m_backend->voices) Backend::release(*entry.second);
    m_backend->voices.clear();
    m_backend->uninitNodes();

    const std::shared_ptr<Backend> ending = std::move(m_backend);
    if (ending->end()) {
        // The log goes last, so that it gets what the rest logged while it ended.
        ending->uninitLog();
    } else {
        LOG_WARNING(
            "The audio server has not answered in %lld s - closing lets go of its device, which ends once "
            "the server answers, or with the program",
            static_cast<long long>(CLOSE_LIMIT.count())
        );
    }
    LOG_INFO("Audio mixer closed");
}

bool Device::isPlaying() const {
    return m_backend && (!m_backend->device || m_backend->output == Backend::Output::Playing);
}

uint64_t Device::render(float* frames, uint64_t frameCount) {
    if (!m_backend) return 0;
    if (!VKM_GUARD(frames != nullptr || frameCount == 0, "render() into no buffer")) return 0;
    // The device's own thread reads this mixer.
    if (!VKM_GUARD(m_backend->device == nullptr, "render() on a mixer a device pulls")) return 0;

    ma_uint64 read = 0;
    if (ma_engine_read_pcm_frames(&m_backend->engine, frames, frameCount, &read) != MA_SUCCESS) {
        return 0;
    }
    return read;
}

VoiceId Device::play(const Clip& clip, const VoiceParams& params) {
    if (!m_backend || clip.sampleCount() == 0) return 0;

    // Nothing is mixed while no device plays, and a one-shot would be heard long after its moment.
    if (!params.loop && m_backend->heardLate()) return 0;

    const VoiceParams heard = sanitized(params);

    // The map also holds voices that fade out, so count the live ones.
    VoiceId yielding = 0;
    bool waits = false;
    if (m_backend->voices.size() >= m_voiceLimit && m_backend->liveVoices() >= m_voiceLimit) {
        if (!m_backend->atLimit) {
            m_backend->atLimit = true;
            LOG_WARNING(
                "Audio voice limit of %zu reached; the least important, quietest sounds make room "
                "from now on. A caller starting a sound every frame is the usual cause.",
                m_voiceLimit
            );
        }
        yielding = m_backend->weakestVoice(m_backend->rankOf(heard));
        if (yielding == 0 && !heard.loop) return 0;
        waits = yielding == 0;
    } else {
        m_backend->atLimit = false;
    }

    auto voice = std::make_unique<Backend::Voice>();
    voice->source = clip.m_sound;
    ma_data_source_config readerConfig = ma_data_source_config_init();
    readerConfig.vtable = &CLIP_VTABLE;
    const ma_result readerResult = ma_data_source_init(&readerConfig, &voice->reader.base);
    if (readerResult != MA_SUCCESS) {
        LOG_WARNING("A sound's reader could not be made: %s", ma_result_description(readerResult));
        return 0;
    }
    voice->reader.samples  = voice->source->samples.data();
    voice->reader.frames   = clip.frameCount();
    voice->reader.channels = clip.channels();
    voice->reader.rate     = clip.sampleRate();

    const ma_result soundResult = ma_sound_init_from_data_source(
        &m_backend->engine,
        &voice->reader.base,
        0,
        nullptr,
        &voice->sound
    );
    if (soundResult != MA_SUCCESS) {
        LOG_WARNING("A sound could not be made: %s", ma_result_description(soundResult));
        ma_data_source_uninit(&voice->reader.base);
        return 0;
    }
    voice->reader.trailing = ma_resampler_get_input_latency(&voice->sound.engineNode.resampler);
    if (!m_backend->route(*voice)) {
        LOG_WARNING("A sound's filter could not be made; it does not play");
        ma_sound_uninit(&voice->sound);
        ma_data_source_uninit(&voice->reader.base);
        return 0;
    }

    // The only model in which minDistance and maxDistance mean what their names say. Nothing tracks velocity, so there is no Doppler effect.
    ma_sound_set_attenuation_model(&voice->sound, ma_attenuation_model_linear);
    ma_sound_set_doppler_factor(&voice->sound, 0.0f);

    const VoiceId id = m_nextVoice++;
    Backend::Voice& stored = *(m_backend->voices[id] = std::move(voice));

    stored.waiting = waits;
    m_backend->apply(stored, heard);
    if (waits) return id;
    const ma_result startResult = ma_sound_start(&stored.sound);
    if (startResult != MA_SUCCESS) {
        LOG_WARNING("A sound could not be started: %s", ma_result_description(startResult));
        stopVoice(id);
        return 0;
    }
    // After the new sound has started, so that one that fails to start leaves the mix as it was.
    if (yielding != 0) m_backend->giveWay(yielding);
    return id;
}

void Device::updateVoice(VoiceId voice, const VoiceParams& params) {
    if (!m_backend) return;
    if (Backend::Voice* v = m_backend->find(voice)) m_backend->apply(*v, sanitized(params));
}

bool Device::isVoiceActive(VoiceId voice) const {
    if (!m_backend) return false;
    const Backend::Voice* v = m_backend->find(voice);
    // Not ma_sound_is_playing: the node of a paused voice is stopped, but the voice has not finished.
    return v != nullptr && ma_sound_at_end(&v->sound) == MA_FALSE;
}

void Device::pauseVoice(VoiceId voice) {
    if (!m_backend) return;
    Backend::Voice* v = m_backend->find(voice);
    if (v == nullptr) return;

    // The pause may change owner, but the fade is not started again.
    if (v->isPaused()) {
        v->state = Backend::Voice::State::Paused;
        return;
    }
    Backend::pauseSound(*v, Backend::Voice::State::Paused);
}

void Device::resumeVoice(VoiceId voice) {
    if (!m_backend) return;
    Backend::Voice* v = m_backend->find(voice);
    if (v == nullptr || !v->isPaused()) return;
    Backend::resumeSound(*v);
}

bool Device::isVoicePaused(VoiceId voice) const {
    if (!m_backend) return false;
    const Backend::Voice* v = m_backend->find(voice);
    return v != nullptr && v->isPaused();
}

float Device::voiceCursor(VoiceId voice) const {
    if (!m_backend) return 0.0f;
    const Backend::Voice* v = m_backend->find(voice);
    if (v == nullptr) return 0.0f;

    float cursor = 0.0f;
    ma_sound_get_cursor_in_seconds(&v->sound, &cursor);
    // The mixer may read a looping pass to its end before it starts the next. Times are compared, because the last frames of a very long clip round to its length. A voice that ended before its loop was switched on has no next pass.
    const float length = static_cast<float>(v->reader.frames) / static_cast<float>(v->reader.rate);
    const bool  loops  = v->params.loop && ma_sound_at_end(&v->sound) == MA_FALSE;
    return loops && cursor >= length ? 0.0f : cursor;
}

void Device::seekVoice(VoiceId voice, float seconds) {
    if (!m_backend) return;
    Backend::Voice* v = m_backend->find(voice);
    if (v == nullptr) return;

    // miniaudio refuses a seek past the end but still moves the sound's clock. Clamped before the cast, because converting a time larger than a ma_uint64 holds is undefined.
    const double end   = static_cast<double>(v->reader.frames);
    const double frame = std::isfinite(seconds) ? static_cast<double>(seconds) * v->reader.rate : 0.0;
    ma_sound_seek_to_pcm_frame(&v->sound, static_cast<ma_uint64>(std::clamp(frame, 0.0, end)));
}

void Device::setVoiceLimit(size_t voices) {
    m_voiceLimit = voices;
    if (!m_backend) return;
    // A paused voice never gives way, so more than the limit may stay.
    while (m_backend->liveVoices() > voices) {
        const VoiceId weakest = m_backend->weakestVoice();
        if (weakest == 0) return;
        m_backend->giveWay(weakest);
    }
}

void Device::stopVoice(VoiceId voice) {
    if (m_backend) m_backend->stop(voice);
}

void Device::update() {
    if (!m_backend) return;

    if (m_backend->device) m_backend->tend(Clock::now());
    const bool heard = isPlaying();
    for (auto it = m_backend->voices.begin(); it != m_backend->voices.end(); ) {
        // A fade runs on the mix's clock, so while the mix is not heard a fading voice is finished at once. A paused or waiting voice's node is stopped too.
        const Backend::Voice& voice = *it->second;
        const ma_sound& sound = voice.sound;
        const bool finished = ma_sound_at_end(&sound) == MA_TRUE
            || (ma_sound_is_playing(&sound) == MA_FALSE && !voice.isPausedOrWaiting())
            || (voice.state == Backend::Voice::State::Stopping && !heard);
        if (!finished) {
            ++it;
            continue;
        }
        Backend::release(*it->second);
        it = m_backend->voices.erase(it);
    }
    m_backend->giveBackPlaces(m_voiceLimit);
}

void Device::stopAllVoices() {
    if (!m_backend) return;
    ma_node* output = &m_backend->master.base;
    for (auto it = m_backend->voices.begin(); it != m_backend->voices.end();) {
        // Before the stop, which may free the voice.
        const auto entry = it++;
        // Straight to the output: through the reverb node it would start a new reverb after the old one was silenced.
        Backend::Voice& voice = *entry->second;
        if (voice.ringing && ma_node_attach_output_bus(&voice.tone.base, 0, output, 0) == MA_SUCCESS) {
            voice.ringing = false;
        }
        stopVoice(entry->first);
    }
    if (m_backend->reverb) m_backend->reverb->tank.silence();
}

void Device::pauseAllVoices() {
    if (!m_backend) return;
    for (auto& entry : m_backend->voices) {
        Backend::Voice& voice = *entry.second;
        if (voice.state == Backend::Voice::State::Playing) {
            Backend::pauseSound(voice, Backend::Voice::State::PausedByAll);
        }
    }
}

void Device::resumeAllVoices() {
    if (!m_backend) return;
    for (auto& entry : m_backend->voices) {
        Backend::Voice& voice = *entry.second;
        if (voice.state == Backend::Voice::State::PausedByAll) Backend::resumeSound(voice);
    }
}

size_t Device::voiceCount() const {
    return m_backend ? m_backend->voices.size() : 0;
}

void Device::listen(const std::optional<Listener>& ear) {
    m_ear = ear;
    if (m_backend) m_backend->hear(m_ear);
}

void Device::setMasterGain(float gain) {
    m_masterGain = nonNegative(gain);
    if (m_backend) m_backend->master.filter.setGain(m_masterGain);
}

void Device::setBusGain(BusId bus, float gain) {
    m_busGains[bus] = nonNegative(gain);
    if (m_backend) m_backend->setBusGain(bus, m_busGains[bus]);
}

bool Device::isOutOfEarshot(const VoiceParams& params) const {
    if (!m_ear) return false;
    const VoiceParams heard = sanitized(params);
    return heard.spatial && pastFar(heard, glm::distance(heard.position, m_ear->position));
}

void Device::setRoomReverb(float decaySeconds, float wet) {
    m_roomDecay = decaySeconds;
    m_roomWet   = wet;
    if (m_backend) m_backend->ring(m_roomDecay, m_roomWet);
}

} // namespace Vkm::Audio
