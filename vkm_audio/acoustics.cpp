#include "vkm_audio/acoustics.h"

#include <algorithm>
#include <cmath>

#include "vkm_audio/detail/occlusion.h"
#include "vkm_audio/detail/room.h"

namespace Vkm::Audio::Acoustics {

namespace {

constexpr float SETTLED = 1e-3f;  ///< How near an eased value must be to its target to become equal to it.

constexpr float ROOM_SECONDS = 0.6f;  ///< How long the reverb takes to follow the ear into another space.

constexpr float ROOM_RAYS_A_SECOND = static_cast<float>(ROOM_WINDOW) / (ROOM_SECONDS / 2.0f);  ///< All rays are replaced twice in that time, so that the reverb does not follow the noise of one set.

constexpr float OCCLUSION_SECONDS = 0.12f;  ///< How long a voice's occlusion takes to move most of the way to a new value.

constexpr float ROUND_SECONDS = OCCLUSION_SECONDS / 2.0f;  ///< How long it takes until each voice has had its turn to be measured. More often would not be heard.

constexpr uint64_t ROUND = uint64_t{1} << 32;

float approach(float current, float target, float dt, float seconds) {
    if (!(dt > 0.0f)) return current;
    if (!(seconds > 0.0f)) return target;
    const float eased = target + (current - target) * std::exp(-dt / seconds);
    return std::abs(eased - target) < SETTLED ? target : eased;
}

} // namespace

std::array<OcclusionRay, OCCLUSION_RAYS> castOcclusionRays(
    const Cast& cast,
    glm::vec3 ear,
    glm::vec3 source,
    float radius
) {
    std::array<glm::vec3, OCCLUSION_RAYS> targets = occlusionTargets(ear, source, radius);
    for (size_t side = 1; side < OCCLUSION_RAYS; ++side) {
        const glm::vec3 out  = targets[side] - source;
        const float     span = glm::length(out);
        Strike          wall;
        if (span > 0.0f && std::isfinite(span) && cast(source, out / span, span, wall)) {
            targets[side] = source + out * (0.5f * wall.distance / span);
        }
    }
    std::array<OcclusionRay, OCCLUSION_RAYS> rays;
    for (size_t i = 0; i < OCCLUSION_RAYS; ++i) {
        OcclusionRay&   ray   = rays[i];
        const glm::vec3 way   = targets[i] - ear;
        const float     reach = glm::length(way) - SOURCE_CLEARANCE;
        ray.target = targets[i];
        // Not finite when a place is not, or when the two are too far apart for a float. The cast would get no direction.
        if (!(reach > 0.0f) || !std::isfinite(reach)) continue;
        ray.cast    = true;
        ray.blocked = cast(ear, way / glm::length(way), reach, ray.strike);
    }
    return rays;
}

float blockedShare(const Cast& cast, glm::vec3 ear, glm::vec3 source, float radius) {
    size_t blocked = 0;
    for (const OcclusionRay& ray : castOcclusionRays(cast, ear, source, radius)) {
        if (ray.blocked) ++blocked;
    }
    return static_cast<float>(blocked) / static_cast<float>(OCCLUSION_RAYS);
}

Ear::Ear() { m_rays.reserve(ROOM_WINDOW); }

void Ear::forget() {
    m_rays.clear();
    m_next     = 0;
    m_measured = {};
}

bool Ear::asksOcclusion(uint64_t key) const {
    // Multiples of the golden ratio spread the voices evenly over the round, also when their keys follow each other.
    const auto turn = static_cast<uint32_t>((key * 0x9E3779B97F4A7C15u) >> 32);
    return m_turn - turn < m_passed;
}

float Ear::easeOcclusion(float heard, float measured) const {
    return approach(heard, measured, m_frame, OCCLUSION_SECONDS);
}

size_t Ear::advance(float seconds, bool hearing, glm::vec3 position) {
    // One NaN in the clocks would stop the ear from ever listening again.
    if (!std::isfinite(seconds) || seconds < 0.0f) seconds = 0.0f;
    // No ray can start at a place that is not finite, and every voice would be measured as if in the open.
    const bool  placed = std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
    const float passed = placed ? std::min(1.0f, seconds / ROUND_SECONDS) : 0.0f;

    m_frame   = seconds;
    m_passed  = static_cast<uint64_t>(passed * static_cast<float>(ROUND));
    m_turn   += static_cast<uint32_t>(m_passed);
    const bool starts = !m_hearing || m_rays.empty();
    m_hearing = hearing && placed;
    if (!m_hearing) return 0;

    m_due += std::min(seconds * ROOM_RAYS_A_SECOND, static_cast<float>(ROOM_WINDOW));
    if (starts) m_due = std::max(m_due, 1.0f);
    const float whole = std::floor(m_due);
    m_due -= whole;
    return static_cast<size_t>(whole);
}

void Ear::listen(glm::vec3 position, float strength, const Cast& cast, size_t count) {
    for (size_t i = 0; i < count; ++i) keep(traceRoomRay(cast, position, roomDirection(m_next)));
    m_measured = reverbFor(estimateRoom(m_rays.data(), m_rays.size()), strength);
}

void Ear::keep(const RoomRay& ray) {
    if (m_rays.size() < ROOM_WINDOW) {
        m_rays.push_back(ray);
    } else {
        m_rays[m_next] = ray;
    }
    m_next = (m_next + 1) % ROOM_WINDOW;
}

void Ear::ease(float seconds) {
    m_reverb.wet = approach(m_reverb.wet, m_measured.wet, seconds, ROOM_SECONDS);
    // The decay keeps its value while the level fades out, or the reverb would also get shorter.
    const float decay = m_measured.decaySeconds;
    if (decay > 0.0f) {
        const float from = m_reverb.decaySeconds > 0.0f ? m_reverb.decaySeconds : decay;
        m_reverb.decaySeconds = approach(from, decay, seconds, ROOM_SECONDS);
    }
}

} // namespace Vkm::Audio::Acoustics
