#include "vkm_audio/acoustics.h"

#include <cmath>

#include "vkm_audio/detail/occlusion.h"
#include "vkm_audio/detail/room.h"

namespace Vkm::Audio::Acoustics {

namespace {

constexpr float SETTLED = 1e-3f;  ///< How near its target an eased value lands on it: a thousandth, of a level 60 dB under full, of a decay a millisecond, of an occlusion a third of a percent of its cutoff, none of them heard.

constexpr float ROOM_SECONDS = 0.6f;  ///< Seconds the reverb takes to follow the ear into another space: over two renewals of the window (ROOM_WINDOW / ROOM_RAYS_PER_LISTEN listens at LISTENS_A_SECOND, 0.27 s), so it follows the room, not one window's noise.

constexpr float OCCLUSION_SECONDS = 0.12f;  ///< Seconds a voice's occlusion takes to move most of the way to a new value: quick enough to follow a door, slow enough not to flutter as the ear grazes a corner.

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
        // A distance not finite - from or to a place not finite, or across one too far for a float - would hand the cast no direction.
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

bool Ear::asksOcclusion(uint64_t key, size_t voices) const {
    if (!m_listened) return false;
    const uint64_t stride = 1 + voices / OCCLUSION_VOICES_PER_LISTEN;
    return (key + m_listens) % stride == 0;
}

float Ear::easeOcclusion(float heard, float measured) const {
    return approach(heard, measured, m_frame, OCCLUSION_SECONDS);
}

bool Ear::advance(float seconds, bool hearing, glm::vec3 position) {
    // Not a finite step forward, so no time: one NaN in the listening clock would end its cadence for good.
    if (!std::isfinite(seconds) || seconds < 0.0f) seconds = 0.0f;
    // An ear at a place not finite does not listen: no ray leaves from nowhere, so a voice asked its occlusion then would measure as in the open.
    hearing = hearing && std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);

    m_frame    = seconds;
    m_listened = false;
    const float period = 1.0f / LISTENS_A_SECOND;
    bool now = false;
    if (hearing) {
        m_sinceListen += seconds;
        now = !m_hearing || m_rays.empty() || m_sinceListen >= period;
    }
    m_hearing = hearing;
    if (!now) return false;
    // The remainder over a period carries, so the rate holds at a frame rate it does not divide; the periods a long frame spanned are dropped, not made up in a burst.
    m_sinceListen = std::fmod(m_sinceListen, period);
    ++m_listens;
    m_listened = true;
    return true;
}

void Ear::listen(glm::vec3 position, float strength, const Cast& cast) {
    for (size_t i = 0; i < ROOM_RAYS_PER_LISTEN; ++i) keep(
        traceRoomRay(cast, position, roomDirection(m_next))
    );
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
    // The decay is held while the level fades, so a reverb fading out does not shorten as it goes.
    const float decay = m_measured.decaySeconds;
    if (decay > 0.0f) {
        const float from = m_reverb.decaySeconds > 0.0f ? m_reverb.decaySeconds : decay;
        m_reverb.decaySeconds = approach(from, decay, seconds, ROOM_SECONDS);
    }
}

} // namespace Vkm::Audio::Acoustics
