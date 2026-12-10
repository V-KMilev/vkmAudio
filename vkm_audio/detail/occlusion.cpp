#include "vkm_audio/detail/occlusion.h"

#include <cmath>

namespace Vkm::Audio::Acoustics {

namespace {

void orthoBasis(const glm::vec3& dir, glm::vec3& outT, glm::vec3& outB) {
    const glm::vec3 up(0.0f, 1.0f, 0.0f);
    const glm::vec3 right(1.0f, 0.0f, 0.0f);
    // Up, unless the line is within eight degrees of it: either way the cross product is a seventh long at least, which normalizes.
    const glm::vec3 ref = std::abs(dir.y) < 0.99f ? up : right;
    outT = glm::normalize(glm::cross(dir, ref));
    outB = glm::normalize(glm::cross(outT, dir));
}

} // namespace

float occludedGain(float occlusion) {
    return 1.0f + (OCCLUDED_GAIN - 1.0f) * occlusion;
}

float occludedCutoff(float occlusion) {
    return OPEN_CUTOFF * std::pow(OCCLUDED_CUTOFF / OPEN_CUTOFF, occlusion);
}

std::array<glm::vec3, OCCLUSION_RAYS> occlusionTargets(glm::vec3 ear, glm::vec3 source, float radius) {
    std::array<glm::vec3, OCCLUSION_RAYS> targets;
    targets.fill(source);
    const glm::vec3 way = source - ear;
    const float     len = glm::length(way);
    // An ear within a tenth of a millimeter of its source hears it straight: no line runs between them to stand across.
    if (!(len > 1e-4f)) return targets;
    // Across the line of sight: sideways and up.
    glm::vec3 side, up;
    orthoBasis(way / len, side, up);
    targets[1] = source + side * radius;
    targets[2] = source - side * radius;
    targets[3] = source + up * radius;
    targets[4] = source - up * radius;
    return targets;
}

} // namespace Vkm::Audio::Acoustics
