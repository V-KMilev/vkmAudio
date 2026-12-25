#include "vkm_audio/detail/room.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <numeric>

#include <glm/gtc/constants.hpp>

namespace Vkm::Audio::Acoustics {

namespace {

constexpr size_t SLOT_STRIDE = 41;  ///< How many points along the lattice the next slot is from this one. Near ROOM_WINDOW divided by the golden ratio, so that neighbors point far apart.
static_assert(std::gcd(SLOT_STRIDE, ROOM_WINDOW) == 1, "the window's slots take every direction once");

constexpr float SURFACE_CLEARANCE = 1e-3f;  ///< How far off a surface a reflected leg starts, in meters. It is thinner than any wall, so the leg never starts behind one.

constexpr float ABSORPTION = 0.2f;  ///< The share of a sound's energy that each strike takes, in Eyring's formula, as in a lived-in interior.

constexpr float OPEN_GROUND = 0.5f / static_cast<float>(1 + ROOM_BOUNCES);  ///< The enclosure that open ground measures, because half the rays strike the floor with their first leg.

constexpr float OPEN    = 1.5f * OPEN_GROUND;  ///< A space with an enclosure below OPEN has no reverb, and one above SHUT_IN has all of it.
constexpr float SHUT_IN = 0.9f;

constexpr float FULL_WET = 0.35f;  ///< The reverb's level in a space that is closed in on every side, at strength 1.

float clearanceAt(glm::vec3 point) {
    // Far from the origin SURFACE_CLEARANCE would be rounded away.
    const float largest = std::max({std::abs(point.x), std::abs(point.y), std::abs(point.z)});
    return std::max(SURFACE_CLEARANCE, 4.0f * largest * FLT_EPSILON);
}

} // namespace

glm::vec3 roomDirection(size_t slot) {
    const size_t index = (slot * SLOT_STRIDE) % ROOM_WINDOW;
    const float y = 1.0f - 2.0f * (static_cast<float>(index) + 0.5f) / static_cast<float>(ROOM_WINDOW);
    const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
    // The golden angle, which repeats the least from point to point.
    const float turn = glm::pi<float>() * (3.0f - std::sqrt(5.0f)) * static_cast<float>(index);
    return {std::cos(turn) * r, y, std::sin(turn) * r};
}

RoomRay traceRoomRay(const Cast& cast, glm::vec3 origin, glm::vec3 direction) {
    RoomRay ray;
    ray.path[0] = origin;
    for (int leg = 0; leg <= ROOM_BOUNCES; ++leg) {
        Strike strike;
        if (!cast(origin, direction, ROOM_REACH, strike)) {
            ray.escape = direction;
            break;
        }
        ++ray.strikes;
        ray.length += strike.distance;
        ray.path[static_cast<size_t>(ray.strikes)] = strike.point;
        direction = glm::reflect(direction, strike.normal);
        origin    = strike.point + strike.normal * clearanceAt(strike.point);
    }
    return ray;
}

Room estimateRoom(const RoomRay* rays, size_t count) {
    Room room;
    if (rays == nullptr || count == 0) return room;
    int   strikes = 0;
    float length  = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        strikes += rays[i].strikes;
        length  += rays[i].length;
    }
    const float legs = static_cast<float>(count) * static_cast<float>(1 + ROOM_BOUNCES);
    room.enclosure    = static_cast<float>(strikes) / legs;
    room.meanFreePath = strikes > 0 ? length / static_cast<float>(strikes) : 0.0f;
    return room;
}

Reverb reverbFor(const Room& room, float strength) {
    Reverb reverb;
    if (!(strength > 0.0f) || !std::isfinite(strength) || !(room.meanFreePath > 0.0f)) return reverb;
    const float shut = std::clamp((room.enclosure - OPEN) / (SHUT_IN - OPEN), 0.0f, 1.0f);
    if (shut <= 0.0f) return reverb;
    // An opening is a wall that takes all the sound.
    const float kept = (1.0f - ABSORPTION) * room.enclosure;
    // RT60 = 0.161 V / (-S ln(1 - a)), and V / S is a quarter of the mean free path.
    reverb.decaySeconds = 0.161f / 4.0f * room.meanFreePath / -std::log(kept);
    reverb.wet          = FULL_WET * shut * strength;
    return reverb;
}

} // namespace Vkm::Audio::Acoustics
