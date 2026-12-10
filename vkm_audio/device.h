#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include <glm/glm.hpp>

#include "vkm_audio/clip.h"

namespace Vkm::Audio {

/// Identifies one playing sound; 0 is no voice, and an id is never reused.
using VoiceId = uint64_t;

inline constexpr size_t MAX_ACTIVE_VOICES = 128;  ///< The most live voices at once, playing or paused. At it, play() makes room or refuses (Device::play).

inline constexpr size_t MAX_KEPT_VOICES = 2 * MAX_ACTIVE_VOICES;  ///< The most voices the mixer keeps, ramping out ones too, which leave as the mix runs, or at once while it is not heard (Device::isPlaying).

inline constexpr std::chrono::seconds REOPEN_INTERVAL{2};  ///< The least time between the starts of two attempts to open a device, a success's too, so a host with no output, or a device lost as it opens, is not tried again every frame.

inline constexpr std::chrono::seconds UNPULLED_LIMIT{3};  ///< How long a started device may go without pulling the mix before it counts as lost, or as never playing, and an attempt may go unanswered before no device is said to play: past the 2 s PulseAudio may leave between pulls as a stream starts. Counted in the caller's frames (Device::update).

inline constexpr std::chrono::seconds CLOSE_LIMIT{2};  ///< How long close() waits for the device to end: milliseconds, unless its audio server has stopped answering, when close() lets go of it.

/// How a positioned voice fades between its near and far distances.
enum class Rolloff : uint8_t {
    Linear,   ///< A straight line from full volume to silence.
    Inverse,  ///< As 1/distance, steep near and gentle far, bent to reach silence at the far distance; a near distance under a centimeter is taken as one.
    Count
};

/**
 * @brief Everything the mixer needs to know about one voice, handed to play() and updateVoice().
 *
 * A snapshot rather than a reference into the caller's state, which the device never reads.
 */
struct VoiceParams {
    static constexpr float MIN_PITCH = 0.01f;  ///< The slowest a voice plays.
    static constexpr float MAX_PITCH = 16.0f;  ///< The fastest, four octaves up.

    float     volume      = 1.0f;   ///< Linear gain for this voice, multiplied into the master. Negative and non-finite values are heard as silence, since one infinite gain would take the whole mix non-finite.
    float     pitch       = 1.0f;   ///< Playback speed, 2 an octave up: held to MIN_PITCH..MAX_PITCH, and a NaN heard as MIN_PITCH.
    bool      loop        = false;  ///< Plays again from the start at its end, until stopped.
    bool      spatial     = true;   ///< Positioned in the world; false is heard flat, as it is.
    glm::vec3 position    = {0.0f, 0.0f, 0.0f};  ///< Where in the world, in meters, when spatial; a place not finite is silent where the voice fades.
    float     minDistance = 1.0f;   ///< Meters within which the voice is heard at full gain; negative or non-finite is 0.
    float     maxDistance = 50.0f;  ///< Meters at which the fade ends; at or below minDistance, no fade. Negative or non-finite is 0.
    Rolloff   rolloff     = Rolloff::Linear;  ///< How the gain falls between the two.
    int       priority    = 0;      ///< Rank when the mixer is full; see Device::play.
    float     occlusion   = 0.0f;   ///< How much of the sound the world stops on its way to the ear, held to 0..1 and non-finite as 0: quieter and duller as it rises (docs/how-it-works.md, "The acoustics").
    bool      reverb      = false;  ///< Whether the voice rings in the room's reverb (Device::setRoomReverb).
};

/// Where the one ear is, and which way it faces.
struct Listener {
    glm::vec3 position = {0.0f, 0.0f, 0.0f};   ///< In the world, in meters.
    glm::vec3 forward  = {0.0f, 0.0f, -1.0f};  ///< The way the ear looks, in the world.
    glm::vec3 up       = {0.0f, 1.0f, 0.0f};   ///< The ear's up, in the world.
};

/**
 * @brief The playback device and the mixer, over miniaudio.
 *
 * A voice shares ownership of its clip's samples, so a clip its owner frees plays on to its end. Which thread may call it is the README's (Conventions); the races left are miniaudio's (docs/how-it-works.md).
 */
class Device {
    public:
        Device();
        ~Device();

        Device(const Device& other) = delete;
        Device& operator=(const Device& other) = delete;

        Device(Device && other) = delete;
        Device& operator=(Device && other) = delete;

    public:
        /**
         * @brief Open the mixer, and the default playback device for it off the caller's thread, so this waits on no audio server, nor does any later call but close().
         *
         * The mix runs at 48 kHz in stereo, which a device converts to its own. isPlaying() is true from the update() that sees the device pull; one lost, or none found, update() opens again the same way (docs/how-it-works.md, "No device is a normal state"). miniaudio's null backend is compiled out, as it would open with no audio hardware.
         *
         * @return True when the mixer opened, or one with a device is open; false when a mixer with no device is open (an assert where asserts run), or the mixer failed to initialize.
         */
        bool open();

        /**
         * @brief Open the mixer with no device, to be pumped by render().
         *
         * The same mix, output to the caller's buffer instead of hardware.
         *
         * @param sampleRate Mix rate; the caller's buffer is at this rate.
         * @param channels Output channel count, 1..254 as miniaudio mixes them (2 to hear panning at all).
         * @return True when the mixer initialized, or an offline one of this rate and channel count is open; false when another mixer is open (an assert where asserts run), or its mixer failed to initialize.
         */
        bool openOffline(uint32_t sampleRate, uint32_t channels);

        /**
         * @brief Stop every voice and shut the mixer down; idempotent.
         *
         * It waits CLOSE_LIMIT at most on the device: past it, its audio server has stopped answering, and close() says so and lets go of the device, which ends once the server answers, or with the program. Where no thread can start to end it, close() ends it itself, however long that takes.
         */
        void close();

        /**
         * @brief Whether the mix is heard, as of the last update(): a device plays it, or render() takes it from a mixer opened with none.
         *
         * False while no device plays it: as one opens, from a loss until another plays, and with none found.
         *
         * @return Whether what plays is heard.
         */
        bool isPlaying() const;

        /**
         * @brief Pull mixed frames from an offline mixer into @p frames.
         *
         * Only after openOffline(): a mixer a device pulls is refused (an assert where asserts run), as its own thread reads the same graph.
         *
         * @param frames Destination for interleaved 32-bit float samples; must hold frameCount * the channel count openOffline() was given, so none for some frames is refused (an assert where asserts run).
         * @param frameCount Frames to mix.
         * @return Frames actually written.
         */
        uint64_t render(float* frames, uint64_t frameCount);

        /**
         * @brief Start playing @p clip and return the voice driving it.
         *
         * At MAX_ACTIVE_VOICES a playing voice is stopped to make room: of the lowest priority below this one's, or of its own and quieter than it as heard; the quietest of those, then the oldest. A voice held by a pause is kept.
         *
         * @param clip Decoded clip to play; an empty one yields no voice.
         * @param params Initial gain, pitch, looping, position and priority.
         * @return The new voice, or 0 if the device is closed, MAX_KEPT_VOICES are kept, a one-shot is asked for while no device plays, one having been lost or none being said to come (a one-shot asked for as the first device opens waits for it), the sound could not be created, or no voice at the cap gives way to it.
         */
        VoiceId play(const Clip& clip, const VoiceParams& params);

        /**
         * @brief Push a voice's parameters to the mixer; an unknown or finished voice is ignored.
         *
         * @param voice  Voice to update.
         * @param params Everything a voice is played with from now on; its clip stays.
         */
        void updateVoice(VoiceId voice, const VoiceParams& params);

        /**
         * @brief Whether @p voice is still there with audio left to play.
         *
         * False once a one-shot reaches its end; a looping voice stays true until stopped. A paused voice answers true; see isVoicePaused.
         *
         * @param voice Voice asked about.
         * @return Whether it still has audio to play, held or not.
         */
        bool isVoiceActive(VoiceId voice) const;

        /**
         * @brief Hold @p voice at its cursor, silently, without ending it.
         *
         * Ramped like a stop, so the cursor moves a few milliseconds past the call. A voice pauseAllVoices() already holds changes hands, so resumeAllVoices() leaves it held.
         *
         * @param voice Voice to hold; unknown ids are ignored.
         */
        void pauseVoice(VoiceId voice);

        /**
         * @brief Let @p voice play on from where it was held, ramped back in.
         *
         * Releases a pauseAllVoices() hold as readily as a pauseVoice() one. A one-shot that ran out during the pause's ramp stays ended.
         *
         * @param voice Voice to let go; one not held, or unknown, is ignored.
         */
        void resumeVoice(VoiceId voice);

        /**
         * @brief Whether @p voice is being held by a pause rather than playing.
         *
         * @param voice Voice asked about.
         * @return Whether a pause is holding it; false for an unknown one.
         */
        bool isVoicePaused(VoiceId voice) const;

        /**
         * @brief How far into its clip @p voice has played, in seconds.
         *
         * The only copy of the cursor: the mixer moves it between frames, so a caller keeps no mirror, which would drop a scrub every frame or re-seek the mixer to a stale position.
         *
         * @param voice Voice to read; an unknown or stopped one answers 0, and one run to its end its length until update() frees it.
         * @return Seconds from the clip's start, counting a seek that has been asked for but not yet applied by the mixer.
         */
        float voiceCursor(VoiceId voice) const;

        /**
         * @brief Move @p voice's cursor to @p seconds into its clip.
         *
         * The mixer applies it before its next read. Clamped to the clip; seeking to the end finishes it.
         *
         * @param voice Voice to move; unknown ids are ignored.
         * @param seconds Position from the clip's start; negative and non-finite values land at 0.
         */
        void seekVoice(VoiceId voice, float seconds);

        /**
         * @brief Ramp @p voice to silence and let it go.
         *
         * The few-millisecond ramp avoids a click; the id answers as released at once, and update() frees it after. A paused voice stops being held.
         *
         * @param voice Voice to stop; unknown ids are ignored.
         */
        void stopVoice(VoiceId voice);

        /**
         * @brief The mixer's work on the caller's frame, called once a frame; it waits on nothing.
         *
         * Frees every voice that has played to its end, or been ramped out by stopVoice(), which makes play() safe for a caller that never keeps the id; one still ramping out is freed at once while the mix is not heard (isPlaying). It also runs the device's life: an open off the caller's thread started or taken, and a device seen to play or seen lost, when every playing one-shot no mix has reached is let go, its moment passed, before another device is opened (docs/how-it-works.md).
         */
        void update();

        /**
         * @brief Stop every voice, each ramped to silence as stopVoice() ramps one, and the room's tail with them.
         *
         * A voice holds its own samples, so the clips may be freed at once; update() frees the voices once their ramps end, or at once while the mix is not heard.
         */
        void stopAllVoices();

        /**
         * @brief Hold every voice that is sounding right now.
         *
         * A voice started afterwards plays.
         */
        void pauseAllVoices();

        /**
         * @brief Let every voice pauseAllVoices() is still holding play on, each as resumeVoice() would.
         *
         * A voice held by pauseVoice(), or stopped while held, stays as it is.
         */
        void resumeAllVoices();

        /**
         * @brief Number of voices the mixer keeps now.
         *
         * @return The voices kept, those ramping out or paused included.
         */
        size_t voiceCount() const;

        /**
         * @brief Place the ear, or say none listens, and set the mix's master volume: each frame the ear moves.
         *
         * With no ear, spatial voices go silent and flat ones play on. Set with no mixer open, both are what the next opens with; until it is called, the ear is at the origin, looking down -Z, and the gain 1.
         *
         * @param ear    Where the listener is; none when nothing listens.
         * @param volume Linear master gain; 0 and below, or non-finite, silence the mix.
         */
        void listen(const std::optional<Listener>& ear, float volume);

        /**
         * @brief Whether a positioned voice of @p params is past its far distance from the ear listen() placed, and so silent.
         *
         * @param params The voice's, read as the mixer reads them.
         * @return False with no ear, for a flat voice, and for one with no far distance; true for a fading one at a place not finite, which the mixer silences.
         */
        bool isOutOfEarshot(const VoiceParams& params) const;

        /**
         * @brief The reverberation of the space the ear is in, heard on voices that ask for it.
         *
         * One tank for every such voice: the ear is in one room at a time. Takes effect on the mixer's next block; set with no mixer open, it is what the next opens with. Until it is called, no room rings.
         *
         * @param decaySeconds How long its tail takes to fall by 60 dB, held to 0.2..10 s; one not finite is 0.2 s.
         * @param wet          Its level beside the dry sound; 0 or below, or not finite, turns it off.
         */
        void setRoomReverb(float decaySeconds, float wet);

    public:
        /// Whether a mixer is open, a device playing it or not (isPlaying).
        bool isOpen() const noexcept { return m_backend != nullptr; }

        /**
         * @brief The master gain the mix is running at, after listen()'s sanitizing.
         *
         * @return Linear master gain; 1 until something sets it otherwise.
         */
        float masterVolume() const noexcept { return m_masterVolume; }

    private:
        /// The mixer, its device and its voices: miniaudio's, held by pointer so its header stays out of this one.
        struct Backend;

    private:
        std::unique_ptr<Backend> m_backend;
        std::optional<Listener>  m_ear          = Listener{};  ///< The ear listen() placed, which an opening mixer takes too: at the origin until it does.
        float                    m_masterVolume = 1.0f;
        float                    m_roomDecay    = 1.0f;        ///< The room setRoomReverb set, which an opening mixer takes too: none rings until it does.
        float                    m_roomWet      = 0.0f;
        VoiceId                  m_nextVoice    = 1;           ///< Outlives the mixer, so an id from before a close names no later voice; nothing reaches the wrap.
};

} // namespace Vkm::Audio
