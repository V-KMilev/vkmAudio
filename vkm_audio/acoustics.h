#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <vector>

#include <glm/glm.hpp>

namespace Vkm::Audio::Acoustics {

inline constexpr size_t OCCLUSION_RAYS = 5;  ///< From the ear to the source's middle and to four points around it, so that a doorway lets part of a sound through.

inline constexpr int ROOM_BOUNCES = 2;  ///< How many times a room ray bounces, after its first leg.

inline constexpr float ROOM_REACH = 60.0f;  ///< How far each leg of a room ray reaches, in meters. One that strikes nothing within it is out in the open.

inline constexpr size_t ROOM_WINDOW = 64;  ///< How many room rays the estimate uses, one for each direction of roomDirection().

inline constexpr float SOURCE_CLEARANCE = 0.1f;  ///< How far before its target each occlusion ray stops, in meters, so that a surface right beside the source does not block it.

/// What a ray learns from the surface it strikes.
struct Strike {
    float     distance = 0.0f;           ///< Along the ray, in meters.
    glm::vec3 point{0.0f};
    glm::vec3 normal{0.0f, 1.0f, 0.0f};  ///< Points out of the surface, back toward where the ray came from.
};

/// The path of one room ray.
struct RoomRay {
    int   strikes = 0;     ///< How many of its 1 + ROOM_BOUNCES legs struck a surface.
    float length  = 0.0f;  ///< The length of those legs, added up, in meters.

    std::array<glm::vec3, 2 + ROOM_BOUNCES> path{};  ///< Where the ray left the ear, and then each strike. Only the first 1 + strikes are filled.

    glm::vec3 escape{0.0f};  ///< The direction of the last leg when it struck nothing, or zero.
};

/// The reverb that a room asks for.
struct Reverb {
    float decaySeconds = 0.0f;  ///< How long the reverb takes to fall by 60 dB.
    float wet          = 0.0f;  ///< The linear level beside the dry sound.
};

/**
 * @brief The caller's ray cast, which finds the nearest surface along a ray: bool(origin, direction, maxDistance, Strike&).
 *
 * It only refers to the callable, which must outlive the call that the Cast is passed to. The cast must pass through the body that a sound is inside.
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
         * @brief Find the nearest surface along a ray, if there is one within reach.
         *
         * @param origin      Where the ray starts.
         * @param direction   Unit length.
         * @param maxDistance How far the ray reaches, in meters.
         * @param strike      Filled when the call returns true.
         * @return Whether the ray struck anything.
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

/// One ray from the ear toward a source, as castOcclusionRays() cast it.
struct OcclusionRay {
    glm::vec3 target{0.0f};     ///< The point it aimed at: the source's middle or a point beside it.
    bool      cast    = false;  ///< False when the target is nearer to the ear than SOURCE_CLEARANCE, or not a finite distance away.
    bool      blocked = false;  ///< Whether something stopped the ray.
    Strike    strike;           ///< What stopped the ray, if something did.
};

/**
 * @brief Cast the rays from the ear to a source: one to its middle, and one to each side of it, above it and below it, as seen from the ear.
 *
 * A surface between the middle and a side target, such as the floor that the sound sits on, pulls the target back to half the distance to it.
 *
 * @param cast   The caller's ray cast.
 * @param ear    Where the ear is.
 * @param source Where the sound is.
 * @param radius How far from the source's middle the side rays aim, in meters.
 * @return The rays, with the middle one first.
 */
std::array<OcclusionRay, OCCLUSION_RAYS> castOcclusionRays(
    const Cast& cast,
    glm::vec3 ear,
    glm::vec3 source,
    float radius
);

/**
 * @brief The share of the rays from castOcclusionRays() that something stops.
 *
 * @param cast   The caller's ray cast.
 * @param ear    Where the ear is.
 * @param source Where the sound is.
 * @param radius How far from the source's middle the side rays aim, in meters.
 * @return 0 when the sound is heard directly, up to 1 when it is behind a wall.
 */
float blockedShare(const Cast& cast, glm::vec3 ear, glm::vec3 source, float radius);

/**
 * @brief Measures the room the ear is in, as the ear moves, and eases what is heard: the room's reverb, and how much of each voice is blocked.
 *
 * It keeps the last ROOM_WINDOW room rays, and replaces the oldest as time passes, at the same pace at any frame rate. It casts them only while a sound that uses the reverb plays, the first one at once when a sound starts after a silence or the room was forgotten.
 */
class Ear {
    public:
        Ear();
        ~Ear() = default;

        Ear(const Ear& other) = default;
        Ear& operator=(const Ear& other) = default;

        Ear(Ear && other) = default;
        Ear& operator=(Ear && other) = default;

    public:
        /**
         * @brief Run one frame: trace the room rays that are due, and ease the reverb toward the room's.
         *
         * @tparam MakeCast A callable that returns the cast for the rays (see Cast). It is called only when a ray is due.
         * @param seconds   The time since the last frame. One that is negative or not finite counts as zero.
         * @param hearing   Whether a sound that uses the reverb plays or starts this frame. If not, no room ray is due.
         * @param position  Where the ear is. If it is not finite, no ray is cast, and the ear keeps the last room.
         * @param strength  Scales the level of the measured reverb. One that is not above 0, or not finite, gives no reverb.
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

        /**
         * @brief Forget the room, so that the next rays measure it from the start.
         *
         * Until then the reverb fades out.
         */
        void forget();

        /**
         * @brief Whether to measure the occlusion of the voice with @p key again this frame.
         *
         * Each voice has its turn twice in the time that easeOcclusion() takes to follow it, and the voices' turns are spread over the frames.
         *
         * @param key A number that the voice keeps from frame to frame.
         * @return Whether to cast the voice's rays (blockedShare) this frame. False while the ear's place is not finite.
         */
        bool asksOcclusion(uint64_t key) const;

        /**
         * @brief The occlusion a voice is heard with this frame: @p heard, moved toward @p measured by the time of the last update().
         *
         * @param heard    The occlusion the voice was heard with last frame.
         * @param measured What blockedShare() last returned for the voice.
         * @return From 0 to 1, as VoiceParams::occlusion takes it. Close to @p measured it becomes equal to it, so a sound in plain view ends with no filter.
         */
        float easeOcclusion(float heard, float measured) const;

    public:
        /// The reverb to be heard this frame, for Device::setRoomReverb().
        const Reverb& reverb() const noexcept { return m_reverb; }

        /// The rays that the room is measured with, at most ROOM_WINDOW, each from where the ear was when it was traced.
        const std::vector<RoomRay>& rays() const noexcept { return m_rays; }

    private:
        /**
         * @brief Move the ear's clocks on by @p seconds.
         *
         * @param seconds  As in update().
         * @param hearing  As in update().
         * @param position As in update().
         * @return How many room rays are due in this frame.
         */
        size_t advance(float seconds, bool hearing, glm::vec3 position);

        /// Trace the next @p count room rays from @p position and measure the room again, with the reverb scaled by @p strength.
        void listen(glm::vec3 position, float strength, const Cast& cast, size_t count);

        /// Store @p ray over the oldest one, once all slots are filled.
        void keep(const RoomRay& ray);

        /// Move the reverb that is heard toward the measured one, over @p seconds.
        void ease(float seconds);

    private:
        std::vector<RoomRay> m_rays;             ///< Filled from the first slot.
        size_t               m_next    = 0;      ///< The slot that the next ray goes in.
        float                m_due     = 0.0f;   ///< The part of a room ray that is due but not whole yet.
        bool                 m_hearing = false;  ///< Whether a sound that uses the reverb played last frame.
        float                m_frame   = 0.0f;   ///< The seconds that the last update() counted.
        uint32_t             m_turn    = 0;      ///< How far the round of the voices' turns has come, where a whole round is 2^32 and starts again at 0.
        uint64_t             m_passed  = 0;      ///< How much of the round passed in that frame, at most all of it.
        Reverb               m_measured;         ///< What the room measured last asks for.
        Reverb               m_reverb;           ///< What is heard, which moves toward m_measured.
};

template <typename MakeCast>
void Ear::update(float seconds, bool hearing, glm::vec3 position, float strength, const MakeCast& makeCast) {
    const size_t due = advance(seconds, hearing, position);
    if (due > 0) listen(position, strength, makeCast(), due);
    ease(m_frame);
}

} // namespace Vkm::Audio::Acoustics
