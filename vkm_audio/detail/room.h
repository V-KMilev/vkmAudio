#pragma once

#include <cstddef>

#include <glm/glm.hpp>

#include "vkm_audio/acoustics.h"

namespace Vkm::Audio::Acoustics {

/// What the rays tell about the space the ear is in.
struct Room {
    float enclosure    = 0.0f;  ///< The share of the rays' legs that struck something: 0 out in the open, 1 closed in on every side.
    float meanFreePath = 0.0f;  ///< The mean length of the legs that struck, in meters, or 0 when nothing was struck.
};

/**
 * @brief The direction of the room ray in slot number @p slot.
 *
 * All slots together cover the sphere evenly, as a Fibonacci lattice. Neighbors point far apart, so the estimate does not lean to one side while only some of them are new.
 *
 * @param slot Less than ROOM_WINDOW.
 * @return A direction of unit length.
 */
glm::vec3 roomDirection(size_t slot);

/**
 * @brief Follow one room ray from @p origin, reflecting it off what it strikes.
 *
 * @param cast      The caller's ray cast.
 * @param origin    Where the ear is.
 * @param direction Unit length.
 * @return The ray's path, its strikes and their length.
 */
RoomRay traceRoomRay(const Cast& cast, glm::vec3 origin, glm::vec3 direction);

/**
 * @brief How closed in a space is and how big, from the rays traced in it.
 *
 * @param rays  The rays kept, filled from the first slot.
 * @param count How many slots are filled.
 * @return The room. With no rays it is out in the open.
 */
Room estimateRoom(const RoomRay* rays, size_t count);

/**
 * @brief The reverb that @p room asks for.
 *
 * The decay is Eyring's reverberation time, which for a mean free path l is 0.161 l / (-4 ln(k)), where k is the share of a sound that is left after one leg. A room with openings decays sooner and is quieter, because what leaves through them is lost, and open ground has no reverb.
 *
 * @param room     What the rays measured.
 * @param strength Scales the level. One that is not above 0, or not finite, turns the reverb off.
 * @return The decay and the level.
 */
Reverb reverbFor(const Room& room, float strength);

} // namespace Vkm::Audio::Acoustics
