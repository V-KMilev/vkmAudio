#include "vkm_audio/detail/room.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <numeric>

#include <glm/gtc/constants.hpp>

namespace Vkm::Audio::Acoustics {

namespace {

constexpr size_t SLOT_STRIDE = 41;  ///< How far along the lattice each slot of the window steps from the last: near ROOM_WINDOW over the golden ratio, and sharing no factor with it, so the slots visit every lattice point once.
static_assert(std::gcd(SLOT_STRIDE, ROOM_WINDOW) == 1, "the window's slots take every direction once");

constexpr float SURFACE_CLEARANCE = 1e-3f;  ///< The least a reflected leg starts off the surface it left, in meters: thinner than any wall, so it never starts past one.

constexpr float ABSORPTION = 0.2f;  ///< The share of a sound's energy a strike takes, in Eyring's formula: a lived-in interior's mean, bare walls and what stands against them together. A default chosen by ear: a caller sets its own room through Device::setRoomReverb.

constexpr float OPEN    = 0.25f;  ///< Below this enclosure a space has no reverb of its own; above SHUT_IN it has all of it. Open ground with a floor measures a sixth, half the rays striking once in three legs, under OPEN; SHUT_IN short of one, so what a room has open does not cost it all its ring. A caller sets its own room through Device::setRoomReverb.
constexpr float SHUT_IN = 0.9f;

constexpr float FULL_WET = 0.35f;  ///< The reverb level of a space shut in on every side, at strength 1: a default chosen by ear, which the caller scales by strength, or sets its own through Device::setRoomReverb.

constexpr float SHORTEST_DECAY = 0.2f;  ///< What the decay is held between, in seconds: a cupboard rings a little, a cathedral not forever.
constexpr float LONGEST_DECAY  = 6.0f;

// The clearance, or four steps of a float at the point where those are more: past them a millimeter rounds away, and a room far from the origin would be measured from inside its walls.
float clearanceAt(glm::vec3 point) {
    const float largest = std::max({std::abs(point.x), std::abs(point.y), std::abs(point.z)});
    return std::max(SURFACE_CLEARANCE, 4.0f * largest * FLT_EPSILON);
}

} // namespace

glm::vec3 roomDirection(size_t slot) {
    const size_t index = (slot * SLOT_STRIDE) % ROOM_WINDOW;
    const float y = 1.0f - 2.0f * (static_cast<float>(index) + 0.5f) / static_cast<float>(ROOM_WINDOW);
    const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
    // The golden angle: each lattice point turned from the last by as irrational an angle as there is.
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
        // Off the surface, or the next leg starts inside it.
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
    // Eyring: RT60 = 0.161 V / (-S ln(1 - a)), and V / S is a quarter of the mean free path.
    const float eyring = 0.04f * room.meanFreePath / -std::log(1.0f - ABSORPTION);
    // A leaky room loses what escapes as well as what the walls take: one barely shut rings four tenths of Eyring's time, chosen by ear.
    reverb.decaySeconds = std::clamp(eyring * (0.4f + 0.6f * shut), SHORTEST_DECAY, LONGEST_DECAY);
    reverb.wet          = FULL_WET * shut * strength;
    return reverb;
}

} // namespace Vkm::Audio::Acoustics
