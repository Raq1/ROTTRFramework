// level_spheres.h against a made-up level of solid boxes. Checked: (1) the spheres reach no farther than 3 cm into the open
// air (past the ledge, over the step, above the rock, out of the wall); (2) on the floors the hair can reach, the spheres'
// top under the real surface (how far a strand can sink before it is pushed back): its worst and its 95th percentile;
// (3) the budget.
#include "level_spheres.h"
#include <cstdio>
#include <array>
#include <initializer_list>
#include <vector>
struct Box { float lo[3], hi[3]; };
const Box kSolids[] = {
    {{-1000, -1000, -1000}, {20, 1000, -80}},    // the lower floor (past the ledge at x 20)
    {{20, -1000, -1000}, {70, 1000, 0}},         // the upper floor
    {{70, -1000, -1000}, {1000, 1000, 10}},      // a step 10 cm up at x 70
    {{-1000, 45, -1000}, {1000, 1000, 1000}},    // a wall at y 45
    {{40, -40, 0}, {60, -20, 15}},               // a rock on the upper floor
};
bool Inside(const float* p) {
    for (const Box& b : kSolids)
        if (p[0] > b.lo[0] && p[0] < b.hi[0] && p[1] > b.lo[1] && p[1] < b.hi[1] && p[2] > b.lo[2] && p[2] < b.hi[2]) return true;
    return false;
}
float DistanceToSolids(const float* p) {
    float best = 1e9f;
    for (const Box& b : kSolids) {
        float d2 = 0;
        for (int k = 0; k < 3; ++k) { const float v = std::max({b.lo[k] - p[k], 0.0f, p[k] - b.hi[k]}); d2 += v * v; }
        best = std::min(best, std::sqrt(d2));
    }
    return best;
}
// the segment's first entry into a box (slabs), the normal of the face it enters by (a start inside a box: not that box)
bool Probe(const float* from, const float* to, LevelSpheres::Hit& hit) {
    float bestT = 2.0f;
    for (const Box& b : kSolids) {
        float t0 = 0.0f, t1 = 1.0f; int axis = -1; float sign = 0;
        bool ok = true;
        for (int k = 0; k < 3 && ok; ++k) {
            const float d = to[k] - from[k];
            if (std::fabs(d) < 1e-9f) { if (from[k] <= b.lo[k] || from[k] >= b.hi[k]) ok = false; continue; }
            float ta = (b.lo[k] - from[k]) / d, tb = (b.hi[k] - from[k]) / d; float s = -1.0f;
            if (ta > tb) std::swap(ta, tb), s = 1.0f;
            if (ta > t0) t0 = ta, axis = k, sign = s;
            t1 = std::min(t1, tb);
            if (t0 > t1) ok = false;
        }
        if (!ok || axis < 0 || t0 >= bestT) continue;
        bestT = t0;
        for (int k = 0; k < 3; ++k) hit.p[k] = from[k] + (to[k] - from[k]) * t0, hit.n[k] = 0.0f;
        hit.n[axis] = sign;
    }
    return bestT <= 1.0f;
}
int Run(const float middle[3], const char* name) {
    LevelSpheres::Level level;
    std::uint64_t now = 1000;
    int probes = 0;
    for (int tick = 0; tick < 14; ++tick, now += 16) probes += LevelSpheres::ProbeStep(level, middle, now, 24, Probe, [] { return true; });
    std::vector<LevelSpheres::Sphere> spheres, all;
    LevelSpheres::BuildSpheres(level, middle, spheres);
    LevelSpheres::BuildSpheres(level, middle, all, 100000);
    int hits = 0, misses = 0, walls = 0;
    for (const auto& c : level.cells) hits += c.state == 1, misses += c.state == 2;
    for (const auto& w : level.walls) walls += w.state == 1;
    float rmin = 1e9f, rmax = 0;
    for (const auto& s : spheres) rmin = std::min(rmin, s.r), rmax = std::max(rmax, s.r);
    std::printf("%s: %d probes, %zu cells (%d hits, %d over nothing), %d wall hits -> %zu spheres (%zu without the cap; "
                "radius %.0f..%.0f cm)\n", name, probes, level.cells.size(), hits, misses, walls, spheres.size(), all.size(),
                rmin, rmax);
    int failures = 0;
    // 1. open air
    float worstAir = 0.0f, at[3] = {};
    for (float x = -30; x <= 90; x += 2) for (float y = -60; y <= 44; y += 2) for (float z = -78; z <= 80; z += 2) {
        const float p[3] = {x, y, z};
        const float dx = x - middle[0], dy = y - middle[1], dz = z - middle[2];
        if (dx * dx + dy * dy + dz * dz > 90 * 90 || Inside(p) || DistanceToSolids(p) < 3.0f) continue;
        for (const auto& s : spheres) {
            const float d[3] = {p[0] - s.c[0], p[1] - s.c[1], p[2] - s.c[2]};
            const float depth = s.r - std::sqrt(LevelSpheres::Dot3(d, d));
            if (depth > worstAir) worstAir = depth, at[0] = x, at[1] = y, at[2] = z;
        }
    }
    std::printf("   open air 3 cm or more from the level: deepest inside a sphere %.2f cm", worstAir);
    if (worstAir > 0.0f) std::printf(" at (%.0f, %.0f, %.0f)", at[0], at[1], at[2]), ++failures;
    std::printf("\n");
    // 2. the dip under the tops within 50 cm of the middle (3 cm or more from their edges)
    struct Top { float x0, x1, y0, y1, z; };
    std::vector<float> dips, nearDips;
    float worstFar = 0.0f, farAt[3] = {};
    int open = 0;
    for (const Top& t : {Top{23, 67, -57, 42, 0}, Top{43, 57, -37, -23, 15}, Top{73, 90, -57, 42, 10}})
        for (float x = t.x0; x <= t.x1; x += 1) for (float y = t.y0; y <= t.y1; y += 1) {
            const float dx = x - middle[0], dy = y - middle[1];
            if (dx * dx + dy * dy > 50 * 50 || (t.z - middle[2]) * (t.z - middle[2]) + dx * dx + dy * dy > LevelSpheres::kReach * LevelSpheres::kReach) continue;
            if (t.z == 0 && x > 37 && x < 63 && y > -43 && y < -17) continue;   // (under the rock)
            float top = -1e9f;   // the spheres' highest point over (x, y)
            for (const auto& s : spheres) {
                const float h = s.r * s.r - (x - s.c[0]) * (x - s.c[0]) - (y - s.c[1]) * (y - s.c[1]);
                if (h > 0) top = std::max(top, s.c[2] + std::sqrt(h));
            }
            if (top < t.z - 20.0f) { ++open; continue; }
            // its distance to the nearest edge that drops away (the ledge, the rock's top edges, the step's lip)
            const float edge = t.z == 0 ? x - 20 : (t.z == 10 ? x - 70 : std::min({x - 40, 60 - x, y + 40, -20 - y}));
            (edge <= 10.0f ? nearDips : dips).push_back(std::max(0.0f, t.z - top));
            if (edge > 10.0f && t.z - top > worstFar) worstFar = t.z - top, farAt[0] = x, farAt[1] = y, farAt[2] = std::sqrt(dx * dx + dy * dy);
        }
    std::sort(dips.begin(), dips.end());
    std::sort(nearDips.begin(), nearDips.end());
    const float worst = dips.empty() ? 0 : dips.back(), p95 = dips.empty() ? 0 : dips[dips.size() * 95 / 100];
    const float nearWorst = nearDips.empty() ? 0 : nearDips.back();
    std::printf("   the floors within 50 cm, 10 cm or more from an edge (%zu points): the spheres' top under them at most "
                "%.2f cm, 95%% within %.2f cm; within 10 cm of one (%zu): at most %.2f cm; %d points with nothing under them\n",
                dips.size(), worst, p95, nearDips.size(), nearWorst, open);
    std::printf("   (the worst away from the edges at %.0f, %.0f: %.0f cm from the middle)\n", farAt[0], farAt[1], farAt[2]);
    if (open > 0 || worst > 2.0f || p95 > 1.5f || nearWorst > 5.0f) ++failures;
    if (spheres.size() > LevelSpheres::kMaxSpheres) ++failures;
    // 4. (v1.1.16) the probes over time: while the middle sways within kWallMove for a second, no wall and no cell probed
    // before is probed again (only cells new to the disk's rim); the walls all again when it moves 8 cm (and the cells
    // that came into the disk); every one again once older than kStaleMs
    {
        constexpr int kWallSlots = LevelSpheres::kWallDirs * LevelSpheres::kWallLevels;
        LevelSpheres::Level again = level;
        std::uint64_t t = now;
        int still = 0, again1 = 0, moved = 0, wallsMoved = 0, stale = 0;
        for (int tick = 0; tick < 60; ++tick, t += 16) {
            const float sway[3] = {middle[0] + 1.5f * std::sin(tick * 0.3f), middle[1] + 1.0f * std::cos(tick * 0.5f),
                                   middle[2] + 1.0f * std::cos(tick * 0.2f)};
            still += LevelSpheres::ProbeStep(again, sway, t, 24, Probe, [] { return true; });
        }
        for (int i = 0; i < LevelSpheres::kWallDirs * LevelSpheres::kWallLevels; ++i) again1 += again.walls[i].ms != level.walls[i].ms;
        for (const auto& c : again.cells)
            for (const auto& o : level.cells) again1 += o.ix == c.ix && o.iy == c.iy && o.state != 0 && c.ms != o.ms;
        const float step[3] = {middle[0] + 8.0f, middle[1], middle[2]};
        for (int tick = 0; tick < 4; ++tick, t += 16) moved += LevelSpheres::ProbeStep(again, step, t, 24, Probe, [] { return true; });
        for (const auto& w : again.walls) wallsMoved += w.from[0] == step[0];
        t += LevelSpheres::kStaleMs + 1;
        for (int tick = 0; tick < 14; ++tick, t += 16) stale += LevelSpheres::ProbeStep(again, step, t, 24, Probe, [] { return true; });
        std::printf("   probes: %d in a second swaying 1.5 cm (%d of them again), %d after moving 8 cm (the walls %d of %d again), "
                    "%d of %d once older than %llu ms\n", still, again1, moved, wallsMoved, kWallSlots, stale,
                    int(again.cells.size()) + kWallSlots, (unsigned long long)LevelSpheres::kStaleMs);
        if (again1 != 0 || still > 20 || wallsMoved != kWallSlots || stale != int(again.cells.size()) + kWallSlots) ++failures;
    }
    return failures;
}
// (v1.1.17) The cloth's (cloth_level.cpp, its constants copied here): strips of knots (each its own state) lying or
// hanging kClearance off the level; the area around them, the spheres grown by kClearance, each strip given the ones
// within kNear of its box. Checked: (1) open air kClearance + kOverhang + 1 cm or more from the level is inside no
// sphere; (2) the knots resting kClearance off a floor, 10 cm or more from an edge, pushed at most 0.5 cm; (3) the
// floors under the cloth, 10 cm or more from an edge: the spheres' top at most 2 cm under kClearance - kSink (how far a
// knot sinks before it is pushed back); (4) standing (the hem 50 cm over the floor): no strip given a floor's sphere (a
// wall within kNear is given).
constexpr float kClothReach = 25.0f, kClothAbove = 20.0f, kClothBelow = 60.0f, kClearance = 6.0f, kNear = 15.0f;
constexpr int kClothMaxSpheres = 384;
float SurfaceUnder(float x, float y, float from) {
    const float a[3] = {x, y, from}, b[3] = {x, y, -500.0f};
    LevelSpheres::Hit h{};
    return Probe(a, b, h) ? h.p[2] : -500.0f;
}
int RunCloth(bool standing, const char* name) {
    const float middle[2] = {40.0f, 12.0f};
    std::vector<std::vector<std::array<float, 3>>> strips;
    for (int s = 0; s < 8; ++s) {
        std::vector<std::array<float, 3>> knots;
        const float a = 6.2831853f * (s + 0.25f) / 8.0f;
        for (int k = 0; k < 7; ++k) {
            if (standing) {   // hanging from the hips, around them
                knots.push_back({middle[0] + 14.0f * std::cos(a), middle[1] + 14.0f * std::sin(a), 95.0f - 7.5f * k});
                continue;
            }
            float x = middle[0] + (10.0f + 7.0f * k) * std::cos(a), y = std::min(middle[1] + (10.0f + 7.0f * k) * std::sin(a), 38.0f);
            float z;
            if (x < 20.0f) {   // over the ledge: hanging down its face, kClearance out from it
                z = -(20.0f - x) * 1.5f;
                x = 20.0f - kClearance;
            } else {
                z = SurfaceUnder(x, y, 100.0f) + kClearance;
            }
            knots.push_back({x, y, z});
        }
        strips.push_back(knots);
    }
    std::vector<float> points;
    for (const auto& strip : strips)
        for (const auto& p : strip) points.insert(points.end(), p.begin(), p.end());
    LevelSpheres::Level level;
    LevelSpheres::Area area;
    LevelSpheres::Build build;
    std::vector<std::uint64_t> wanted;
    const float halfWidth = LevelSpheres::AreaAround(points, kClothReach, kClothAbove, kClothBelow, kClearance, kClothMaxSpheres,
                                                     wanted, area, build);
    int probes = 0;
    std::uint64_t now = 1000;
    for (int tick = 0; tick < 20; ++tick, now += 16)
        probes += LevelSpheres::ProbeArea(level, area, wanted, now, 64, Probe, [] { return true; });
    std::vector<LevelSpheres::Sphere> spheres;
    LevelSpheres::BuildSpheres(level, build, spheres);
    int given = 0, givenMost = 0, floorGiven = 0;
    for (const auto& strip : strips) {
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
        for (const auto& p : strip)
            for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
        int n = 0;
        for (const auto& s : spheres) {
            const bool near = LevelSpheres::BoxGap(lo, hi, s) < kNear;
            n += near;
            floorGiven += near && (s.key >> 63) == 0;   // (a floor cell's, not a wall's)
        }
        given += n > 0;
        givenMost = std::max(givenMost, n);
    }
    std::printf("cloth, %s: %zu knots %.0f cm wide, %zu cells wanted, %d probes -> %zu spheres; %d of %zu strips given "
                "some (at most %d; %d floor spheres given in all)\n", name, points.size() / 3, 2 * halfWidth,
                wanted.size(), probes, spheres.size(), given, strips.size(), givenMost, floorGiven);
    int failures = 0;
    auto depthAt = [&](const float* p) {
        float worst = -1e9f;
        for (const auto& s : spheres) {
            const float d[3] = {p[0] - s.c[0], p[1] - s.c[1], p[2] - s.c[2]};
            worst = std::max(worst, s.r - std::sqrt(LevelSpheres::Dot3(d, d)));
        }
        return worst;
    };
    if (standing) {
        if (floorGiven != 0) ++failures;
        return failures;
    }
    // 1. open air
    const float airGap = kClearance + LevelSpheres::kOverhang + 1.0f;
    float worstAir = 0.0f;
    for (float x = -40; x <= 110; x += 2) for (float y = -60; y <= 44; y += 2) for (float z = -90; z <= 60; z += 2) {
        const float p[3] = {x, y, z};
        if (Inside(p) || DistanceToSolids(p) < airGap) continue;
        worstAir = std::max(worstAir, depthAt(p));
    }
    std::printf("   open air %.0f cm or more from the level: deepest inside a sphere %.2f cm\n", airGap, worstAir);
    if (worstAir > 0.0f) ++failures;
    // 2. the knots resting on the floors, away from the edges (the ledge at x 20, the step at 70, the rock, the wall)
    auto edgeDistance = [](float x, float y) {
        return std::min({std::fabs(x - 20.0f), std::fabs(x - 70.0f), std::fabs(45.0f - y),
                         (x > 30 && x < 70 && y > -50 && y < -10) ? 0.0f : 100.0f});
    };
    float worstPush = 0.0f;
    for (const auto& strip : strips)
        for (const auto& p : strip)
            if (p[0] > 20.0f && edgeDistance(p[0], p[1]) >= 10.0f) worstPush = std::max(worstPush, depthAt(p.data()));
    // 3. the floors under the cloth, away from the edges
    std::vector<float> gaps;
    for (float x = 20; x <= 70; x += 1) for (float y = -10; y <= 40; y += 1) {
        if (edgeDistance(x, y) < 10.0f) continue;
        bool under = false;
        for (std::size_t i = 0; i < points.size() / 3 && !under; ++i) {
            const float dx = points[i * 3] - x, dy = points[i * 3 + 1] - y;
            under = dx * dx + dy * dy <= 15.0f * 15.0f;
        }
        if (!under) continue;
        float top = -1e9f;
        for (const auto& s : spheres) {
            const float dx = x - s.c[0], dy = y - s.c[1], h2 = s.r * s.r - dx * dx - dy * dy;
            if (h2 > 0) top = std::max(top, s.c[2] + std::sqrt(h2));
        }
        gaps.push_back((kClearance - LevelSpheres::kSink) - (top - SurfaceUnder(x, y, 100.0f)));
    }
    std::sort(gaps.begin(), gaps.end());
    const float worstGap = gaps.empty() ? 0.0f : gaps.back(), p95 = gaps.empty() ? 0.0f : gaps[gaps.size() * 95 / 100];
    std::printf("   the knots resting %.0f cm off a floor (away from edges): pushed at most %.2f cm; the floors under the "
                "cloth (%zu points): the spheres' top under %.1f cm at most %.2f cm, 95%% within %.2f cm\n",
                kClearance, worstPush, gaps.size(), kClearance - LevelSpheres::kSink, worstGap, p95);
    if (worstPush > 0.5f || worstGap > 2.0f || spheres.size() > std::size_t(kClothMaxSpheres)) ++failures;
    return failures;
}
int main() {
    int failures = 0;
    failures += RunCloth(false, "a skirt of strips lying by the ledge, the rock and the wall");
    failures += RunCloth(true, "standing (the hem 50 cm over the floor)");
    const float byLedge[3] = {30.0f, 0.0f, 20.0f}, onFloor[3] = {45.0f, 10.0f, 15.0f}, high[3] = {35.0f, 0.0f, 150.0f};
    failures += Run(byLedge, "lying by the ledge");
    failures += Run(onFloor, "lying by the rock and the wall");
    failures += Run(high, "standing (the floor out of reach)");
    std::printf("%s\n", failures ? "PROBLEMS" : "ALL GOOD");
    return failures;
}
