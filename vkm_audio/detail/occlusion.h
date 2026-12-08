#pragma once

#include <array>

#include <glm/glm.hpp>

#include "vkm_audio/acoustics.h"

namespace Vkm::Audio::Acoustics {

/**
 * @brief The points that the occlusion rays aim at: the source's middle, and then one to each side of it, above it and below it, as seen from the ear.
 *
 * @param ear    Where the ear is.
 * @param source Where the sound is.
 * @param radius How far from the source the side points are, in meters.
 * @return The points, with the middle first.
 */
std::array<glm::vec3, OCCLUSION_RAYS> occlusionTargets(glm::vec3 ear, glm::vec3 source, float radius);

} // namespace Vkm::Audio::Acoustics
