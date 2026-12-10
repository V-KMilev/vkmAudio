#define VKM_LOG_CATEGORY "AUDIO"

#include "vkm_audio/device.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <future>
#include <memory>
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

namespace Vkm::Audio {

namespace {

constexpr ma_uint32 LOWPASS_ORDER = 1;  ///< The occlusion low-pass's order: one pole, falling 6 dB an octave as sound through a wall does.

constexpr float CUTOFF_STEP = 0.02f;  ///< How far an occlusion's cutoff may drift before the filter is retuned, as a share of it: a third of a semitone, a step no ear follows, so a voice whose occlusion holds is not retuned each frame for a drift unheard, and races the mixer less (docs/how-it-works.md, the known races).

constexpr float OPEN_RATES = 1000.0f;  ///< An open low-pass's cutoff, in multiples of the sample rate: so far above it that the pole keeps nothing of the last sample, and the sound passes exactly.

struct ReverbNode {
    ma_node_base base;  ///< First, so the graph's pointer to the node is a pointer to this.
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
    // Input and output run at one rate, so outFrames counts both.
    reverb->tank.process(dry, out[0], *outFrames);
    // The voices pass through the reverb, not beside it: a send would split each voice in two, and miniaudio copies a node's whole processed block to a second output read for fewer frames than the first.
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
};  ///< Run while nothing feeds it, so a tail rings on after its sound stops.

/**
 * A clip's 16-bit samples, read by the mixer as floats.
 *
 * miniaudio (0.11.25) mixes a source of another format through a cache it fills a mix block at a time, and drops the fill its end came in, so a clip lost its last frames past a whole block, and one shorter than a block was not heard at all. Handed floats, the sound takes the path that keeps them, converting as miniaudio would. Past the clip's end it reads as many silent frames as the sound's resampler holds back, so the last of the clip comes out of it too.
 */
struct ClipReader {
    ma_data_source_base    base;  ///< First, so the mixer's pointer to the source is a pointer to this.
    const int16_t*         samples  = nullptr;
    ma_uint64              frames   = 0;
    ma_uint64              trailing = 0;  ///< Silent frames read past the end: the sound's resampler's input latency.
    ma_uint32              channels = 0;
    ma_uint32              rate     = 0;
    std::atomic<ma_uint64> cursor{0};  ///< Moved by the mixer, read by voiceCursor(); past the clip's frames while the trailing silence is read.
};

ma_result readClip(ma_data_source* source, void* out, ma_uint64 frameCount, ma_uint64* taken) {
    auto& clip = *static_cast<ClipReader*>(source);
    const ma_uint64 at     = clip.cursor.load(std::memory_order_relaxed);
    const ma_uint64 heard  = at < clip.frames ? std::min(frameCount, clip.frames - at) : 0;
    const ma_uint64 silent = std::min(frameCount - heard, clip.frames + clip.trailing - std::max(at, clip.frames));
    ma_pcm_s16_to_f32(out, clip.samples + at * clip.channels, heard * clip.channels, ma_dither_mode_none);
    std::fill_n(static_cast<float*>(out) + heard * clip.channels, silent * clip.channels, 0.0f);
    const ma_uint64 count = heard + silent;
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

constexpr uint32_t STOP_FADE_MS = 5;  ///< How long a stopped voice takes to reach silence: short enough to read as a stop, long enough not to click.

constexpr float FADER_NOW = -1.0f;  ///< A fade's start volume that miniaudio replaces with the fader's own as the mixer applies the fade.

constexpr float INVERSE_ROLLOFF_MIN_DISTANCE = 0.01f;  ///< The nearest minDistance Rolloff::Inverse takes: 1/distance needs a distance to be full volume at.

using Clock = std::chrono::steady_clock;

constexpr ma_uint32 MIX_RATE     = 48000;  ///< The mix's rate and channels, fixed so the mixer is made before a device opens: a device converts them to its own.
constexpr ma_uint32 MIX_CHANNELS = 2;

constexpr std::chrono::milliseconds LONGEST_FRAME{100};  ///< The most one update() adds to a device's time unpulled, so a process stopped (a breakpoint, Ctrl+Z) or a frame that hitched counts as a short frame, not as a stall.

constexpr const char* TRIED_AGAIN = "the default device is tried again, and a loop waits for it";  ///< What follows "No audio device plays - " where one is tried again.

constexpr const char* UNANSWERED = "opening one waits on its audio server, which has not answered; a loop waits for it";  ///< The same, where an attempt has not answered in UNPULLED_LIMIT.

float nonNegative(float value) { return std::isfinite(value) ? std::max(0.0f, value) : 0.0f; }

VoiceParams sanitized(const VoiceParams& params) {
    VoiceParams taken = params;
    // A non-finite gain would take the whole mix non-finite.
    taken.volume = nonNegative(params.volume);
    // miniaudio ignores a pitch of 0 or below and stores a NaN, which passes that check: max then min land it on the floor, where std::clamp would hand it on. The mixer reads pitch times the frames it makes, so a wild pitch stalls the device's callback, and past about 4e6 overflows miniaudio's resampler.
    taken.pitch = std::min(VoiceParams::MAX_PITCH, std::max(VoiceParams::MIN_PITCH, params.pitch));
    // A non-finite distance survives the attenuation curve's divide-by-zero guard (`min >= max` is false for a NaN).
    taken.minDistance = nonNegative(params.minDistance);
    taken.maxDistance = nonNegative(params.maxDistance);
    taken.occlusion   = std::isfinite(params.occlusion) ? std::clamp(params.occlusion, 0.0f, 1.0f) : 0.0f;
    return taken;
}

bool fades(const VoiceParams& params) { return params.maxDistance > params.minDistance; }

float inverseRolloffGain(const VoiceParams& params, float distance) {
    if (!fades(params)) return 1.0f;
    const float lo = std::max(params.minDistance, INVERSE_ROLLOFF_MIN_DISTANCE);
    const float hi = params.maxDistance;
    if (distance <= lo) return 1.0f;
    if (!(distance < hi)) return 0.0f;
    const float floor = lo / hi;
    return (lo / distance - floor) / (1.0f - floor);
}

void sayOfAttempt(bool retried, const char* source, std::string_view text) {
    // An attempt after one that failed is said at Debug: it most often fails as that one did, which said why. One that fails for another reason is said there too.
    if (retried) {
        LOG_DEBUG("%s%.*s", source, static_cast<int>(text.size()), text.data());
        return;
    }
    LOG_WARNING("%s%.*s", source, static_cast<int>(text.size()), text.data());
}

void forwardBackendLog(void* userData, ma_uint32 level, const char* message) {
    // Below warnings, miniaudio lists the device's capabilities line after line on every open.
    if (message == nullptr || (level != MA_LOG_LEVEL_WARNING && level != MA_LOG_LEVEL_ERROR)) return;

    // Without miniaudio's trailing newline, which would break vkmLog's line.
    std::string_view text(message);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
    if (text.empty()) return;

    // userData is the opener's retrying flag, an atomic, as miniaudio's mixer, the opener and close()'s thread each call this. Errors at WARNING too: a backend "error" is usually one backend routinely declining; update() reports once every one has.
    const auto& retrying = *static_cast<const std::atomic<bool>*>(userData);
    sayOfAttempt(retrying.load(std::memory_order_relaxed), "miniaudio: ", text);
}

} // namespace

struct Device::Backend {
    enum class Output : uint8_t {
        Waiting,  ///< No device: one is tried again at openAt.
        Opening,  ///< One is being opened off the caller's thread (opening).
        Started,  ///< Open and started: it plays once it pulls.
        Playing,  ///< It pulls the mix.
    };

    struct Voice {
        enum class State : uint8_t {
            Playing,      ///< Sounding, or run to its end, which only the mixer knows.
            Paused,       ///< Held at its cursor by pauseVoice; only resumeVoice lets it go.
            PausedByAll,  ///< Held at its cursor by pauseAllVoices; resumeAllVoices gives it back.
            Stopping,     ///< Ramping to silence for update() to free; find() hides it, so it reads as gone.
        };

        ma_sound            sound;
        ClipReader          reader;
        State               state   = State::Playing;
        VoiceParams         params;                    ///< As last applied, sanitized: an inverse rolloff's gain is ours, redone as the ear moves.
        ma_lpf_node         lowpass;                   ///< Occlusion's, which runs to the output or through the room's reverb.
        bool                ringing = false;           ///< Running through the reverb node, not straight out.
        float               cutoff  = 0.0f;            ///< The low-pass's, as last tuned.

        std::shared_ptr<const Clip::Sound> source;  ///< Keeps the PCM the reader points at alive as long as this voice is.

        bool isPaused() const { return state == State::Paused || state == State::PausedByAll; }
    };

    struct Attempt {
        std::optional<uint64_t> started;   ///< pulls as the device started; none where it did not.
        std::string             noOutput;  ///< Why the backend offered no output to open, where the attempt failed there: said by update() as it takes the attempt, as a line from the opener's thread would reach the log after a close() that let go of it.
    };

    ma_log    log;
    bool      hasLog = false;
    ma_engine engine;

    std::unique_ptr<ma_context> context;  ///< The backend a device opens on, brought up afresh by each attempt; null before the first, after one that failed, and with no device.
    std::unique_ptr<ma_device>  device;   ///< Device-backed mixers only: the opener's while an open runs (opening), close()'s at the end, and between them the caller's, which reads its state alone.

    std::future<Attempt> opening;  ///< The open in flight (openDevice), which hands the device back to update().

    Output                output       = Output::Waiting;
    std::atomic<bool>     retrying{false};       ///< The opener is in an attempt after one that failed to open or start, whose lines go to Debug (sayOfAttempt).
    std::atomic<uint64_t> pulls{0};              ///< The blocks the device has pulled, counted on its thread for update().
    uint64_t              pulled       = 0;      ///< pulls as update() last saw them.
    Clock::duration       unpulled{};            ///< The caller's time with nothing pulled: since the device last pulled, or since it started or its attempt began, each update() counting at most LONGEST_FRAME.
    Clock::time_point     tendedAt{};            ///< When update() last ran.
    Clock::time_point     openAt{};              ///< When the next attempt may begin: REOPEN_INTERVAL after the last did.
    bool                  played       = false;  ///< Whether a device has played since open(): the next to play is one opened again.
    bool                  saidNoDevice = false;  ///< Whether it has been said that no device plays (declareNoDevice), which is said once until one does.
    bool                  lastFailed   = false;  ///< Whether the last attempt failed to open or start a device.

    std::unordered_map<VoiceId, std::unique_ptr<Voice>> voices;  ///< Each on the heap: a voice's sound and the reader it reads may not move once initialized.

    std::unique_ptr<ReverbNode> reverb;  ///< The room's, which every voice that asks runs through; null when its node could not be made, which costs only the reverb.

    bool budgetSpent  = false;  ///< Latched while MAX_ACTIVE_VOICES are live, so the warning is said once per saturation.
    bool keptCapSpent = false;  ///< The same, for MAX_KEPT_VOICES.

    Voice* find(VoiceId id) const {
        auto it = voices.find(id);
        if (it == voices.end() || it->second->state == Voice::State::Stopping) return nullptr;
        return it->second.get();
    }

    static void release(Voice& voice) {
        // The reader goes last: until the sound is detached, the mixer may still read it.
        ma_sound_uninit(&voice.sound);
        ma_lpf_node_uninit(&voice.lowpass, nullptr);
        ma_data_source_uninit(&voice.reader.base);
    }

    float openCutoff() const { return OPEN_RATES * static_cast<float>(ma_engine_get_sample_rate(&engine)); }

    bool route(Voice& voice) {
        ma_node_graph*  graph    = ma_engine_get_node_graph(&engine);
        const ma_uint32 channels = ma_engine_get_channels(&engine);
        const ma_uint32 rate     = ma_engine_get_sample_rate(&engine);
        voice.cutoff = openCutoff();
        const ma_lpf_node_config lpf = ma_lpf_node_config_init(channels, rate, voice.cutoff, LOWPASS_ORDER);
        if (ma_lpf_node_init(graph, &lpf, nullptr, &voice.lowpass) != MA_SUCCESS) return false;
        // The far end first, the sound last, so nothing flows through a half-built chain.
        ma_node_attach_output_bus(&voice.lowpass, 0, ma_engine_get_endpoint(&engine), 0);
        ma_node_attach_output_bus(&voice.sound, 0, &voice.lowpass, 0);
        return true;
    }

    void initReverb() {
        auto node = std::make_unique<ReverbNode>();
        ma_uint32 channels = ma_engine_get_channels(&engine);
        node->tank.prepare(ma_engine_get_sample_rate(&engine), channels);
        ma_node_config config = ma_node_config_init();
        config.vtable          = &REVERB_VTABLE;
        config.pInputChannels  = &channels;
        config.pOutputChannels = &channels;
        if (ma_node_init(ma_engine_get_node_graph(&engine), &config, nullptr, &node->base) != MA_SUCCESS) {
            LOG_WARNING("The room's reverb could not be set up - sounds play dry");
            return;
        }
        ma_node_attach_output_bus(&node->base, 0, ma_engine_get_endpoint(&engine), 0);
        reverb = std::move(node);
    }

    void uninitReverb() {
        if (!reverb) return;
        ma_node_uninit(&reverb->base, nullptr);
        reverb.reset();
    }

    static bool rolledOffHere(const VoiceParams& params) {
        // Linear is miniaudio's; its inverse model never reaches silence, so Inverse is ours.
        return params.spatial && params.rolloff == Rolloff::Inverse;
    }

    float earDistance(const glm::vec3& position) const {
        const ma_vec3f ear = ma_engine_listener_get_position(&engine, 0);
        return glm::length(position - glm::vec3(ear.x, ear.y, ear.z));
    }

    float ownGain(const VoiceParams& params) const {
        float gain = params.volume * Acoustics::occludedGain(params.occlusion);
        if (rolledOffHere(params)) gain *= inverseRolloffGain(params, earDistance(params.position));
        return gain;
    }

    void applyGain(Voice& voice) const { ma_sound_set_volume(&voice.sound, ownGain(voice.params)); }

    void hear(const std::optional<Listener>& ear, float volume) {
        ma_engine_set_volume(&engine, volume);
        ma_engine_listener_set_enabled(&engine, 0, ear ? MA_TRUE : MA_FALSE);
        if (!ear) return;
        ma_engine_listener_set_position(&engine, 0, ear->position.x, ear->position.y, ear->position.z);
        ma_engine_listener_set_direction(&engine, 0, ear->forward.x, ear->forward.y, ear->forward.z);
        ma_engine_listener_set_world_up(&engine, 0, ear->up.x, ear->up.y, ear->up.z);
        // Every voice, the ones nothing updates included: a one-shot fades as the ear walks off.
        for (auto& entry : voices) {
            if (rolledOffHere(entry.second->params)) applyGain(*entry.second);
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
            // miniaudio's linear curve, as the mixer runs it.
            const float full = params.minDistance;
            const float span = params.maxDistance - full;
            gain *= 1.0f - std::clamp((earDistance(params.position) - full) / span, 0.0f, 1.0f);
        }
        return std::isfinite(gain) ? gain : 0.0f;
    }

    static bool holdsAPlace(const Voice& voice) {
        return voice.state != Voice::State::Stopping && ma_sound_at_end(&voice.sound) == MA_FALSE;
    }

    size_t liveVoices() const {
        size_t live = 0;
        for (const auto& [id, voice] : voices) live += holdsAPlace(*voice) ? 1 : 0;
        return live;
    }

    VoiceId yieldingVoice(const VoiceParams& params) const {
        const float loudness = heardGain(params);
        VoiceId weakest = 0;
        int weakestRank = 0;
        float weakestGain = 0.0f;
        // The order Device::play documents.
        for (const auto& [id, voice] : voices) {
            if (voice->state != Voice::State::Playing || !holdsAPlace(*voice)) continue;
            const int   rank = voice->params.priority;
            const float gain = heardGain(voice->params);
            if (rank > params.priority || (rank == params.priority && !(gain < loudness))) continue;
            const bool better = weakest == 0 || rank < weakestRank
                || (rank == weakestRank && (gain < weakestGain || (gain == weakestGain && id < weakest)));
            if (!better) continue;
            weakest     = id;
            weakestRank = rank;
            weakestGain = gain;
        }
        return weakest;
    }

    void apply(Voice& voice, const VoiceParams& params) {
        voice.params = params;
        applyGain(voice);

        ma_sound_set_pitch(&voice.sound, params.pitch);
        ma_sound_set_looping(&voice.sound, params.loop ? MA_TRUE : MA_FALSE);

        // Retuned only as it drifts: a retune per frame for a sound that barely moved is waste.
        const float occlusion = params.occlusion;
        const float cutoff    = occlusion > 0.0f ? Acoustics::occludedCutoff(occlusion) : openCutoff();
        if (std::abs(cutoff - voice.cutoff) > voice.cutoff * CUTOFF_STEP) {
            const ma_lpf_config tuned = ma_lpf_config_init(
                ma_format_f32,
                ma_engine_get_channels(&engine),
                ma_engine_get_sample_rate(&engine),
                cutoff,
                LOWPASS_ORDER
            );
            if (ma_lpf_node_reinit(&tuned, &voice.lowpass) == MA_SUCCESS) voice.cutoff = cutoff;
        }
        const bool ringing = params.reverb && reverb != nullptr;
        if (ringing != voice.ringing) {
            ma_node* to = ringing ? &reverb->base : ma_engine_get_endpoint(&engine);
            if (ma_node_attach_output_bus(&voice.lowpass, 0, to, 0) == MA_SUCCESS) {
                voice.ringing = ringing;
            }
        }

        ma_sound_set_spatialization_enabled(&voice.sound, params.spatial ? MA_TRUE : MA_FALSE);
        if (!params.spatial) return;

        ma_sound_set_position(&voice.sound, params.position.x, params.position.y, params.position.z);
        // Our curve rides a flat linear one: miniaudio's model `none` drops the panning and volume too.
        ma_sound_set_rolloff(&voice.sound, rolledOffHere(params) ? 0.0f : 1.0f);
        ma_sound_set_min_distance(&voice.sound, params.minDistance);
        ma_sound_set_max_distance(&voice.sound, params.maxDistance);
    }

    static void pauseSound(Voice& voice, Voice::State state) {
        voice.state = state;
        ma_sound_stop_with_fade_in_milliseconds(&voice.sound, STOP_FADE_MS);
    }

    static void resumeSound(Voice& voice) {
        voice.state = Voice::State::Playing;
        // ma_sound_start rewinds a sound at its end: a one-shot that ran out inside the pause's ramp would play again from the start.
        if (ma_sound_at_end(&voice.sound) == MA_TRUE) return;

        // The ramped pause leaves two things silencing it: a stop time, and a fader on its way to zero.
        ma_sound_set_stop_time_in_pcm_frames(&voice.sound, ~static_cast<ma_uint64>(0));
        // Not from 0: a resume inside the pause's ramp, or before the mixer ran, would jump to it.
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
        // No device of miniaudio's: render() pulls the mixer, or a device of ours (pullMix).
        config.pLog       = hasLog ? &log : nullptr;
        config.noDevice   = MA_TRUE;
        config.sampleRate = sampleRate;
        config.channels   = channels;
        // One ear, listener 0; an unused one still costs a spatializer pass.
        config.listenerCount = 1;
        if (ma_engine_init(&config, &engine) != MA_SUCCESS) return false;
        initReverb();
        return true;
    }

    static std::unique_ptr<Backend> make(ma_uint32 sampleRate, ma_uint32 channels, const Device& owner) {
        auto backend = std::make_unique<Backend>();
        // The log bridge first, to catch the mixer and the backend coming up.
        backend->initLog();
        if (!backend->initEngine(sampleRate, channels)) {
            backend->uninitLog();
            return nullptr;
        }
        // An ear, a gain and a room set while there was no mixer are the ones it opens with.
        backend->hear(owner.m_ear, owner.m_masterVolume);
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
        // No backends named: the first of miniaudio's order that answers.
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
        // No automatic rerouting: WASAPI's restarts the device from miniaudio's thread and would race the opener, which replaces a lost device instead.
        config.wasapi.noAutoStreamRouting = MA_TRUE;
        return ma_device_init(context.get(), &config, device.get()) == MA_SUCCESS;
    }

    Attempt openDevice(bool retry) {
        retrying.store(retry, std::memory_order_relaxed);
        // A device still there, lost, is stopped first: uninit alone waits on a data loop that nothing wakes.
        ma_device_stop(device.get());
        ma_device_uninit(device.get());
        // The backend comes up afresh each attempt, walking miniaudio's order again: a server that comes back may not be the backend that answered before, and a backend from before a loss may hold a connection to a server gone.
        releaseContext();
        Attempt attempt;
        // Listed first: miniaudio's PulseAudio open with no sink leaks its connection to the server at every attempt. Listed, not looked up: its look-up of the default sink (ma_context_get_device_info) crashes when there is none.
        const bool opened  = initContext() && listsOutput(attempt.noOutput) && initDevice();
        const bool started = opened && ma_device_start(device.get()) == MA_SUCCESS;
        if (opened && !started) ma_device_uninit(device.get());
        // Let go on the thread that brought it up: on Windows the backend enters COM on that thread and leaves it on the one that lets it go.
        if (!started) releaseContext();
        retrying.store(false, std::memory_order_relaxed);
        if (started) attempt.started = pulls.load(std::memory_order_relaxed);
        return attempt;
    }

    void startOpening(Clock::time_point now) {
        output = Output::Waiting;
        if (now < openAt) return;
        openAt   = now + REOPEN_INTERVAL;
        unpulled = Clock::duration::zero();
        try {
            opening = std::async(std::launch::async, &Backend::openDevice, this, lastFailed);
            output  = Output::Opening;
        } catch (const std::system_error& error) {
            const std::string why = "no thread starts to open one (" + std::string(error.what()) + "); ";
            declareNoDevice((why + TRIED_AGAIN).c_str());
        }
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
            // A sound's own clock moves only as the mix reads it: one still at 0 no mix has reached.
            const bool unheard = voice.state == Voice::State::Playing && !voice.params.loop
                && ma_sound_get_time_in_pcm_frames(&voice.sound) == 0;
            if (!unheard) {
                ++it;
                continue;
            }
            release(*it->second);
            it = voices.erase(it);
        }
    }

    void tend(Clock::time_point now) {
        const Clock::duration frame = std::min<Clock::duration>(now - tendedAt, LONGEST_FRAME);
        tendedAt = now;

        if (output == Output::Waiting) {
            startOpening(now);
            return;
        }
        if (output == Output::Opening) {
            if (opening.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                unpulled += frame;
                if (unpulled >= UNPULLED_LIMIT && !saidNoDevice) {
                    declareNoDevice(UNANSWERED);
                }
                return;
            }
            const Attempt attempt = opening.get();
            if (!attempt.noOutput.empty()) sayOfAttempt(lastFailed, "", attempt.noOutput);
            lastFailed = !attempt.started;
            if (!attempt.started) {
                declareNoDevice(TRIED_AGAIN);
                startOpening(now);
                return;
            }
            output   = Output::Started;
            pulled   = *attempt.started;
            unpulled = Clock::duration::zero();
            return;
        }

        // A device plays once it pulls after its start returns, as a start may fill the stream first (PulseAudio's does).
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

        // Lost when it stops by itself (unplugged, driver reset: only the opener and close() stop one), or goes UNPULLED_LIMIT without pulling the mix, as PulseAudio leaves it started when its server or its sink goes.
        const bool stopped = ma_device_get_state(device.get()) == ma_device_state_stopped;
        if (!stopped && unpulled < UNPULLED_LIMIT) return;
        if (output == Output::Playing) {
            LOG_WARNING("The audio device was lost (unplugged?) - opening the default device again");
            // Before another opens, which would play the one-shots no mix reached late, all at once.
            letGoUnheard();
        } else {
            declareNoDevice(TRIED_AGAIN);
        }
        startOpening(now);
    }

    void end() {
        // What can wait on the audio server goes first: the open in flight, then the device.
        if (opening.valid()) opening.wait();
        if (device) {
            // Stopped first, as openDevice stops a lost one.
            ma_device_stop(device.get());
            ma_device_uninit(device.get());
        }
        ma_engine_uninit(&engine);
        releaseContext();
    }
};

Device::Device()  = default;
Device::~Device() { close(); }

bool Device::open() {
    if (m_backend) {
        // Open already: a device's mixer is the one asked for; one with no device is not.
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
        // Open already: the same offline mixer is the one asked for; any other would mix into a buffer of another shape.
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

    // Cut, not ramped: the graph goes now. Before the device stops, which may wait on its server: the graph lets go of a node only between its reads, and nothing let go of below holds a clip.
    for (auto& entry : m_backend->voices) Backend::release(*entry.second);
    m_backend->voices.clear();
    // After the voices that feed it.
    m_backend->uninitReverb();

    // The rest on a thread of its own, waited out for CLOSE_LIMIT: past it, that thread holds a device stuck in its server, and ends it if the server answers.
    std::shared_ptr<Backend> ending = std::move(m_backend);
    std::promise<void> ended;
    std::future<void> done = ended.get_future();
    try {
        std::thread([ending, ended = std::move(ended)]() mutable {
            ending->end();
            ended.set_value();
        }).detach();
    } catch (const std::system_error&) {
        // No thread to end it on: the caller waits it out.
        ending->end();
    }
    if (done.wait_for(CLOSE_LIMIT) == std::future_status::ready) {
        // Last: what ended logs as it winds down.
        ending->uninitLog();
    } else {
        // Its lines would reach the log after close() returns, maybe as the program ends: the bridge goes first, once a line in it is written, as miniaudio calls it under the log's lock.
        if (ending->hasLog) {
            ma_log_unregister_callback(&ending->log, ma_log_callback_init(forwardBackendLog, nullptr));
        }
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
    // A device's own thread pulls its mixer: a second reader would race it.
    if (!VKM_GUARD(m_backend->device == nullptr, "render() on a mixer a device pulls")) return 0;

    ma_uint64 read = 0;
    if (ma_engine_read_pcm_frames(&m_backend->engine, frames, frameCount, &read) != MA_SUCCESS) {
        return 0;
    }
    return read;
}

VoiceId Device::play(const Clip& clip, const VoiceParams& params) {
    if (!m_backend || clip.sampleCount() == 0) return 0;

    if (m_backend->voices.size() >= MAX_KEPT_VOICES) {
        if (!m_backend->keptCapSpent) {
            m_backend->keptCapSpent = true;
            LOG_WARNING(
                "Audio mixer has %zu voices kept, the most it may; a new sound is refused until some "
                "end",
                MAX_KEPT_VOICES
            );
        }
        return 0;
    }
    m_backend->keptCapSpent = false;

    // Nothing mixes while no device plays: a one-shot would wait to burst out with every other one when a device does, long after its moment. A loop waits, and plays then, as does a one-shot asked for as the first device opens, until none is said to be coming.
    if (!params.loop && m_backend->heardLate()) return 0;

    const VoiceParams heard = sanitized(params);

    // Counted only once the map holds MAX_ACTIVE_VOICES: ramping voices are in it a few milliseconds more.
    VoiceId yielding = 0;
    if (m_backend->voices.size() >= MAX_ACTIVE_VOICES && m_backend->liveVoices() >= MAX_ACTIVE_VOICES) {
        if (!m_backend->budgetSpent) {
            m_backend->budgetSpent = true;
            LOG_WARNING(
                "Audio voice budget of %zu reached; the least important, quietest sounds make room "
                "from now on. A caller starting a sound every frame is the usual cause.",
                MAX_ACTIVE_VOICES
            );
        }
        yielding = m_backend->yieldingVoice(heard);
        if (yielding == 0) return 0;
    } else {
        m_backend->budgetSpent = false;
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
        LOG_WARNING("A sound's low-pass could not be made; it does not play");
        ma_sound_uninit(&voice->sound);
        ma_data_source_uninit(&voice->reader.base);
        return 0;
    }

    // Linear: the only model where minDistance and maxDistance mean what they say; apply flattens it under a curve of ours. No Doppler: nothing tracks velocity.
    ma_sound_set_attenuation_model(&voice->sound, ma_attenuation_model_linear);
    ma_sound_set_doppler_factor(&voice->sound, 0.0f);

    const VoiceId id = m_nextVoice++;
    Backend::Voice& stored = *(m_backend->voices[id] = std::move(voice));

    m_backend->apply(stored, heard);
    const ma_result startResult = ma_sound_start(&stored.sound);
    if (startResult != MA_SUCCESS) {
        LOG_WARNING("A sound could not be started: %s", ma_result_description(startResult));
        stopVoice(id);
        return 0;
    }
    // Only once the new sound plays: one that fails to start leaves the mix as it was.
    if (yielding != 0) stopVoice(yielding);
    return id;
}

void Device::updateVoice(VoiceId voice, const VoiceParams& params) {
    if (!m_backend) return;
    if (Backend::Voice* v = m_backend->find(voice)) m_backend->apply(*v, sanitized(params));
}

bool Device::isVoiceActive(VoiceId voice) const {
    if (!m_backend) return false;
    const Backend::Voice* v = m_backend->find(voice);
    // Not ma_sound_is_playing: a held voice is a stopped node but has not finished.
    return v != nullptr && ma_sound_at_end(&v->sound) == MA_FALSE;
}

void Device::pauseVoice(VoiceId voice) {
    if (!m_backend) return;
    Backend::Voice* v = m_backend->find(voice);
    if (v == nullptr) return;

    // The hold may change hands, but the ramp is not repeated: that would restart the fade.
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
    return cursor;
}

void Device::seekVoice(VoiceId voice, float seconds) {
    if (!m_backend) return;
    Backend::Voice* v = m_backend->find(voice);
    if (v == nullptr) return;

    // Clamped: miniaudio refuses an out-of-range seek yet still moves the sound's clock. Before the cast, as a time past what a ma_uint64 counts converts to nothing defined.
    const double end   = static_cast<double>(v->reader.frames);
    const double frame = std::isfinite(seconds) ? static_cast<double>(seconds) * v->reader.rate : 0.0;
    ma_sound_seek_to_pcm_frame(&v->sound, static_cast<ma_uint64>(std::clamp(frame, 0.0, end)));
}

void Device::stopVoice(VoiceId voice) {
    if (!m_backend) return;

    auto it = m_backend->voices.find(voice);
    if (it == m_backend->voices.end()) return;

    Backend::Voice& stopping = *it->second;
    // Already on its way out; asking again would restart the fade.
    if (stopping.state == Backend::Voice::State::Stopping) return;

    // Not released here: the mixer needs the sound until the ramp ends; update() frees it.
    stopping.state = Backend::Voice::State::Stopping;
    ma_sound_stop_with_fade_in_milliseconds(&stopping.sound, STOP_FADE_MS);
}

void Device::update() {
    if (!m_backend) return;

    if (m_backend->device) m_backend->tend(Clock::now());
    const bool heard = isPlaying();
    for (auto it = m_backend->voices.begin(); it != m_backend->voices.end(); ) {
        // Finished: the clip ran out, or a ramped stop ended; one still ramping is finished at once while the mix is not heard, as its ramp runs on the mix's clock. A held voice also has a stopped node; its state tells them apart.
        const Backend::Voice& voice = *it->second;
        const ma_sound& sound = voice.sound;
        const bool finished = ma_sound_at_end(&sound) == MA_TRUE
            || (ma_sound_is_playing(&sound) == MA_FALSE && !voice.isPaused())
            || (voice.state == Backend::Voice::State::Stopping && !heard);
        if (!finished) {
            ++it;
            continue;
        }
        Backend::release(*it->second);
        it = m_backend->voices.erase(it);
    }
}

void Device::stopAllVoices() {
    if (!m_backend) return;
    ma_node* output = ma_engine_get_endpoint(&m_backend->engine);
    for (const auto& entry : m_backend->voices) {
        stopVoice(entry.first);
        // The ramp goes straight out: through the room, it would ring there again once the tail is gone.
        Backend::Voice& voice = *entry.second;
        if (voice.ringing && ma_node_attach_output_bus(&voice.lowpass, 0, output, 0) == MA_SUCCESS) {
            voice.ringing = false;
        }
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

void Device::listen(const std::optional<Listener>& ear, float volume) {
    m_ear          = ear;
    m_masterVolume = nonNegative(volume);
    if (m_backend) m_backend->hear(m_ear, m_masterVolume);
}

bool Device::isOutOfEarshot(const VoiceParams& params) const {
    if (!m_ear) return false;
    const VoiceParams heard = sanitized(params);
    const bool within = glm::distance(heard.position, m_ear->position) <= heard.maxDistance;
    return heard.spatial && fades(heard) && !within;
}

void Device::setRoomReverb(float decaySeconds, float wet) {
    m_roomDecay = decaySeconds;
    m_roomWet   = wet;
    if (m_backend) m_backend->ring(m_roomDecay, m_roomWet);
}

} // namespace Vkm::Audio
