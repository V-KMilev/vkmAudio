#pragma once

#include <cstddef>

#include <glm/glm.hpp>

#include "vkm_audio/acoustics.h"

namespace Vkm::Audio::Acoustics {

/// What the rays say about the space the ear is in.
struct Room {
    float enclosure    = 0.0f;  ///< 0 out in the open, 1 shut in on every side: the share of the rays' legs that struck.
    float meanFreePath = 0.0f;  ///< The struck legs' mean length, in meters: how big the space is. 0 when nothing struck.
};

/**
 * @brief The direction of the room ray in @p slot of the window.
 *
 * The window's directions cover the sphere evenly, a Fibonacci lattice with none favored, and neighboring slots lie far apart on it, so a window only part refilled is not lopsided.
 *
 * @param slot Below ROOM_WINDOW.
 * @return A unit direction.
 */
glm::vec3 roomDirection(size_t slot);

/**
 * @brief Follow one room ray from @p origin, reflecting it off what it strikes.
 *
 * @param cast      Asks the world.
 * @param origin    Where the ear is.
 * @param direction Which way the ray leaves; unit length.
 * @return Its strikes and their length.
 */
RoomRay traceRoomRay(const Cast& cast, glm::vec3 origin, glm::vec3 direction);

/**
 * @brief How shut in a space is and how big, from the rays traced in it.
 *
 * @param rays  The window's rays: traceRoomRay's from the ear along each slot's roomDirection.
 * @param count How many of its slots hold one, from the first.
 * @return The room; out in the open when there are none.
 */
Room estimateRoom(const RoomRay* rays, size_t count);

/**
 * @brief The reverb @p room asks for, scaled by @p strength.
 *
 * Its decay follows Eyring's reverberation time, which for a room of mean free path l is 0.04 l / -ln(1 - a), with the absorption a of a lived-in interior; a leaky room decays sooner and is quieter, and open ground has none.
 *
 * @param room     What the rays measured.
 * @param strength A scale on the level; 0 or below, or not finite, turns reverb off.
 * @return Decay and level.
 */
Reverb reverbFor(const Room& room, float strength);

} // namespace Vkm::Audio::Acoustics
