#pragma once

#include <array>

#include <glm/glm.hpp>

#include "vkm_audio/acoustics.h"

namespace Vkm::Audio::Acoustics {

/**
 * @brief The points around a source the occlusion rays aim at: its middle, then either side of it and above and below, across the line from the ear.
 *
 * @param ear    Where the listener is.
 * @param source Where the sound is.
 * @param radius How far either side of the source the side rays aim.
 * @return OCCLUSION_RAYS points, the middle first.
 */
std::array<glm::vec3, OCCLUSION_RAYS> occlusionTargets(glm::vec3 ear, glm::vec3 source, float radius);

} // namespace Vkm::Audio::Acoustics
