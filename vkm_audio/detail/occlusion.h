#pragma once

#include <array>

#include <glm/glm.hpp>

#include "vkm_audio/acoustics.h"

namespace Vkm::Audio::Acoustics {

inline constexpr float OCCLUDED_GAIN = 0.4f;  ///< The gain a sound keeps when every occlusion ray is blocked: 8 dB down, far less than a real wall takes, so a sound behind one stays heard and placed; chosen by ear. A caller sets how much of it a voice takes through VoiceParams::occlusion.

inline constexpr float OPEN_CUTOFF = 20000.0f;  ///< The low-pass the occlusion's scale starts from, the top of hearing, in hertz.

inline constexpr float OCCLUDED_CUTOFF = 700.0f;  ///< The low-pass a fully blocked sound is heard through, in hertz: a wall passes the lows and keeps the highs; chosen by ear, as OCCLUDED_GAIN.

/**
 * @brief The gain an occlusion keeps of a sound.
 *
 * @param occlusion 0 heard straight, 1 behind a wall, as sanitized() in device.cpp holds it.
 * @return From 1 down to OCCLUDED_GAIN.
 */
float occludedGain(float occlusion);

/**
 * @brief The low-pass cutoff an occlusion is heard through.
 *
 * Falls on a logarithmic scale, as pitch is heard, from OPEN_CUTOFF to OCCLUDED_CUTOFF. At 0 it is OPEN_CUTOFF, still a filter: a sound with no occlusion at all has its low-pass opened entirely instead (Backend::apply, device.cpp).
 *
 * @param occlusion 0 heard straight, 1 behind a wall, as sanitized() in device.cpp holds it.
 * @return The cutoff, in hertz.
 */
float occludedCutoff(float occlusion);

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
