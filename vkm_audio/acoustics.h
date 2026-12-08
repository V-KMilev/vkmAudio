#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

#include <glm/glm.hpp>

namespace Vkm::Audio::Acoustics {

inline constexpr size_t OCCLUSION_RAYS = 5;  ///< Rays from the ear to a source, through what stands between: one at its middle and four around it - either side, above and below - so a doorway lets part of a sound through.

inline constexpr int ROOM_BOUNCES = 2;  ///< Bounces a room ray follows after its first strike: three legs, three of the caller's casts a ray, chosen by ear against what they cost.

inline constexpr float ROOM_REACH = 60.0f;  ///< How far a room ray looks before it calls itself out in the open, in meters.

inline constexpr size_t ROOM_WINDOW = 64;  ///< The room rays the estimate is taken over, one to each point of roomDirection's lattice: an even cover of the sphere, renewed every ROOM_WINDOW / ROOM_RAYS_PER_LISTEN listens, chosen by ear against the casts it costs.

inline constexpr float SOURCE_CLEARANCE = 0.1f;  ///< How far short of its target each occlusion ray stops, in meters, so a surface the source is pressed against does not block it.

/// What one surface strike tells a ray: where it struck and which way the surface faces.
struct Strike {
    float     distance = 0.0f;           ///< Along the ray, in meters.
    glm::vec3 point{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};  ///< Out of the surface, back along the ray.
};

/// One room ray's journey: how many of its legs struck something, how long they were, and the way it went.
struct RoomRay {
    int   strikes = 0;     ///< Legs that struck a surface, of 1 + ROOM_BOUNCES.
    float length  = 0.0f;  ///< The struck legs' summed length, in meters.

    std::array<glm::vec3, 2 + ROOM_BOUNCES> path{};  ///< Where it left the ear, then each strike: the first 1 + strikes.

    glm::vec3 escape{0.0f};  ///< The way its last leg went out into the open, striking nothing; zero when every leg struck.
};

/// The reverb a room asks for.
struct Reverb {
    float decaySeconds = 0.0f;  ///< To fall by 60 dB.
    float wet          = 0.0f;  ///< Linear level of the reverberation beside the dry sound.
};

/**
 * @brief The caller's ray cast, borrowed for one call: the nearest surface along a ray, as bool(origin, direction, maxDistance, Strike&) answers it.
 *
 * Made from any callable of that shape, which must outlive the call it is passed to; the body a sound sits in is the callable's to pass through.
 */
class Cast {
    public:
        template <typename Callable>
        Cast(const Callable& callable)
            : m_callable(&callable)
            , m_call([](
                const void* held,
                const glm::vec3& origin,
                const glm::vec3& direction,
                float maxDistance,
                Strike& strike
            ) {
                return static_cast<bool>(
                    (*static_cast<const Callable*>(held))(origin, direction, maxDistance, strike)
                );
            })
        {
            static_assert(
                !std::is_function_v<Callable>,
                "a Cast borrows a callable object: a function's address is no object's, so wrap it in a lambda"
            );
        }

        ~Cast() = default;

        Cast(const Cast& other) = default;
        Cast& operator=(const Cast& other) = default;

        Cast(Cast && other) = default;
        Cast& operator=(Cast && other) = default;

    public:
        /**
         * @brief The nearest surface along a ray, if one is within reach.
         *
         * @param origin      Where the ray starts.
         * @param direction   Which way it goes; unit length.
         * @param maxDistance How far it reaches, in meters.
         * @param strike      Filled when it answers true.
         * @return Whether anything was struck.
         */
        bool operator()(
            const glm::vec3& origin,
            const glm::vec3& direction,
            float maxDistance,
            Strike& strike
        ) const {
            return m_call(m_callable, origin, direction, maxDistance, strike);
        }

    private:
        const void* m_callable = nullptr;
        bool (*m_call)(
            const void* held,
            const glm::vec3& origin,
            const glm::vec3& direction,
            float maxDistance,
            Strike& strike
        ) = nullptr;
};

/// One ray from the ear toward a source, as castOcclusionRays cast it.
struct OcclusionRay {
    glm::vec3 target{0.0f};     ///< What it aimed at: the source's middle, or a point beside it.
    bool      cast    = false;  ///< False for a target nearer the ear than SOURCE_CLEARANCE, or not a finite distance from it, which no ray is cast to.
    bool      blocked = false;  ///< Whether something stopped it.
    Strike    strike;           ///< What stopped it, when something did.
};

/**
 * @brief Cast the rays from the ear to a source: one at its middle and one either side of it and above and below, across the line from the ear.
 *
 * A side target the sound cannot reach - inside the floor it sits on, or a wall beside it - is first pulled back halfway to what stops it, so a sound in plain view is not muffled by the surface it is on. Each ray then stops SOURCE_CLEARANCE short of its target, so a sound pressed against a surface is not blocked by that; a target nearer than that is not cast at all, nor one not a finite distance from the ear: one of them not finite, or too far apart for a float.
 *
 * @param cast   Asks the world.
 * @param ear    Where the listener is.
 * @param source Where the sound is.
 * @param radius How far either side the side rays aim.
 * @return The OCCLUSION_RAYS rays, the middle first.
 */
std::array<OcclusionRay, OCCLUSION_RAYS> castOcclusionRays(
    const Cast& cast,
    glm::vec3 ear,
    glm::vec3 source,
    float radius
);

/**
 * @brief The share of the rays from the ear to a source (castOcclusionRays) that something stops.
 *
 * @param cast   Asks the world.
 * @param ear    Where the listener is.
 * @param source Where the sound is.
 * @param radius How far either side the side rays aim.
 * @return 0 heard straight, 1 behind a wall.
 */
float blockedShare(const Cast& cast, glm::vec3 ear, glm::vec3 source, float radius);

/**
 * @brief The room the ear is in, measured as the ear moves, the reverb it asks for, and the occlusion a voice is heard through, each eased as it changes.
 *
 * A window of ROOM_WINDOW room rays from the ear, ROOM_RAYS_PER_LISTEN of them traced each listen and the oldest replaced, so the estimate follows the ear from room to room. The ear listens only while a sound the room shapes plays: at once when one starts after none or the room was forgotten, and otherwise at most LISTENS_A_SECOND times a second and once a frame; meanwhile the room last heard holds.
 */
class Ear {
    public:
        static constexpr size_t ROOM_RAYS_PER_LISTEN = 4;  ///< Traced each listen: the window renews every ROOM_WINDOW / ROOM_RAYS_PER_LISTEN listens.

        static constexpr float LISTENS_A_SECOND = 60.0f;  ///< The most listens a second while a shaped sound plays on, which the window and the easing are tuned for: a room changes no faster for a faster frame.

        static constexpr size_t OCCLUSION_VOICES_PER_LISTEN = 32;  ///< From this many voices playing, each has its occlusion asked again only every few listens, so at most this many are asked a listen on average (asksOcclusion).

    public:
        Ear();
        ~Ear() = default;

        Ear(const Ear& other) = default;
        Ear& operator=(const Ear& other) = default;

        Ear(Ear && other) = default;
        Ear& operator=(Ear && other) = default;

    public:
        /**
         * @brief Run one frame: listen if a listen is due, and ease the reverb toward the room.
         *
         * @tparam MakeCast A callable making the cast the rays ask (Cast's shape). Made only when the ear listens, so what the rays strike is gathered only then.
         * @param seconds   Since the last frame; one not finite, or negative, counts as none.
         * @param hearing   Whether a sound the room shapes plays or starts this frame; the first such frame after none listens at once.
         * @param position  Where the ear is; at a place not finite it does not listen: it keeps the room it last heard, and asks no voice its occlusion.
         * @param strength  A scale on the reverb's level; 0 or below, or not finite, turns reverb off.
         * @param makeCast  Makes the cast.
         */
        template <typename MakeCast>
        void update(
            float seconds,
            bool hearing,
            glm::vec3 position,
            float strength,
            const MakeCast& makeCast
        );

        /// Forget the room, so the next listen measures it afresh; the reverb fades out meanwhile.
        void forget();

        /**
         * @brief Whether the voice keyed @p key, of @p voices playing, has its occlusion asked again this frame.
         *
         * Only in a frame the ear listened, and from OCCLUSION_VOICES_PER_LISTEN voices on each in its turn, every few listens: the rays a voice asks are paced with the room's.
         *
         * @param key    The voice's own, steady from frame to frame, such as an entity's slot.
         * @param voices How many voices play.
         * @return Whether to cast its rays (blockedShare) this frame.
         */
        bool asksOcclusion(uint64_t key, size_t voices) const;

        /**
         * @brief The occlusion a voice is heard through this frame: @p heard moved toward what its rays last measured, by the frame update() last ran.
         *
         * Framerate-free, as the reverb's easing is, and landing on @p measured once close, so a sound eased out from behind a wall ends with its filter open.
         *
         * @param heard    What it was heard through last frame.
         * @param measured What blockedShare last said of it.
         * @return 0 heard straight, 1 behind a wall, as Device's VoiceParams::occlusion takes it.
         */
        float easeOcclusion(float heard, float measured) const;

    public:
        /// The reverb as heard this frame, for Device::setRoomReverb.
        const Reverb& reverb() const noexcept { return m_reverb; }

        /// The rays the room is measured over, at most ROOM_WINDOW, each from where the ear was then.
        const std::vector<RoomRay>& rays() const noexcept { return m_rays; }

    private:
        /**
         * @brief Take a frame of @p seconds, one not finite or negative as none, and advance the listening clock by it, counting a listen when one falls due.
         *
         * @param seconds  Since the last frame.
         * @param hearing  As update()'s.
         * @param position As update()'s: a frame at a place not finite is one not heard.
         * @return Whether a listen is due this frame.
         */
        bool advance(float seconds, bool hearing, glm::vec3 position);

        /// Trace this listen's room rays from @p position and measure the room again, its reverb scaled by @p strength.
        void listen(glm::vec3 position, float strength, const Cast& cast);

        /// Put @p ray in the window's next slot, the oldest once it is full.
        void keep(const RoomRay& ray);

        /// Move the reverb heard toward what the room last measured asks for, by @p seconds.
        void ease(float seconds);

    private:
        std::vector<RoomRay> m_rays;                 ///< The window, filled from its first slot.
        size_t               m_next        = 0;      ///< The slot the next ray goes in.
        float                m_sinceListen = 0.0f;   ///< Seconds toward the next listen: what a listen leaves over its period carries.
        bool                 m_hearing     = false;  ///< Whether a shaped sound played last frame.
        float                m_frame       = 0.0f;   ///< Seconds of the frame update() last ran, as it took them: what easeOcclusion moves a voice by.
        bool                 m_listened    = false;  ///< Whether that frame listened.
        uint64_t             m_listens     = 0;      ///< How many times the ear has listened: whose turn asksOcclusion asks.
        Reverb               m_measured;             ///< What the room last measured asks for.
        Reverb               m_reverb;               ///< As heard, easing toward m_measured.
};

template <typename MakeCast>
void Ear::update(float seconds, bool hearing, glm::vec3 position, float strength, const MakeCast& makeCast) {
    if (advance(seconds, hearing, position)) listen(position, strength, makeCast());
    ease(m_frame);
}

} // namespace Vkm::Audio::Acoustics
