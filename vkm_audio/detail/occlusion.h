#pragma once

#include <array>

#include <glm/glm.hpp>

#include "vkm_audio/acoustics.h"

namespace Vkm::Audio::Acoustics {

inline constexpr float OCCLUDED_GAIN = 0.4f;  ///< The gain of a fully blocked sound. A real wall takes far more, but then the sound could not be heard or located.

inline constexpr float OPEN_CUTOFF = 20000.0f;  ///< In hertz, the top of human hearing.

inline constexpr float OCCLUDED_CUTOFF = 700.0f;  ///< The low-pass cutoff of a fully blocked sound, in hertz.

/**
 * @brief The gain that a sound keeps at this occlusion.
 *
 * @param occlusion From 0, heard directly, to 1, behind a wall.
 * @return From 1 down to OCCLUDED_GAIN.
 */
float occludedGain(float occlusion);

/**
 * @brief The cutoff of the low-pass that a sound is heard through at this occlusion.
 *
 * It falls on a logarithmic scale, as pitch is heard.
 *
 * @param occlusion From 0, heard directly, to 1, behind a wall.
 * @return In hertz, from OPEN_CUTOFF, which still filters, down to OCCLUDED_CUTOFF.
 */
float occludedCutoff(float occlusion);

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
