// The acoustics: the room's estimate and what stands between a sound and the ear, over casts made here.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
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
    bool      roof = true;  ///< Without one, a ray going up leaves.

    bool operator()(glm::vec3 origin, glm::vec3 direction, float reach, Strike& strike) const {
        std::optional<Strike> nearest;
        for (int axis = 0; axis < 3; ++axis) {
            if (direction[axis] == 0.0f) continue;
            const float wall = direction[axis] > 0.0f ? half[axis] : -half[axis];
            if (axis == 1 && wall > 0.0f && !roof) continue;
            const float distance = (wall - origin[axis]) / direction[axis];
            if (distance < 0.0f || distance > reach || (nearest && distance >= nearest->distance)) continue;
            // A wall's plane counts only within the box: with no roof, a ray up leaves over the walls.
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
    // The ear makes its cast only when it listens.
    ear.update(seconds, hearing, position, 1.0f, [&made, &makeCast] {
        made = true;
        return makeCast();
    });
    return made;
}

} // namespace

TEST("the room's directions cover the sphere evenly: every slot its own lattice point, each of unit length") {
    std::set<int> heights;
    glm::vec3     sum(0.0f);
    float lopsided = 0.0f;
    for (size_t slot = 0; slot < Acoustics::ROOM_WINDOW; ++slot) {
        const glm::vec3 direction = Acoustics::roomDirection(slot);
        CHECK_NEAR(glm::length(direction), 1.0f, 1e-5f);
        // The lattice's heights: one at each of 1 - (2i + 1) / 64.
        heights.insert(static_cast<int>(std::lround((1.0f - direction.y) * 32.0f - 0.5f)));
        sum += direction;
        // Any sixteen slots in a row, a window a quarter refilled, lean little.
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

TEST("a room ray in a closed box strikes 1 + ROOM_BOUNCES times, its length the box's, and one into nothing escapes at once") {
    const Box box{{2.0f, 1.5f, 3.0f}};
    for (size_t slot = 0; slot < Acoustics::ROOM_WINDOW; ++slot) {
        const glm::vec3 ear = glm::vec3(0.2f, -0.1f, 0.4f);
        const Acoustics::RoomRay ray = Acoustics::traceRoomRay(box, ear, Acoustics::roomDirection(slot));
        CHECK(ray.strikes == 1 + Acoustics::ROOM_BOUNCES);
        CHECK(ray.escape == glm::vec3(0.0f));
        float walked = 0.0f;
        for (int leg = 0; leg < ray.strikes; ++leg) {
            walked += glm::length(ray.path[leg + 1] - ray.path[leg]);
            // Every strike on a wall of the box.
            const glm::vec3 point = glm::abs(ray.path[leg + 1]) - box.half;
            CHECK(std::max(point.x, std::max(point.y, point.z)) > -1e-3f);
        }
        CHECK_NEAR(ray.length, walked, 5e-3f);
    }

    const Acoustics::RoomRay open = Acoustics::traceRoomRay(nothing, glm::vec3(0.0f), {0.0f, 0.0f, -1.0f});
    CHECK(open.strikes == 0);
    CHECK(open.length == 0.0f);
    CHECK(open.escape == glm::vec3(0.0f, 0.0f, -1.0f));

    // No roof: off the floor, a ray goes out through the top.
    const Box                pit{{2.0f, 1.5f, 3.0f}, false};
    const glm::vec3 down = glm::normalize(glm::vec3(0.1f, -1.0f, 0.0f));
    const Acoustics::RoomRay out = Acoustics::traceRoomRay(pit, glm::vec3(0.0f), down);
    CHECK(out.strikes == 1);
    CHECK_NEAR(out.escape, glm::reflect(down, glm::vec3(0.0f, 1.0f, 0.0f)), 1e-6f);
}

TEST("open ground is no enclosure and no reverb, and a shut box is all enclosure with its size") {
    CHECK(Acoustics::estimateRoom(nullptr, 0).enclosure == 0.0f);
    const std::vector<Acoustics::RoomRay> open = window(nothing, glm::vec3(0.0f));
    const Acoustics::Room none = Acoustics::estimateRoom(open.data(), open.size());
    CHECK(none.enclosure == 0.0f);
    CHECK(none.meanFreePath == 0.0f);
    CHECK(Acoustics::reverbFor(none, 1.0f).wet == 0.0f);

    // Only a floor: the rays that reach it strike once and go out through the top, and that is still out in the open.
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

    // A box 4 by 3 by 6: every leg strikes, each as long as the box's mean free path, 4V/S, near enough.
    const Box                             box{{2.0f, 1.5f, 3.0f}};
    const std::vector<Acoustics::RoomRay> inside = window(box, glm::vec3(0.0f));
    const Acoustics::Room shut = Acoustics::estimateRoom(inside.data(), inside.size());
    CHECK(shut.enclosure == 1.0f);
    CHECK_NEAR(shut.meanFreePath, 4.0f * 72.0f / 108.0f, 0.6f);

    // Half the window counts as half.
    CHECK(Acoustics::estimateRoom(inside.data(), 32).enclosure == 1.0f);
    std::vector<Acoustics::RoomRay> mixed = inside;
    for (size_t i = 0; i < mixed.size(); i += 2) mixed[i] = open[i];
    CHECK_NEAR(Acoustics::estimateRoom(mixed.data(), mixed.size()).enclosure, 0.5f, 1e-6f);
}

TEST("a room far from the origin is measured as one at it: each reflected leg starts off its wall, however far out a float rounds, and strikes another") {
    // A box of six planes, each struck from either side at any distance not below zero, as a two-sided cast strikes them: a leg that starts on a wall, or behind it, strikes it again at once. It casts in its own frame, which is exact this near its middle, so only the library's arithmetic is far out.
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
    // Which of the six walls a strike is on, in the box's own frame: the one nearest its point.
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
    // At the origin, and a hundred kilometers out, where a float steps 8 mm and a millimeter rounds away: in a box, which is convex, a leg leaving a wall strikes another, and every ray 1 + ROOM_BOUNCES times.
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

TEST("a room's reverb follows Eyring's decay held to its range, and the strength scales its level") {
    // 0.04 l / -ln(1 - a), with a lived-in room's absorption of a fifth.
    const auto eyring = [](float meanFreePath) { return 0.04f * meanFreePath / -std::log(0.8f); };

    Acoustics::Room room;
    room.enclosure    = 1.0f;
    room.meanFreePath = 10.0f;
    const Acoustics::Reverb shut = Acoustics::reverbFor(room, 1.0f);
    CHECK_NEAR(shut.decaySeconds, eyring(10.0f), 1e-4f);
    CHECK(shut.wet > 0.0f);
    CHECK_NEAR(Acoustics::reverbFor(room, 0.5f).wet, shut.wet * 0.5f, 1e-6f);
    CHECK(Acoustics::reverbFor(room, 0.5f).decaySeconds == shut.decaySeconds);
    CHECK(Acoustics::reverbFor(room, 0.0f).wet == 0.0f);
    // A strength not finite is none: an infinite one would ease the Ear's level to NaN for good.
    CHECK(Acoustics::reverbFor(room, std::numeric_limits<float>::infinity()).wet == 0.0f);
    CHECK(Acoustics::reverbFor(room, std::numeric_limits<float>::quiet_NaN()).wet == 0.0f);

    room.meanFreePath = 200.0f;
    CHECK(Acoustics::reverbFor(room, 1.0f).decaySeconds == 6.0f);
    room.meanFreePath = 0.5f;
    CHECK(Acoustics::reverbFor(room, 1.0f).decaySeconds == 0.2f);

    // A leaky room decays sooner and is quieter.
    room.meanFreePath = 10.0f;
    room.enclosure    = 0.6f;
    const Acoustics::Reverb leaky = Acoustics::reverbFor(room, 1.0f);
    CHECK(leaky.decaySeconds < shut.decaySeconds);
    CHECK(leaky.wet < shut.wet);
    CHECK(leaky.wet > 0.0f);
}

TEST("the occlusion rays aim at a source's middle, then either side of it and above and below, across the line of sight") {
    const glm::vec3 ear(1.0f, 2.0f, 3.0f);
    const glm::vec3 source(4.0f, 2.5f, -7.0f);
    const auto targets = Acoustics::occlusionTargets(ear, source, 0.8f);
    CHECK(targets[0] == source);
    const glm::vec3 line = glm::normalize(source - ear);
    for (size_t i = 1; i < Acoustics::OCCLUSION_RAYS; ++i) {
        CHECK_NEAR(glm::length(targets[i] - source), 0.8f, 1e-5f);
        CHECK_NEAR(glm::dot(targets[i] - source, line), 0.0f, 1e-5f);
    }
    // In pairs either way of the source, the pairs at right angles: the first level, the second up and down.
    CHECK_NEAR(targets[1] + targets[2], 2.0f * source, 1e-5f);
    CHECK_NEAR(targets[3] + targets[4], 2.0f * source, 1e-5f);
    CHECK_NEAR(glm::dot(targets[1] - source, targets[3] - source), 0.0f, 1e-5f);
    CHECK_NEAR(targets[1].y, source.y, 1e-5f);
    CHECK(targets[3].y > source.y + 0.7f);

    // At the ear, every one is the source.
    for (const glm::vec3& target : Acoustics::occlusionTargets(source, source, 0.8f)) CHECK(target == source);
}

TEST("an occlusion ray stops short of its target, a target too near is not cast, and one in a wall is pulled halfway back") {
    // A floor at y = 0 and a sound half a meter over it: the target below is in the floor.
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
    // The one below went halfway to the floor: a quarter meter down, and nothing stops the ear's ray to it.
    float lowest = 1.0f;
    for (const glm::vec3& target : targets) lowest = std::min(lowest, target.y);
    CHECK_NEAR(lowest, 0.25f, 1e-4f);
    CHECK(blocked == 0);

    // An ear at the source casts nothing.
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

TEST("no ray is cast from or to a place not finite or too far for a float, and an ear at a place not finite does not listen, keeping its room and asking no voice its occlusion") {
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
            CHECK(!ear.asksOcclusion(0, 1));
        }
        CHECK(ear.reverb().wet == heard.wet);
        CHECK(ear.reverb().decaySeconds == heard.decaySeconds);
        // Back at a place, the first frame listens, however short: the frames before it heard nothing.
        CHECK(listened(ear, 0.001f, true, here, inBox));
    }
    // A radius not finite, or too wide for a float: the middle ray alone is cast.
    for (const float radius : {infinite, 1e30f}) {
        const auto rays = Acoustics::castOcclusionRays(watched, here, glm::vec3(0.0f, 0.5f, -1.0f), radius);
        CHECK(rays[0].cast);
        for (size_t side = 1; side < rays.size(); ++side) CHECK(!rays[side].cast);
    }
    CHECK(strange == 0);
}

TEST("the share of rays stopped is 1 behind a wall, part through a doorway and 0 in the open") {
    const glm::vec3 ear(0.0f);
    const glm::vec3 source(0.0f, 0.0f, -10.0f);
    CHECK(Acoustics::blockedShare(nothing, ear, source, 1.0f) == 0.0f);
    CHECK(Acoustics::blockedShare(Wall{-5.0f}, ear, source, 1.0f) == 1.0f);
    // A doorway as wide as the middle, up and down rays: the two side ones are stopped.
    CHECK_NEAR(Acoustics::blockedShare(Wall{-5.0f, 0.3f}, ear, source, 1.0f), 0.4f, 1e-6f);

    // Each ray the wall stops says where: on the wall, on the line from the ear to its target.
    for (const Acoustics::OcclusionRay& ray : Acoustics::castOcclusionRays(Wall{-5.0f}, ear, source, 1.0f)) {
        REQUIRE(ray.blocked);
        CHECK_NEAR(ray.strike.point.z, -5.0f, 1e-5f);
        const glm::vec3 along = glm::normalize(ray.target - ear);
        CHECK_NEAR(glm::length(glm::cross(along, ray.strike.point - ear)), 0.0f, 1e-4f);
    }
}

TEST("occlusion keeps from all the gain to OCCLUDED_GAIN, and its cutoff falls on a log scale") {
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

TEST("a voice's occlusion eases by the frame the ear last ran, framerate-free, and lands on what was measured once close") {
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

TEST("the ear listens LISTENS_A_SECOND times a second at a frame rate that rate does not divide, and every frame at a slower one") {
    using Acoustics::Ear;
    const auto listensInASecond = [](float framesASecond) {
        Ear ear;
        int listens = 0;
        const auto inOpen = [] { return nothing; };
        const int frames = static_cast<int>(framesASecond);
        for (int frame = 0; frame < 2 * frames; ++frame) {
            const bool now = listened(ear, 1.0f / framesASecond, true, glm::vec3(0.0f), inOpen);
            if (frame >= frames) listens += now ? 1 : 0;
        }
        return listens;
    };
    // 144 frames a second: a listen falls due every 2.4 frames.
    const int fast = listensInASecond(144.0f);
    CHECK(fast >= static_cast<int>(Ear::LISTENS_A_SECOND) - 1);
    CHECK(fast <= static_cast<int>(Ear::LISTENS_A_SECOND) + 1);
    CHECK(listensInASecond(30.0f) == 30);
}

TEST("a frame time that is not a number, infinite or negative moves the ear's clock, its easing and a voice's occlusion by nothing, and it listens on after it") {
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
        int listens = 0;
        for (int i = 0; i < 60; ++i) listens += listened(ear, frame, true, here, inOpen) ? 1 : 0;
        CHECK(listens >= 59);
        CHECK(std::isfinite(ear.reverb().wet));
        ear.update(bad, true, here, 1.0f, inOpen);
        CHECK(ear.easeOcclusion(0.3f, 1.0f) == 0.3f);

        // In a room, its reverb easing in: the step eases it no further.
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

TEST("the ear casts nothing while no shaped sound plays, holds the room it heard, and listens at once when one starts") {
    using Acoustics::Ear;
    const Box  box{{2.0f, 1.5f, 3.0f}};
    const auto inBox = [&box] { return box; };
    // Long enough for the reverb to settle on the room's.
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
    // Far less than a period since the last frame, and still a listen: the first after silence.
    CHECK(listened(ear, 0.001f, true, glm::vec3(0.0f), inOpen));
}

TEST("the ear's window fills from its first slot, renews its oldest rays as it moves, and its reverb eases to the room's and out when it forgets") {
    using Acoustics::Ear;
    const Box  box{{2.0f, 1.5f, 3.0f}};
    const auto inBox  = [&box] { return box; };
    const auto inOpen = [] { return nothing; };
    const float frame = 1.0f / 60.0f;

    Ear ear;
    CHECK(listened(ear, frame, true, glm::vec3(0.0f), inBox));
    REQUIRE(ear.rays().size() == Ear::ROOM_RAYS_PER_LISTEN);
    while (ear.rays().size() < Acoustics::ROOM_WINDOW) ear.update(frame, true, glm::vec3(0.0f), 1.0f, inBox);
    // The room as a whole window of it says, eased to within a hair over a few seconds.
    const std::vector<Acoustics::RoomRay> whole = window(box, glm::vec3(0.0f));
    const Acoustics::Room measured = Acoustics::estimateRoom(whole.data(), whole.size());
    const Acoustics::Reverb room = Acoustics::reverbFor(measured, 1.0f);
    for (int i = 0; i < 600; ++i) ear.update(frame, true, glm::vec3(0.0f), 1.0f, inBox);
    CHECK(ear.reverb().wet == room.wet);
    CHECK(ear.reverb().decaySeconds == room.decaySeconds);

    // Out in the open, far away: a window's worth of listens renews every ray.
    const glm::vec3 away(100.0f, 0.0f, 0.0f);
    size_t listens = 0;
    while (listens < Acoustics::ROOM_WINDOW / Ear::ROOM_RAYS_PER_LISTEN) {
        listens += listened(ear, frame, true, away, inOpen) ? 1 : 0;
    }
    REQUIRE(ear.rays().size() == Acoustics::ROOM_WINDOW);
    for (const Acoustics::RoomRay& ray : ear.rays()) CHECK(ray.path[0] == away);

    // Forgotten part way: the rays go at once, the reverb fades with its decay held, and the next listen fills the window from its first slot.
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
        REQUIRE(ear.rays().size() == Ear::ROOM_RAYS_PER_LISTEN);
        for (size_t slot = 0; slot < Ear::ROOM_RAYS_PER_LISTEN; ++slot) {
            CHECK(ear.rays()[slot].escape == Acoustics::roomDirection(slot));
        }
    }
}

TEST("a voice's occlusion is asked again only as the ear listens: every voice each listen while fewer than OCCLUSION_VOICES_PER_LISTEN play, in turns from that many on") {
    using Acoustics::Ear;
    Ear ear;
    const auto inOpen = [] { return nothing; };
    const glm::vec3 here(0.0f);
    // A frame longer than a listen's period: each one listens.
    const float frame = 0.021f;
    CHECK(!ear.asksOcclusion(0, 1));

    REQUIRE(listened(ear, frame, true, here, inOpen));
    const size_t few = Ear::OCCLUSION_VOICES_PER_LISTEN - 1;
    size_t asked     = 0;
    for (uint64_t key = 0; key < few; ++key) asked += ear.asksOcclusion(key, few) ? 1u : 0u;
    CHECK(asked == few);

    // From that many on, each in its turn: once in as many listens as there are turns, and no more than OCCLUSION_VOICES_PER_LISTEN a listen.
    const size_t voices = 3 * Ear::OCCLUSION_VOICES_PER_LISTEN;
    const size_t turns  = 1 + voices / Ear::OCCLUSION_VOICES_PER_LISTEN;
    std::vector<int> times(voices, 0);
    for (size_t listen = 0; listen < turns; ++listen) {
        REQUIRE(listened(ear, frame, true, here, inOpen));
        size_t now = 0;
        for (uint64_t key = 0; key < voices; ++key) {
            if (!ear.asksOcclusion(key, voices)) continue;
            ++times[key];
            ++now;
        }
        CHECK(now <= Ear::OCCLUSION_VOICES_PER_LISTEN);
    }
    CHECK(std::all_of(times.begin(), times.end(), [](int n) { return n == 1; }));

    // A frame that does not listen asks nothing.
    REQUIRE(!listened(ear, 0.001f, true, here, inOpen));
    CHECK(!ear.asksOcclusion(0, 1));
}
