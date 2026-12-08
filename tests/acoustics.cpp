// The acoustics, in worlds made here.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include <glm/glm.hpp>

#include "vkm_audio/acoustics.h"
#include "vkm_audio/detail/occlusion.h"
#include "vkm_audio/detail/room.h"

#include "vkm_test/check.h"

namespace {

namespace Acoustics = Vkm::Audio::Acoustics;

using Acoustics::Strike;

struct Box {
    glm::vec3 half;
    bool      roof = true;  ///< Without one, a ray that goes up leaves the box.

    bool operator()(glm::vec3 origin, glm::vec3 direction, float reach, Strike& strike) const {
        std::optional<Strike> nearest;
        for (int axis = 0; axis < 3; ++axis) {
            if (direction[axis] == 0.0f) continue;
            const float wall = direction[axis] > 0.0f ? half[axis] : -half[axis];
            if (axis == 1 && wall > 0.0f && !roof) continue;
            const float distance = (wall - origin[axis]) / direction[axis];
            if (distance < 0.0f || distance > reach || (nearest && distance >= nearest->distance)) continue;
            // A wall's plane counts only inside the box.
            const glm::vec3 point = origin + direction * distance;
            const glm::vec3 past  = glm::abs(point) - half - 1e-4f;
            if (std::max(past.x, std::max(past.y, past.z)) > 0.0f) continue;
            Strike hit;
            hit.distance     = distance;
            hit.point        = point;
            hit.normal       = glm::vec3(0.0f);
            hit.normal[axis] = direction[axis] > 0.0f ? -1.0f : 1.0f;
            nearest          = hit;
        }
        if (!nearest) return false;
        strike = *nearest;
        return true;
    }
};

const auto nothing = [](glm::vec3, glm::vec3, float, Strike&) { return false; };

struct Wall {
    float z;
    float gap = 0.0f;

    bool operator()(glm::vec3 origin, glm::vec3 direction, float reach, Strike& strike) const {
        if (direction.z == 0.0f) return false;
        const float distance = (z - origin.z) / direction.z;
        if (distance < 0.0f || distance > reach) return false;
        const glm::vec3 point = origin + direction * distance;
        if (std::abs(point.x) < gap) return false;
        strike.distance = distance;
        strike.point    = point;
        strike.normal   = {0.0f, 0.0f, direction.z > 0.0f ? -1.0f : 1.0f};
        return true;
    }
};

bool finite(glm::vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

template <typename Cast>
std::vector<Acoustics::RoomRay> window(const Cast& cast, glm::vec3 ear) {
    std::vector<Acoustics::RoomRay> rays;
    for (size_t slot = 0; slot < Acoustics::ROOM_WINDOW; ++slot) {
        rays.push_back(Acoustics::traceRoomRay(cast, ear, Acoustics::roomDirection(slot)));
    }
    return rays;
}

template <typename MakeCast>
bool listened(
    Acoustics::Ear& ear,
    float seconds,
    bool hearing,
    glm::vec3 position,
    const MakeCast& makeCast
) {
    bool made = false;
    // The cast is made only when a ray is due.
    ear.update(seconds, hearing, position, 1.0f, [&made, &makeCast] {
        made = true;
        return makeCast();
    });
    return made;
}

} // namespace

TEST("the directions of the room's rays cover the sphere evenly") {
    std::set<int> heights;
    glm::vec3     sum(0.0f);
    float lopsided = 0.0f;
    for (size_t slot = 0; slot < Acoustics::ROOM_WINDOW; ++slot) {
        const glm::vec3 direction = Acoustics::roomDirection(slot);
        CHECK_NEAR(glm::length(direction), 1.0f, 1e-5f);
        // The lattice has one point at each height 1 - (2i + 1) / 64.
        heights.insert(static_cast<int>(std::lround((1.0f - direction.y) * 32.0f - 0.5f)));
        sum += direction;
        // Sixteen slots in a row, a quarter of the rays, must point in all directions about evenly.
        glm::vec3 run(0.0f);
        for (size_t i = 0; i < 16; ++i) run += Acoustics::roomDirection((slot + i) % Acoustics::ROOM_WINDOW);
        lopsided = std::max(lopsided, glm::length(run) / 16.0f);
    }
    CHECK(heights.size() == Acoustics::ROOM_WINDOW);
    CHECK(*heights.begin() == 0);
    CHECK(*heights.rbegin() == static_cast<int>(Acoustics::ROOM_WINDOW) - 1);
    CHECK(glm::length(sum) / static_cast<float>(Acoustics::ROOM_WINDOW) < 0.02f);
    CHECK(lopsided < 0.6f);
}

TEST("a room ray bounces ROOM_BOUNCES times unless it escapes first") {
    const Box box{{2.0f, 1.5f, 3.0f}};
    for (size_t slot = 0; slot < Acoustics::ROOM_WINDOW; ++slot) {
        const glm::vec3 ear = glm::vec3(0.2f, -0.1f, 0.4f);
        const Acoustics::RoomRay ray = Acoustics::traceRoomRay(box, ear, Acoustics::roomDirection(slot));
        CHECK(ray.strikes == 1 + Acoustics::ROOM_BOUNCES);
        CHECK(ray.escape == glm::vec3(0.0f));
        float walked = 0.0f;
        for (int leg = 0; leg < ray.strikes; ++leg) {
            walked += glm::length(ray.path[leg + 1] - ray.path[leg]);
            // On a wall of the box.
            const glm::vec3 point = glm::abs(ray.path[leg + 1]) - box.half;
            CHECK(std::max(point.x, std::max(point.y, point.z)) > -1e-3f);
        }
        CHECK_NEAR(ray.length, walked, 5e-3f);
    }

    const Acoustics::RoomRay open = Acoustics::traceRoomRay(nothing, glm::vec3(0.0f), {0.0f, 0.0f, -1.0f});
    CHECK(open.strikes == 0);
    CHECK(open.length == 0.0f);
    CHECK(open.escape == glm::vec3(0.0f, 0.0f, -1.0f));

    // A ray that strikes the floor goes out through the top.
    const Box                pit{{2.0f, 1.5f, 3.0f}, false};
    const glm::vec3 down = glm::normalize(glm::vec3(0.1f, -1.0f, 0.0f));
    const Acoustics::RoomRay out = Acoustics::traceRoomRay(pit, glm::vec3(0.0f), down);
    CHECK(out.strikes == 1);
    CHECK_NEAR(out.escape, glm::reflect(down, glm::vec3(0.0f, 1.0f, 0.0f)), 1e-6f);
}

TEST("open ground gives no reverb, and a closed box counts as fully enclosed") {
    CHECK(Acoustics::estimateRoom(nullptr, 0).enclosure == 0.0f);
    const std::vector<Acoustics::RoomRay> open = window(nothing, glm::vec3(0.0f));
    const Acoustics::Room none = Acoustics::estimateRoom(open.data(), open.size());
    CHECK(none.enclosure == 0.0f);
    CHECK(none.meanFreePath == 0.0f);
    CHECK(Acoustics::reverbFor(none, 1.0f).wet == 0.0f);

    // The rays that reach the floor strike once, and that still counts as out in the open.
    const Box                             yard{{1000.0f, 1.7f, 1000.0f}, false};
    const std::vector<Acoustics::RoomRay> floor = window(yard, glm::vec3(0.0f));
    const Acoustics::Room ground = Acoustics::estimateRoom(floor.data(), floor.size());
    size_t reachFloor = 0;
    for (size_t slot = 0; slot < Acoustics::ROOM_WINDOW; ++slot) {
        const float down = -Acoustics::roomDirection(slot).y;
        if (down > 0.0f && yard.half.y / down <= Acoustics::ROOM_REACH) ++reachFloor;
    }
    const float legs = static_cast<float>(Acoustics::ROOM_WINDOW) * static_cast<float>(1 + Acoustics::ROOM_BOUNCES);
    CHECK(reachFloor > 0u);
    CHECK(ground.enclosure == static_cast<float>(reachFloor) / legs);
    CHECK(Acoustics::reverbFor(ground, 1.0f).wet == 0.0f);

    // Every leg strikes. Their mean length is close to the box's mean free path, 4V/S.
    const Box                             box{{2.0f, 1.5f, 3.0f}};
    const std::vector<Acoustics::RoomRay> inside = window(box, glm::vec3(0.0f));
    const Acoustics::Room shut = Acoustics::estimateRoom(inside.data(), inside.size());
    CHECK(shut.enclosure == 1.0f);
    CHECK_NEAR(shut.meanFreePath, 4.0f * 72.0f / 108.0f, 0.6f);

    CHECK(Acoustics::estimateRoom(inside.data(), 32).enclosure == 1.0f);
    std::vector<Acoustics::RoomRay> mixed = inside;
    for (size_t i = 0; i < mixed.size(); i += 2) mixed[i] = open[i];
    CHECK_NEAR(Acoustics::estimateRoom(mixed.data(), mixed.size()).enclosure, 0.5f, 1e-6f);
}

TEST("a room ray strikes another wall at each bounce, even far from the origin") {
    // Six planes that a ray strikes from either side, at any distance from zero up. It casts around its own middle, so only the library's arithmetic works far from the origin.
    struct Shell {
        glm::vec3 half;
        glm::vec3 middle{0.0f};

        bool operator()(glm::vec3 origin, glm::vec3 direction, float reach, Strike& strike) const {
            const glm::vec3 from = origin - middle;
            std::optional<Strike> nearest;
            for (int axis = 0; axis < 3; ++axis) {
                if (direction[axis] == 0.0f) continue;
                for (const float wall : {-half[axis], half[axis]}) {
                    const float distance = (wall - from[axis]) / direction[axis];
                    if (distance < 0.0f || distance > reach || (nearest && distance >= nearest->distance)) continue;
                    const glm::vec3 point = from + direction * distance;
                    const glm::vec3 past  = glm::abs(point) - half - 1e-4f;
                    if (std::max(past.x, std::max(past.y, past.z)) > 0.0f) continue;
                    Strike hit;
                    hit.distance     = distance;
                    hit.point        = point + middle;
                    hit.normal       = glm::vec3(0.0f);
                    hit.normal[axis] = direction[axis] > 0.0f ? -1.0f : 1.0f;
                    nearest          = hit;
                }
            }
            if (!nearest) return false;
            strike = *nearest;
            return true;
        }
    };
    const glm::vec3 half(2.0f, 1.5f, 3.0f);
    // The wall nearest to the point, around the box's middle.
    const auto wallOf = [&](glm::vec3 point) {
        int   wall    = 0;
        float nearest = std::numeric_limits<float>::infinity();
        for (int axis = 0; axis < 3; ++axis) {
            const float off = std::abs(std::abs(point[axis]) - half[axis]);
            if (off < nearest) {
                nearest = off;
                wall    = 2 * axis + (point[axis] > 0.0f ? 1 : 0);
            }
        }
        return wall;
    };
    // At the origin, and a hundred kilometers away, where a float has steps of 8 mm. A leg that leaves one wall of a convex box strikes another.
    for (const glm::vec3 middle : {glm::vec3(0.0f), glm::vec3(100000.0f, 0.0f, 100000.0f)}) {
        const std::vector<Acoustics::RoomRay> rays = window(Shell{half, middle}, middle);
        for (const Acoustics::RoomRay& ray : rays) {
            CHECK(ray.strikes == 1 + Acoustics::ROOM_BOUNCES);
            for (int leg = 1; leg < ray.strikes; ++leg) {
                CHECK(wallOf(ray.path[leg + 1] - middle) != wallOf(ray.path[leg] - middle));
            }
        }
        CHECK(Acoustics::estimateRoom(rays.data(), rays.size()).enclosure == 1.0f);
    }
}

TEST("a room's reverb decays by Eyring's formula, and the strength scales its level") {
    // 0.161 l / (-4 ln(k)), where a wall keeps four fifths of the sound and an opening none.
    const auto eyring = [](float meanFreePath, float enclosure) {
        return 0.161f * meanFreePath / (-4.0f * std::log(0.8f * enclosure));
    };

    Acoustics::Room room;
    room.enclosure    = 1.0f;
    room.meanFreePath = 10.0f;
    const Acoustics::Reverb shut = Acoustics::reverbFor(room, 1.0f);
    CHECK_NEAR(shut.decaySeconds, eyring(10.0f, 1.0f), 1e-4f);
    CHECK(shut.wet > 0.0f);
    CHECK_NEAR(Acoustics::reverbFor(room, 0.5f).wet, shut.wet * 0.5f, 1e-6f);
    CHECK(Acoustics::reverbFor(room, 0.5f).decaySeconds == shut.decaySeconds);
    CHECK(Acoustics::reverbFor(room, 0.0f).wet == 0.0f);
    // An infinite strength would turn the Ear's level into NaN for good.
    CHECK(Acoustics::reverbFor(room, std::numeric_limits<float>::infinity()).wet == 0.0f);
    CHECK(Acoustics::reverbFor(room, std::numeric_limits<float>::quiet_NaN()).wet == 0.0f);

    // A room with openings decays sooner and is quieter.
    room.enclosure = 0.6f;
    const Acoustics::Reverb leaky = Acoustics::reverbFor(room, 1.0f);
    CHECK_NEAR(leaky.decaySeconds, eyring(10.0f, 0.6f), 1e-4f);
    CHECK(leaky.decaySeconds < shut.decaySeconds);
    CHECK(leaky.wet < shut.wet);
    CHECK(leaky.wet > 0.0f);
}

TEST("the occlusion rays aim at a source's middle and at four points around it") {
    const glm::vec3 ear(1.0f, 2.0f, 3.0f);
    const glm::vec3 source(4.0f, 2.5f, -7.0f);
    const auto targets = Acoustics::occlusionTargets(ear, source, 0.8f);
    CHECK(targets[0] == source);
    const glm::vec3 line = glm::normalize(source - ear);
    for (size_t i = 1; i < Acoustics::OCCLUSION_RAYS; ++i) {
        CHECK_NEAR(glm::length(targets[i] - source), 0.8f, 1e-5f);
        CHECK_NEAR(glm::dot(targets[i] - source, line), 0.0f, 1e-5f);
    }
    // Two pairs on opposite sides of the source, the first level and the second above and below.
    CHECK_NEAR(targets[1] + targets[2], 2.0f * source, 1e-5f);
    CHECK_NEAR(targets[3] + targets[4], 2.0f * source, 1e-5f);
    CHECK_NEAR(glm::dot(targets[1] - source, targets[3] - source), 0.0f, 1e-5f);
    CHECK_NEAR(targets[1].y, source.y, 1e-5f);
    CHECK(targets[3].y > source.y + 0.7f);

    // The ear is at the source.
    for (const glm::vec3& target : Acoustics::occlusionTargets(source, source, 0.8f)) CHECK(target == source);
}

TEST("an occlusion ray stops short of its target, and a target inside a wall is moved out of it") {
    // The floor is at y = 0 and the sound is half a meter above it.
    const auto floor = [](glm::vec3 origin, glm::vec3 direction, float reach, Strike& strike) {
        if (direction.y >= 0.0f) return false;
        const float distance = -origin.y / direction.y;
        if (distance > reach) return false;
        strike.distance = distance;
        strike.point    = origin + direction * distance;
        strike.normal   = {0.0f, 1.0f, 0.0f};
        return true;
    };
    const glm::vec3 ear(0.0f, 1.5f, 10.0f);
    const glm::vec3 source(0.0f, 0.5f, 0.0f);

    std::vector<glm::vec3> targets;
    std::vector<float>     reaches;
    int blocked = 0;
    const auto reach = [&](glm::vec3 origin, glm::vec3 direction, float most, Strike& strike) {
        if (origin == ear) reaches.push_back(most);
        return floor(origin, direction, most, strike);
    };
    for (const Acoustics::OcclusionRay& ray : Acoustics::castOcclusionRays(reach, ear, source, 1.0f)) {
        CHECK(ray.cast);
        targets.push_back(ray.target);
        blocked += ray.blocked ? 1 : 0;
    }
    REQUIRE(reaches.size() == Acoustics::OCCLUSION_RAYS);
    for (size_t i = 0; i < targets.size(); ++i) {
        CHECK_NEAR(reaches[i], glm::length(targets[i] - ear) - Acoustics::SOURCE_CLEARANCE, 1e-5f);
        CHECK(targets[i].y > 0.0f);
    }
    // The target below was pulled back to half the distance to the floor.
    float lowest = 1.0f;
    for (const glm::vec3& target : targets) lowest = std::min(lowest, target.y);
    CHECK_NEAR(lowest, 0.25f, 1e-4f);
    CHECK(blocked == 0);

    // An ear at the source casts no rays.
    int cast = 0;
    for (const Acoustics::OcclusionRay& ray : Acoustics::castOcclusionRays(
        floor,
        source + glm::vec3(0.0f, 0.0f, 0.05f),
        source,
        0.02f
    )) {
        cast += ray.cast ? 1 : 0;
    }
    CHECK(cast == 0);
}

TEST("a place that is not finite or too far for a float gets no ray, and an ear there keeps its room") {
    const Box box{{2.0f, 1.5f, 3.0f}};
    int strange = 0;
    const auto watched = [&](glm::vec3 origin, glm::vec3 direction, float reach, Strike& strike) {
        if (!finite(origin) || !finite(direction) || !std::isfinite(reach)) ++strange;
        return box(origin, direction, reach, strike);
    };
    const auto inBox = [&watched] { return watched; };
    const float infinite   = std::numeric_limits<float>::infinity();
    const float notANumber = std::numeric_limits<float>::quiet_NaN();
    const glm::vec3 here(0.0f, 0.5f, 1.0f);
    const glm::vec3 nowhere[] = {{infinite, 0.0f, 0.0f}, glm::vec3(notANumber), {1e30f, 0.0f, 0.0f}};
    for (const glm::vec3& far : nowhere) {
        for (const Acoustics::OcclusionRay& ray : Acoustics::castOcclusionRays(watched, here, far, 1.0f)) {
            CHECK(!ray.cast);
        }
        for (const Acoustics::OcclusionRay& ray : Acoustics::castOcclusionRays(watched, far, here, 1.0f)) {
            CHECK(!ray.cast);
        }
        if (finite(far)) continue;

        Acoustics::Ear ear;
        for (int i = 0; i < 600; ++i) ear.update(1.0f / 60.0f, true, here, 1.0f, inBox);
        const Acoustics::Reverb heard = ear.reverb();
        REQUIRE(heard.wet > 0.0f);
        for (int i = 0; i < 60; ++i) {
            CHECK(!listened(ear, 1.0f / 60.0f, true, far, inBox));
            CHECK(!ear.asksOcclusion(0));
        }
        CHECK(ear.reverb().wet == heard.wet);
        CHECK(ear.reverb().decaySeconds == heard.decaySeconds);
        // At a finite place again. However short this frame is, a ray is cast, because the frames before it heard nothing.
        CHECK(listened(ear, 0.001f, true, here, inBox));
    }
    // Only the middle ray is cast.
    for (const float radius : {infinite, 1e30f}) {
        const auto rays = Acoustics::castOcclusionRays(watched, here, glm::vec3(0.0f, 0.5f, -1.0f), radius);
        CHECK(rays[0].cast);
        for (size_t side = 1; side < rays.size(); ++side) CHECK(!rays[side].cast);
    }
    CHECK(strange == 0);
}

TEST("the blocked share is 1 behind a wall, between 0 and 1 at a doorway and 0 in the open") {
    const glm::vec3 ear(0.0f);
    const glm::vec3 source(0.0f, 0.0f, -10.0f);
    CHECK(Acoustics::blockedShare(nothing, ear, source, 1.0f) == 0.0f);
    CHECK(Acoustics::blockedShare(Wall{-5.0f}, ear, source, 1.0f) == 1.0f);
    // Wide enough for the middle ray and for those above and below.
    CHECK_NEAR(Acoustics::blockedShare(Wall{-5.0f, 0.3f}, ear, source, 1.0f), 0.4f, 1e-6f);

    // Each strike is on the wall, and on the line from the ear to its target.
    for (const Acoustics::OcclusionRay& ray : Acoustics::castOcclusionRays(Wall{-5.0f}, ear, source, 1.0f)) {
        REQUIRE(ray.blocked);
        CHECK_NEAR(ray.strike.point.z, -5.0f, 1e-5f);
        const glm::vec3 along = glm::normalize(ray.target - ear);
        CHECK_NEAR(glm::length(glm::cross(along, ray.strike.point - ear)), 0.0f, 1e-4f);
    }
}

TEST("occlusion lowers the gain in a straight line and the cutoff on a log scale") {
    CHECK(Acoustics::occludedGain(0.0f) == 1.0f);
    CHECK_NEAR(Acoustics::occludedGain(1.0f), Acoustics::OCCLUDED_GAIN, 1e-6f);
    CHECK_NEAR(Acoustics::occludedGain(0.5f), 0.5f * (1.0f + Acoustics::OCCLUDED_GAIN), 1e-6f);

    CHECK_NEAR(Acoustics::occludedCutoff(0.0f), Acoustics::OPEN_CUTOFF, 1e-2f);
    CHECK_NEAR(Acoustics::occludedCutoff(1.0f), Acoustics::OCCLUDED_CUTOFF, 1e-2f);
    const float middle = std::sqrt(Acoustics::OPEN_CUTOFF * Acoustics::OCCLUDED_CUTOFF);
    CHECK_NEAR(Acoustics::occludedCutoff(0.5f), middle, 0.5f);
    CHECK_NEAR(
        Acoustics::occludedCutoff(0.25f) / Acoustics::occludedCutoff(0.5f),
        Acoustics::occludedCutoff(0.75f) / Acoustics::occludedCutoff(1.0f),
        1e-4f
    );
}

TEST("a voice's occlusion eases alike at any frame rate and ends at the measured one") {
    using Acoustics::Ear;
    const auto inOpen = [] { return nothing; };
    const glm::vec3 here(0.0f);

    Ear ear;
    CHECK(ear.easeOcclusion(0.3f, 1.0f) == 0.3f);
    ear.update(0.1f, false, here, 1.0f, inOpen);
    const float whole = ear.easeOcclusion(0.0f, 1.0f);
    ear.update(0.05f, false, here, 1.0f, inOpen);
    const float halves = ear.easeOcclusion(ear.easeOcclusion(0.0f, 1.0f), 1.0f);
    CHECK_NEAR(whole, halves, 1e-6f);
    CHECK(whole > 0.5f);
    CHECK(whole < 1.0f);
    ear.update(1.0f, false, here, 1.0f, inOpen);
    CHECK(ear.easeOcclusion(0.0f, 1.0f) == 1.0f);
}

TEST("the ear replaces its rays at the same pace at any frame rate, and spreads them over the frames") {
    // The rays of each second, and the most in one frame, after a start of one second.
    const auto paceAt = [](int framesASecond) {
        Acoustics::Ear ear;
        int rays = 0;
        // Each ray escapes at its first leg.
        const auto counted = [&rays](glm::vec3, glm::vec3, float, Strike&) {
            ++rays;
            return false;
        };
        const auto inOpen = [&counted] { return counted; };
        const auto run = [&](int frames) {
            int most = 0;
            for (int frame = 0; frame < frames; ++frame) {
                const int before = rays;
                ear.update(1.0f / static_cast<float>(framesASecond), true, glm::vec3(0.0f), 1.0f, inOpen);
                most = std::max(most, rays - before);
            }
            return most;
        };
        run(framesASecond);
        rays = 0;
        const int most = run(3 * framesASecond);
        return std::pair{static_cast<float>(rays) / 3.0f, static_cast<float>(most)};
    };
    const float pace = paceAt(60).first;
    // All rays are replaced several times a second.
    CHECK(pace > 2.0f * static_cast<float>(Acoustics::ROOM_WINDOW));
    for (const int framesASecond : {20, 30, 60, 144, 240}) {
        const auto [rays, most] = paceAt(framesASecond);
        CHECK_NEAR(rays, pace, 1.0f);
        CHECK(most < pace / static_cast<float>(framesASecond) + 1.0f);
    }
}

TEST("a frame time that is negative or not finite changes nothing in the ear") {
    using Acoustics::Ear;
    const auto inOpen = [] { return nothing; };
    const glm::vec3 here(0.0f);
    const float frame      = 1.0f / 60.0f;
    const float notANumber = std::numeric_limits<float>::quiet_NaN();
    const float infinite   = std::numeric_limits<float>::infinity();
    for (const float bad : {notANumber, infinite, -1.0f}) {
        Ear ear;
        ear.update(frame, true, here, 1.0f, inOpen);
        ear.update(bad, true, here, 1.0f, inOpen);
        for (int i = 0; i < 60; ++i) CHECK(listened(ear, frame, true, here, inOpen));
        CHECK(std::isfinite(ear.reverb().wet));
        ear.update(bad, true, here, 1.0f, inOpen);
        CHECK(ear.easeOcclusion(0.3f, 1.0f) == 0.3f);

        // A bad step must not move a reverb that is easing in.
        const Box box{{2.0f, 1.5f, 3.0f}};
        Ear inRoom;
        inRoom.update(frame, true, here, 1.0f, [&box] { return box; });
        const Acoustics::Reverb eased = inRoom.reverb();
        REQUIRE(eased.wet > 0.0f);
        inRoom.update(bad, true, here, 1.0f, [&box] { return box; });
        CHECK(inRoom.reverb().wet == eased.wet);
        CHECK(inRoom.reverb().decaySeconds == eased.decaySeconds);
    }
}

TEST("the ear casts no rays while no sound needs them, and casts one at once when a sound starts") {
    using Acoustics::Ear;
    const Box  box{{2.0f, 1.5f, 3.0f}};
    const auto inBox = [&box] { return box; };
    // Long enough for the reverb to reach the room's.
    Ear ear;
    for (int frame = 0; frame < 600; ++frame) ear.update(1.0f / 60.0f, true, glm::vec3(0.0f), 1.0f, inBox);
    const Acoustics::Reverb heard = ear.reverb();
    CHECK(heard.wet > 0.0f);

    const auto inOpen = [] { return nothing; };
    for (int frame = 0; frame < 120; ++frame) {
        CHECK(!listened(ear, 1.0f / 60.0f, false, glm::vec3(0.0f), inOpen));
    }
    CHECK(ear.reverb().wet == heard.wet);
    CHECK(ear.reverb().decaySeconds == heard.decaySeconds);
    // Hardly any time has passed, but this is the first sound after a silence.
    CHECK(listened(ear, 0.001f, true, glm::vec3(0.0f), inOpen));
}

TEST("the ear's reverb eases to that of the room it hears, and fades when the ear forgets the room") {
    using Acoustics::Ear;
    const Box  box{{2.0f, 1.5f, 3.0f}};
    const auto inBox  = [&box] { return box; };
    const auto inOpen = [] { return nothing; };
    const float frame = 1.0f / 60.0f;

    Ear ear;
    CHECK(listened(ear, frame, true, glm::vec3(0.0f), inBox));
    while (ear.rays().size() < Acoustics::ROOM_WINDOW) ear.update(frame, true, glm::vec3(0.0f), 1.0f, inBox);
    // The reverb must reach what a whole set of rays says about the room.
    const std::vector<Acoustics::RoomRay> whole = window(box, glm::vec3(0.0f));
    const Acoustics::Room measured = Acoustics::estimateRoom(whole.data(), whole.size());
    const Acoustics::Reverb room = Acoustics::reverbFor(measured, 1.0f);
    for (int i = 0; i < 600; ++i) ear.update(frame, true, glm::vec3(0.0f), 1.0f, inBox);
    CHECK(ear.reverb().wet == room.wet);
    CHECK(ear.reverb().decaySeconds == room.decaySeconds);

    // Into the open, until every ray has been replaced.
    const glm::vec3 away(100.0f, 0.0f, 0.0f);
    const auto isHere = [](const Acoustics::RoomRay& ray) { return ray.path[0] == glm::vec3(0.0f); };
    const auto left   = [&] { return std::count_if(ear.rays().begin(), ear.rays().end(), isHere); };
    for (auto before = left(); before > 0;) {
        ear.update(frame, true, away, 1.0f, inOpen);
        const auto now = left();
        REQUIRE(now < before);
        before = now;
    }
    CHECK(ear.rays().size() == Acoustics::ROOM_WINDOW);

    // The rays go at once, and the reverb fades while its decay keeps its value. The next ray starts again from the first slot.
    for (int i = 0; i < 600; ++i) ear.update(frame, true, glm::vec3(0.0f), 1.0f, inBox);
    ear.forget();
    CHECK(ear.rays().empty());
    const Acoustics::Reverb before = ear.reverb();
    REQUIRE(before.wet > 0.0f);
    ear.update(frame, false, glm::vec3(0.0f), 1.0f, inBox);
    CHECK(ear.reverb().wet < before.wet);
    CHECK(ear.reverb().decaySeconds == before.decaySeconds);
    for (int forgotten = 0; forgotten < 2; ++forgotten) {
        ear.forget();
        CHECK(listened(ear, frame, true, away, inOpen));
        REQUIRE(!ear.rays().empty());
        for (size_t slot = 0; slot < ear.rays().size(); ++slot) {
            CHECK(ear.rays()[slot].escape == Acoustics::roomDirection(slot));
        }
    }
}

TEST("each voice's occlusion is asked for at the same pace at any frame rate, and the voices take turns") {
    using Acoustics::Ear;
    const auto inOpen = [] { return nothing; };
    const glm::vec3 here(0.0f);
    constexpr size_t VOICES = 100;

    // How often each voice is asked for in a second, and the most voices in one frame.
    const auto turnsAt = [&](int framesASecond) {
        Ear ear;
        std::vector<int> times(VOICES, 0);
        int most = 0;
        for (int frame = 0; frame < 3 * framesASecond; ++frame) {
            ear.update(1.0f / static_cast<float>(framesASecond), true, here, 1.0f, inOpen);
            int now = 0;
            for (uint64_t key = 0; key < VOICES; ++key) {
                if (!ear.asksOcclusion(key)) continue;
                ++times[key];
                ++now;
            }
            most = std::max(most, now);
        }
        const auto [fewest, mostTimes] = std::minmax_element(times.begin(), times.end());
        CHECK(*mostTimes - *fewest <= 1);
        return std::pair{static_cast<float>(*mostTimes) / 3.0f, static_cast<float>(most)};
    };
    const float pace = turnsAt(60).first;
    for (const int framesASecond : {30, 60, 144, 240}) {
        const auto [turns, most] = turnsAt(framesASecond);
        CHECK_NEAR(turns, pace, 0.5f);
        CHECK(most < pace * static_cast<float>(VOICES) / static_cast<float>(framesASecond) + 3.0f);
    }
    // Frames that are longer than a round of turns ask for every voice.
    CHECK_NEAR(turnsAt(5).first, 5.0f, 0.5f);

    // None is asked for before the first update(). After it, each has its turn also while no sound uses the reverb.
    Ear ear;
    CHECK(!ear.asksOcclusion(0));
    ear.update(1.0f, false, here, 1.0f, inOpen);
    CHECK(ear.asksOcclusion(0));
}
