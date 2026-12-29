#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>

#include <glm/glm.hpp>

#include "vkm_audio/clip.h"

namespace Vkm::Audio {

/**
 * @brief Identifies one playing sound.
 *
 * 0 means no voice, and an id is never used again.
 */
using VoiceId = uint64_t;

/**
 * @brief Names a group of voices whose gain is set together (Device::setBusGain), such as a game's music.
 *
 * A voice that names none is on bus 0.
 */
using BusId = uint32_t;

inline constexpr size_t DEFAULT_VOICE_LIMIT = 128;  ///< The voice limit until the caller sets one (Device::setVoiceLimit).

inline constexpr std::chrono::seconds REOPEN_INTERVAL{2};  ///< The least time between the starts of two attempts to open a device.

inline constexpr std::chrono::seconds UNPULLED_LIMIT{3};  ///< How long a started device may go without pulling the mix, or an attempt without an answer. PulseAudio may leave 2 s between pulls as a stream starts.

inline constexpr std::chrono::seconds CLOSE_LIMIT{2};  ///< The longest close() waits for a device whose audio server has stopped answering.

inline constexpr float SHORTEST_DECAY = 0.2f;   ///< In seconds, the shortest reverb that Device::setRoomReverb() gives. The reverb's all-passes alone take 0.13 s, so they would decide how long a much shorter one lasts.
inline constexpr float LONGEST_DECAY  = 10.0f;  ///< In seconds, the longest.

/// How a spatial voice gets quieter between its near and far distances.
enum class Rolloff : uint8_t {
    Linear,   ///< In a straight line from full volume to silence.
    Inverse,  ///< As 1/distance, bent so that it reaches silence at the far distance. A near distance below a centimeter counts as a centimeter, or as the far distance if that is less.
    Count
};

/**
 * @brief What the mixer needs to know about one voice.
 *
 * The device copies it.
 */
struct VoiceParams {
    static constexpr float MIN_PITCH = 0.01f;  ///< The slowest that a voice plays.
    static constexpr float MAX_PITCH = 16.0f;  ///< The fastest, which is four octaves up.

    float     volume      = 1.0f;   ///< Linear gain, multiplied with its bus's gain and the master gain. A negative or non-finite one is silence.
    BusId     bus         = 0;      ///< The bus whose gain (Device::setBusGain) the voice plays under.
    float     pitch       = 1.0f;   ///< The playback speed, where 2 is an octave up. Held to MIN_PITCH..MAX_PITCH, and NaN counts as MIN_PITCH.
    bool      loop        = false;  ///< Whether the voice starts again at its end, without a gap, until it is stopped. A change counts until the last frame is played.
    bool      spatial     = true;   ///< Whether the voice has a place in the world. If not, the ear's place does not change how it sounds.
    glm::vec3 position    = {0.0f, 0.0f, 0.0f};  ///< In meters. A voice that gets quieter with distance is silent when its place is not finite.
    float     minDistance = 1.0f;   ///< In meters, up to which the voice has its full gain. A negative or non-finite one counts as 0.
    float     maxDistance = 50.0f;  ///< In meters, from which the voice is silent. If it is not above minDistance, the voice keeps its full gain at any distance. A negative or non-finite one counts as 0.
    Rolloff   rolloff     = Rolloff::Linear;  ///< How the gain falls between the two distances.
    int       priority    = 0;      ///< The voice's rank when the mixer is full (Device::play).
    float     occlusion   = 0.0f;   ///< How much of the sound the world stops on its way to the ear, held to 0..1, which makes it quieter and duller. A non-finite one counts as 0.
    bool      reverb      = false;  ///< Whether the voice also sounds in the room's reverb (Device::setRoomReverb).
};

/// Where the one ear is and which way it faces, in the world. While one of its values is not finite, a spatial voice is silent or has no side.
struct Listener {
    glm::vec3 position = {0.0f, 0.0f, 0.0f};   ///< In meters.
    glm::vec3 forward  = {0.0f, 0.0f, -1.0f};
    glm::vec3 up       = {0.0f, 1.0f, 0.0f};
};

/**
 * @brief The playback device and the mixer.
 *
 * A voice shares ownership of its clip's samples, so the clip may be freed while it plays. Only the main thread may call a Device, render() included. ThreadSanitizer reports a few races inside miniaudio, which docs/how-it-works.md names.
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
         * @brief Open the mixer, and start to open the default playback device on another thread.
         *
         * It waits on no audio server. The mix runs at 48 kHz in stereo, and a device converts that to its own format. When a device is lost, or none is found, update() tries again (docs/how-it-works.md, "No device is a normal state").
         *
         * @return True when the mixer opened, or when one with a device is already open. False when a mixer with no device is open (asserted), or when the mixer could not be made.
         */
        bool open();

        /**
         * @brief Open the mixer with no device, for render() to pull.
         *
         * @param sampleRate The rate of the mix, and so of the caller's buffer.
         * @param channels The number of output channels, 1..254. Panning needs at least 2.
         * @return True when the mixer opened, or when an offline one of this rate and channel count is already open. False when another mixer is open (asserted), or when the mixer could not be made.
         */
        bool openOffline(uint32_t sampleRate, uint32_t channels);

        /**
         * @brief Stop every voice and close the mixer.
         *
         * On a closed one this does nothing.
         *
         * It waits for the device to end, at most for CLOSE_LIMIT. It then logs this and lets go of the device, which ends when its server answers, or with the program.
         */
        void close();

        /**
         * @brief Whether the mix is heard, as the last update() saw it.
         *
         * @return True while a device pulls the mix, or when the mixer was opened with no device. False while a device is being opened, after one was lost until another plays, when none was found, and when no mixer is open.
         */
        bool isPlaying() const;

        /**
         * @brief Mix the next frames into @p frames.
         *
         * Only for a mixer from openOffline() (asserted).
         *
         * @param frames Interleaved, with room for frameCount times the channel count given to openOffline(). May be null only when frameCount is zero (asserted).
         * @param frameCount How many frames to mix.
         * @return How many frames were written.
         */
        uint64_t render(float* frames, uint64_t frameCount);

        /**
         * @brief Start to play @p clip, and return the voice that plays it.
         *
         * When as many voices play or are paused as setVoiceLimit() allows, a playing voice with a lower priority must give way, or one with the same priority that is heard quieter, its bus's gain included. Of those, the one with the lowest priority does, then the quietest, then the oldest. A paused voice never gives way.
         *
         * A voice that plays once ends when it gives way. A looping one waits, silent, and plays on from where it was once a place is free or it ranks above a playing voice (update).
         *
         * @param clip The clip to play. One without samples gives no voice.
         * @param params The voice's parameters as it starts.
         * @return The new voice, or 0 when the mixer is closed, when no voice gives way to a sound that plays once, or when the sound could not be created. A loop that no voice gives way to waits from its start. A sound that does not loop is also refused after a device was lost, or the library has said that no device plays, until one does. One asked for while the first device opens waits for it.
         */
        VoiceId play(const Clip& clip, const VoiceParams& params);

        /**
         * @brief Set how many voices may play or be paused at once.
         *
         * Past that many, the weakest sounds give way, in the order that play() says.
         *
         * A higher limit keeps more sounds at once, and each costs mixing time. How many a game needs is the caller's choice. Until it sets one, the limit is DEFAULT_VOICE_LIMIT. A voice that fades out after a stop is not counted, nor one that waits.
         *
         * @param voices The new limit. Below the voices that are live, the weakest that play give way, down to it. A paused voice stays.
         */
        void setVoiceLimit(size_t voices);

        /**
         * @brief Give the mixer new parameters for a voice.
         *
         * @param voice  An unknown or finished one is ignored.
         * @param params Everything the voice plays with from now on, with the same clip.
         */
        void updateVoice(VoiceId voice, const VoiceParams& params);

        /**
         * @brief Whether @p voice still has audio left to play.
         *
         * @param voice The voice asked about.
         * @return True for a paused voice too, for a waiting one, and for a looping one until it is stopped. False for an unknown one.
         */
        bool isVoiceActive(VoiceId voice) const;

        /**
         * @brief Pause @p voice where it is, fading it out for a few milliseconds.
         *
         * One that no mix has reached yet is not heard until it is resumed.
         *
         * If pauseAllVoices() already paused the voice, the pause now belongs to this call, and resumeAllVoices() leaves it paused.
         *
         * @param voice The voice to pause. An unknown one is ignored.
         */
        void pauseVoice(VoiceId voice);

        /**
         * @brief Let @p voice play on from where it was paused, by pauseVoice() or pauseAllVoices(), fading in again.
         *
         * A voice that reached its end while the pause faded it out stays ended.
         *
         * @param voice One that is not paused, or is unknown, is ignored.
         */
        void resumeVoice(VoiceId voice);

        /**
         * @brief Whether @p voice is paused.
         *
         * @param voice The voice asked about.
         * @return False for an unknown one.
         */
        bool isVoicePaused(VoiceId voice) const;

        /**
         * @brief How far @p voice has played into its clip.
         *
         * Do not keep a copy: the mixer moves the position between frames.
         *
         * @param voice An unknown or stopped one answers 0. One that reached its end answers its length, until update() frees it.
         * @return Seconds from the clip's start, always below the clip's length for a looping voice. A seek counts at once, before the mixer has applied it.
         */
        float voiceCursor(VoiceId voice) const;

        /**
         * @brief Move @p voice to @p seconds into its clip, before the mixer's next read.
         *
         * A seek to the end finishes the voice, or starts it again when it loops.
         *
         * @param voice The voice to move. An unknown one is ignored.
         * @param seconds From the clip's start, held to the clip's length. A negative or non-finite one counts as 0.
         */
        void seekVoice(VoiceId voice, float seconds);

        /**
         * @brief Fade @p voice out for a few milliseconds and let it go, also when it is paused.
         *
         * The id counts as gone at once, and update() frees the voice later.
         *
         * @param voice The voice to stop. An unknown one is ignored.
         */
        void stopVoice(VoiceId voice);

        /**
         * @brief Do the mixer's work of one frame.
         *
         * Call it once a frame. It waits on nothing.
         *
         * It frees every voice that has ended, so a caller of play() may ignore the id. While the mix is not heard (isPlaying), a stopped voice is freed at once.
         *
         * It gives the waiting voices their places back, the strongest first: a free one, or that of the weakest playing voice when the waiting one ranks above it, which then gives way in turn.
         *
         * It also opens a device, and notices when one starts to play or is lost. After a loss, and when it says that no device plays, it lets go of every playing voice that does not loop and that no mix has reached (docs/how-it-works.md, "No device is a normal state").
         */
        void update();

        /**
         * @brief Stop every voice, each as stopVoice() would, and end the room's reverb with them.
         */
        void stopAllVoices();

        /**
         * @brief Pause every voice that is playing now.
         *
         * One that is started afterwards plays.
         */
        void pauseAllVoices();

        /**
         * @brief Resume every voice that pauseAllVoices() still holds paused, each as resumeVoice() would.
         */
        void resumeAllVoices();

        /**
         * @brief How many voices the mixer keeps now.
         *
         * @return With those that are paused, waiting or fading out.
         */
        size_t voiceCount() const;

        /**
         * @brief Place the ear, or say that there is none.
         *
         * Call it each frame that the ear moves.
         *
         * Until the first call, the ear is at the origin and looks down -Z. If no mixer is open, the next one opens with this ear.
         *
         * @param ear Nothing when nobody listens. Spatial voices are then silent, and the others play on.
         */
        void listen(const std::optional<Listener>& ear);

        /**
         * @brief Set the master gain, which is over every voice and the room's reverb.
         *
         * Until the first call it is 1. If no mixer is open, the next one opens with it.
         *
         * @param gain Linear. A negative or non-finite one silences the mix.
         */
        void setMasterGain(float gain);

        /**
         * @brief Set the gain of every voice on @p bus, multiplied with each one's own volume and the master gain.
         *
         * The voices that play follow it at once. Until the first call, a bus's gain is 1. If no mixer is open, the next one opens with it.
         *
         * @param bus  The bus, which is 0 for every voice that names none.
         * @param gain Linear. A negative or non-finite one silences the bus.
         */
        void setBusGain(BusId bus, float gain);

        /**
         * @brief Whether a voice with @p params would be silent because it is at its far distance from the ear, or past it.
         *
         * @param params The voice's parameters, read as the mixer reads them.
         * @return False when there is no ear, when the voice is not spatial, or when it keeps its gain at any distance (VoiceParams::maxDistance). Otherwise true for a place that is not finite.
         */
        bool isOutOfEarshot(const VoiceParams& params) const;

        /**
         * @brief Set the reverb of the space the ear is in, which sounds on the voices that ask for it.
         *
         * It takes effect on the mixer's next block. Until the first call there is no reverb. If no mixer is open, the next one opens with it.
         *
         * @param decaySeconds How long the reverb takes to fall by 60 dB, held to SHORTEST_DECAY..LONGEST_DECAY. A non-finite one counts as the shortest.
         * @param wet          The reverb's level beside the dry sound. One that is not above 0, or not finite, turns it off.
         */
        void setRoomReverb(float decaySeconds, float wet);

    public:
        /// Whether a mixer is open, with or without a device that plays it (isPlaying).
        bool isOpen() const noexcept { return m_backend != nullptr; }

        /**
         * @brief The linear master gain, as setMasterGain() took it.
         *
         * @return 1 until setMasterGain() sets another. One that is negative or not finite reads as 0.
         */
        float masterGain() const noexcept { return m_masterGain; }

    private:
        /**
         * @brief The mixer, its device and its voices.
         *
         * Held by pointer, so that this header does not need miniaudio's.
         */
        struct Backend;

        /// The gain of each bus that setBusGain() has set.
        using BusGains = std::unordered_map<BusId, float>;

    private:
        std::shared_ptr<Backend> m_backend;                  ///< Shared with the device's thread, which may outlive close().
        std::optional<Listener>  m_ear        = Listener{};  ///< For a mixer that opens later too.
        float                    m_masterGain = 1.0f;        ///< For a mixer that opens later too.
        float                    m_roomDecay  = 1.0f;        ///< For a mixer that opens later too.
        float                    m_roomWet    = 0.0f;
        size_t                   m_voiceLimit = DEFAULT_VOICE_LIMIT;
        BusGains                 m_busGains;                 ///< For a mixer that opens later too.
        VoiceId                  m_nextVoice  = 1;           ///< It outlives the mixer, so an id from before a close never names a later voice.
};

} // namespace Vkm::Audio
