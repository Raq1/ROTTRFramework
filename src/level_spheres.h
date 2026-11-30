#pragma once
// (v1.1.15) The level around a hair as spheres the hair's own collision takes (hair_ground.cpp); (v1.1.17, from
// hair_level.h) also around the player's cloth, as spheres its own solver takes (cloth_level.cpp): the probes' area and
// the spheres' build are given (Area, Build), the hair's are the defaults below. Pure geometry: no game access (the
// probe is a callback), so the same code also runs in an offline test against a made-up level (tools/level_spheres).
//
// As the cloth's level collision (features.cpp, ClothLevel*) the level is found with line probes, here in two sets
// around the hair's middle (the middle of its outfit's collision capsules: head, neck, shoulders):
// - a grid of downward probes, world-fixed cells kCell apart within kDiskRadius of the middle, from kAbove over it to
//   kBelow under it: the floors, steps, slopes and rocks under the hair; kept per cell (the level does not move) and
//   probed again when older than kStaleMs or when the middle went up or down past the range probed;
// - sideways probes from the middle in kWallDirs directions at kWallLevels heights, kWallLength long: walls; each
//   probed again when the middle moved kWallMove from where it was probed, or when older than kStaleMs (v1.1.16: they
//   had been probed again every tick, the probes' whole budget spent while she stood still).
// Each hit is a point and the surface's normal. A probed point whose neighbour (the next cell; for walls the next
// direction or height) has nothing hit, or a hit under its plane by more than kStep, or a bend that turns away, is an edge
// where the surface drops away (a ledge, a step's lip, a ridge); a step up or a wall's foot is not (a sphere there only
// runs into the solid). Each hit becomes a sphere resting on the surface at its point (sunk kSink), its radius the
// distance to the nearest such edge on its own connected surface (kMinRadius..kMaxRadius; walls kWallRadius at most):
// near an edge a small one, so no sphere reaches past it into the air; on open floor a large one, so few are needed.
// The spheres are taken largest first until every probed point within kReach of the middle lies within kCover of a
// sphere taken (kMaxSpheres at most, the ones nearest the middle kept).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace LevelSpheres {
constexpr float kCell = 10.0f;          // cm between the downward probes
constexpr float kDiskRadius = 65.0f;    // cm: their disk around the middle
constexpr float kAbove = 10.0f;         // cm over the middle they start
constexpr float kBelow = 150.0f;        // cm under it they end
constexpr float kRangeSlack = 20.0f;    // cm the middle may move up or down before a cell is probed again
constexpr int kWallDirs = 12;
constexpr int kWallLevels = 3;
constexpr float kWallLevelStep = 25.0f; // cm between their heights (the middle, 25 and 50 cm under it)
constexpr float kWallLength = 70.0f;
constexpr float kWallRadius = 20.0f;    // cm: a wall hit's sphere
constexpr float kWallMove = 5.0f;       // cm the middle may move before a wall probe is made again
constexpr float kReach = 100.0f;        // cm from the middle: a surface farther gets no sphere
constexpr float kMinRadius = 6.0f, kMaxRadius = 150.0f;
constexpr float kOverhang = 3.0f;       // cm a sphere may reach past an edge that drops away (a bulge under its lip)
constexpr float kCover = 1.0f;          // cm: a probed point this close to a sphere's surface is covered by it
constexpr float kSink = 0.3f;           // cm a sphere's top is under its point
constexpr float kStep = 2.5f;           // cm off a neighbour's plane: an edge
constexpr float kBend = 0.85f;          // the normals' dot under it: an edge
constexpr int kMaxSpheres = 96;
constexpr std::uint64_t kStaleMs = 3000;

struct Hit {
    float p[3];
    float n[3];
};
struct Cell {
    int ix = 0, iy = 0;
    int state = 0;        // 0 not probed, 1 a hit, 2 nothing in range
    Hit hit{};
    std::uint64_t ms = 0;
    float top = 0.0f, bottom = 0.0f;   // the range probed
};
struct Wall {
    int state = 0;        // 0 not probed, 1 a hit, 2 nothing
    Hit hit{};
    std::uint64_t ms = 0;
    float from[3]{};      // where it was probed from
};
struct Sphere {
    std::uint64_t key;    // its cell (or wall slot): a sphere keeps its slot in the hair's list while it stays
    float c[3];
    float r;
};
struct Level {
    std::vector<Cell> cells;
    Wall walls[kWallDirs * kWallLevels];
    int wallCursor = 0;
    int probes = 0, hits = 0;   // all made, for the log
};

inline float Dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline bool Normalize3(float* v) {
    const float l = std::sqrt(Dot3(v, v));
    if (!(l > 1e-6f) || !std::isfinite(l)) return false;
    for (int k = 0; k < 3; ++k) v[k] /= l;
    return true;
}
inline std::uint64_t CellKey(int ix, int iy) {
    return (std::uint64_t(std::uint32_t(ix)) << 32) | std::uint32_t(iy);
}

// (v1.1.17) What one tick probes (ProbeArea): the cells wanted, downward from top to bottom, and the walls, sideways from
// the middle at wallZ's heights, wallLength long. The hair's (ProbeStep): its disk; the cloth's (cloth_level.cpp): the
// cells around its knots.
struct Area {
    float middle[3]{};        // the walls' origin (sideways); the cells nearest it are probed first
    float top = 0.0f, bottom = 0.0f;
    float wallZ[kWallLevels]{};
    float wallLength = kWallLength;
    float keep = kDiskRadius + 2 * kCell;   // cm from the middle (sideways) a cell is kept, wanted or not
};

inline std::uint64_t CellAt(float x, float y) {
    return CellKey(int(std::floor(x / kCell)), int(std::floor(y / kCell)));
}

// The cells whose middle is within radius of the middle (the hair's disk), row by row.
inline void DiskCells(const float middle[3], float radius, std::vector<std::uint64_t>& out) {
    out.clear();
    const int x0 = int(std::floor((middle[0] - radius) / kCell)), x1 = int(std::ceil((middle[0] + radius) / kCell));
    const int y0 = int(std::floor((middle[1] - radius) / kCell)), y1 = int(std::ceil((middle[1] + radius) / kCell));
    for (int ix = x0; ix <= x1; ++ix)
        for (int iy = y0; iy <= y1; ++iy) {
            const float dx = (ix + 0.5f) * kCell - middle[0], dy = (iy + 0.5f) * kCell - middle[1];
            if (dx * dx + dy * dy <= radius * radius) out.push_back(CellKey(ix, iy));
        }
}

// Probes this tick, at most budget of them, the ones needed most first (unprobed or stale cells by distance, then the
// walls due, in turn). None when the level around a still area is known. Cells farther than area.keep from the middle
// are dropped; wanted ones not kept yet are added. probe(from, to, hit) answers whether something was hit (hit: its
// point and normal, any orientation). timeLeft() says whether there is still time this tick. Returns the probes made.
template <class ProbeFn, class TimeFn>
int ProbeArea(Level& level, const Area& area, const std::vector<std::uint64_t>& wanted, std::uint64_t now, int budget,
              ProbeFn probe, TimeFn timeLeft) {
    const float* middle = area.middle;
    const float top = area.top, bottom = area.bottom;
    auto& cells = level.cells;
    cells.erase(std::remove_if(cells.begin(), cells.end(),
                               [&](const Cell& c) {
                                   const float dx = (c.ix + 0.5f) * kCell - middle[0], dy = (c.iy + 0.5f) * kCell - middle[1];
                                   return dx * dx + dy * dy > area.keep * area.keep;
                               }),
                cells.end());
    std::unordered_map<std::uint64_t, int> index;
    for (int i = 0; i < int(cells.size()); ++i) index[CellKey(cells[i].ix, cells[i].iy)] = i;
    for (const std::uint64_t key : wanted) {
        if (index.count(key)) continue;
        Cell c;
        c.ix = int(std::int32_t(std::uint32_t(key >> 32))), c.iy = int(std::int32_t(std::uint32_t(key)));
        index[key] = int(cells.size());
        cells.push_back(c);
    }
    // the cells to probe, nearest first
    std::vector<std::pair<float, int>> due;
    for (int i = 0; i < int(cells.size()); ++i) {
        const Cell& c = cells[i];
        const bool need = c.state == 0 || now - c.ms > kStaleMs || top > c.top + kRangeSlack || bottom < c.bottom - kRangeSlack;
        if (!need) continue;
        const float dx = (c.ix + 0.5f) * kCell - middle[0], dy = (c.iy + 0.5f) * kCell - middle[1];
        due.push_back({dx * dx + dy * dy + (c.state == 0 ? 0.0f : 1e6f), i});   // (never probed first)
    }
    std::sort(due.begin(), due.end());
    int made = 0;
    for (const auto& d : due) {
        if (made >= budget || !timeLeft()) break;
        Cell& c = cells[d.second];
        const float x = (c.ix + 0.5f) * kCell, y = (c.iy + 0.5f) * kCell;
        const float from[3] = {x, y, top}, to[3] = {x, y, bottom};
        Hit h{};
        ++made, ++level.probes;
        c.ms = now, c.top = top, c.bottom = bottom;
        if (probe(from, to, h) && h.p[2] <= top + 1.0f && h.p[2] >= bottom - 1.0f) {
            if (!Normalize3(h.n)) h.n[0] = h.n[1] = 0.0f, h.n[2] = 1.0f;
            if (h.n[2] < 0.0f)
                for (float& v : h.n) v = -v;   // (facing the probe: up)
            c.hit = h;
            c.state = 1;
            ++level.hits;
        } else {
            c.state = 2;
        }
    }
    // the walls due, in turn
    constexpr int kWallSlots = kWallDirs * kWallLevels;
    const int first = level.wallCursor;
    for (int k = 0; k < kWallSlots; ++k) {
        const int slot = (first + k) % kWallSlots;
        Wall& w = level.walls[slot];
        const float from[3] = {middle[0], middle[1], area.wallZ[slot / kWallDirs]};
        const float moved[3] = {from[0] - w.from[0], from[1] - w.from[1], from[2] - w.from[2]};
        if (w.state != 0 && now - w.ms <= kStaleMs && Dot3(moved, moved) <= kWallMove * kWallMove) continue;
        if (made >= budget || !timeLeft()) break;
        level.wallCursor = (slot + 1) % kWallSlots;
        w.ms = now;
        for (int i = 0; i < 3; ++i) w.from[i] = from[i];
        const float a = 6.2831853f * float(slot % kWallDirs) / float(kWallDirs);
        const float dir[3] = {std::cos(a), std::sin(a), 0.0f};
        const float to[3] = {from[0] + dir[0] * area.wallLength, from[1] + dir[1] * area.wallLength, from[2]};
        Hit h{};
        ++made, ++level.probes;
        if (probe(from, to, h)) {
            if (!Normalize3(h.n)) h.n[0] = -dir[0], h.n[1] = -dir[1], h.n[2] = 0.0f;
            if (Dot3(h.n, dir) > 0.0f)
                for (float& v : h.n) v = -v;   // (facing the probe)
            w.hit = h;
            w.state = 1;
            ++level.hits;
        } else {
            w.state = 2;
        }
    }
    return made;
}

// The hair's area: the disk of kDiskRadius around its middle, from kAbove over it to kBelow under it; the walls at the
// middle's height and kWallLevelStep, 2 x kWallLevelStep under it, kWallLength long.
template <class ProbeFn, class TimeFn>
int ProbeStep(Level& level, const float middle[3], std::uint64_t now, int budget, ProbeFn probe, TimeFn timeLeft) {
    Area area;
    for (int k = 0; k < 3; ++k) area.middle[k] = middle[k];
    area.top = middle[2] + kAbove, area.bottom = middle[2] - kBelow;
    for (int k = 0; k < kWallLevels; ++k) area.wallZ[k] = middle[2] - kWallLevelStep * float(k);
    std::vector<std::uint64_t> wanted;
    DiskCells(middle, kDiskRadius, wanted);
    return ProbeArea(level, area, wanted, now, budget, probe, timeLeft);
}

// Two probed points on one surface: their offset against the first's plane and their normals' bend.
// 0 the same surface (continuous), 1 an edge where the surface drops away from the first (convex: a ledge, a lip, a
// ridge; a sphere there could reach past it), 2 one where it rises (concave: a step up, a wall's foot; a sphere there
// only runs into the solid).
inline int Join(const Hit& a, const Hit& b) {
    const float d[3] = {b.p[0] - a.p[0], b.p[1] - a.p[1], b.p[2] - a.p[2]};
    const float off = Dot3(d, a.n);
    if (off < -kStep) return 1;
    if (off > kStep) return 2;
    if (Dot3(a.n, b.n) >= kBend) return 0;
    const float turn[3] = {b.n[0] - a.n[0], b.n[1] - a.n[1], b.n[2] - a.n[2]};
    return Dot3(turn, d) > 0.0f ? 1 : 2;
}

// Hits on a grid (the downward cells, or the walls' directions x heights) and their neighbours: each one's radius, the
// distance to the nearest edge that drops away on its own connected surface, less half the spacing (kMinRadius on such an
// edge, at most cap). neighbours(i, nb): 4 indices (-1 none or not probed; -2 a neighbour with nothing hit, an edge that
// drops away).
template <class NeighboursFn>
void Radii(const std::vector<const Hit*>& hits, NeighboursFn neighbours, float spacing, float cap, std::vector<float>& r) {
    const int n = int(hits.size());
    std::vector<int> component(n, -1);
    std::vector<char> edge(n, 0);
    for (int i = 0; i < n; ++i) {
        if (!hits[i]) continue;
        int nb[4];
        neighbours(i, nb);
        for (const int j : nb) {
            if (j == -2) edge[i] = 1;
            else if (j >= 0 && hits[j] && Join(*hits[i], *hits[j]) == 1) edge[i] = 1;
        }
    }
    int components = 0;
    std::vector<int> stack;
    for (int i = 0; i < n; ++i) {   // the connected surfaces (continuous both ways)
        if (!hits[i] || component[i] >= 0) continue;
        component[i] = components;
        stack.assign(1, i);
        while (!stack.empty()) {
            const int k = stack.back();
            stack.pop_back();
            int nb[4];
            neighbours(k, nb);
            for (const int j : nb)
                if (j >= 0 && hits[j] && component[j] < 0 && Join(*hits[k], *hits[j]) == 0 && Join(*hits[j], *hits[k]) == 0) {
                    component[j] = components;
                    stack.push_back(j);
                }
        }
        ++components;
    }
    r.assign(n, cap);
    for (int i = 0; i < n; ++i) {
        if (!hits[i]) continue;
        if (edge[i]) {
            r[i] = std::max(kMinRadius, 0.5f * spacing + kOverhang);
            continue;
        }
        float best = cap;
        for (int e = 0; e < n; ++e) {
            if (!edge[e] || component[e] != component[i]) continue;
            const float d[3] = {hits[e]->p[0] - hits[i]->p[0], hits[e]->p[1] - hits[i]->p[1], hits[e]->p[2] - hits[i]->p[2]};
            best = std::min(best, std::sqrt(Dot3(d, d)) + 0.5f * spacing + kOverhang);   // (the edge half a step past it)
        }
        r[i] = std::clamp(best, kMinRadius, cap);
    }
}

// (v1.1.17) How the spheres are built: around which middle, how far, the walls' grid, how many, and grow: cm added to
// every sphere's radius at the end, its top that much over the surface (less kSink; the cloth's clearance).
struct Build {
    float middle[3]{};
    float reach = kReach;
    float wallSpacing = kWallLevelStep;   // the walls' heights apart
    float wallRadius = kWallRadius;
    int maxSpheres = kMaxSpheres;
    float grow = 0.0f;
};

// The spheres for the level as probed (see the top of this file).
inline void BuildSpheres(const Level& level, const Build& build, std::vector<Sphere>& out) {
    out.clear();
    const float* middle = build.middle;
    const int maxSpheres = build.maxSpheres;
    struct Candidate {
        Hit hit;
        float r;
        std::uint64_t key;
        float spacing;   // its grid's: its coverage is asked at its point and half of it around
    };
    std::vector<Candidate> candidates;
    auto within = [&](const Hit& h) {
        const float m[3] = {h.p[0] - middle[0], h.p[1] - middle[1], h.p[2] - middle[2]};
        return Dot3(m, m) <= build.reach * build.reach;
    };
    // the downward cells
    const auto& cells = level.cells;
    std::unordered_map<std::uint64_t, int> index;
    for (int i = 0; i < int(cells.size()); ++i)
        if (cells[i].state != 0) index[CellKey(cells[i].ix, cells[i].iy)] = i;
    std::vector<const Hit*> hits(cells.size(), nullptr);
    for (int i = 0; i < int(cells.size()); ++i)
        if (cells[i].state == 1) hits[i] = &cells[i].hit;
    std::vector<float> radius;
    Radii(hits,
          [&](int i, int nb[4]) {
              const int o[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
              for (int k = 0; k < 4; ++k) {
                  const auto it = index.find(CellKey(cells[i].ix + o[k][0], cells[i].iy + o[k][1]));
                  nb[k] = it == index.end() || cells[it->second].state == 2 ? -2 : it->second;   // (not probed: maybe a drop)
              }
          },
          kCell, kMaxRadius, radius);
    for (int i = 0; i < int(cells.size()); ++i)
        if (hits[i] && within(*hits[i])) candidates.push_back({*hits[i], radius[i], CellKey(cells[i].ix, cells[i].iy), kCell});
    // the walls: their directions x heights as a grid
    constexpr int kWallSlots = kWallDirs * kWallLevels;
    std::vector<const Hit*> wallHits(kWallSlots, nullptr);
    for (int s = 0; s < kWallSlots; ++s)
        if (level.walls[s].state == 1) wallHits[s] = &level.walls[s].hit;
    Radii(wallHits,
          [&](int s, int nb[4]) {
              const int dir = s % kWallDirs, lv = s / kWallDirs;
              const int around[4][2] = {
                  {(dir + 1) % kWallDirs, lv}, {(dir + kWallDirs - 1) % kWallDirs, lv}, {dir, lv - 1}, {dir, lv + 1}};
              for (int k = 0; k < 4; ++k) {
                  if (around[k][1] < 0 || around[k][1] >= kWallLevels) {
                      nb[k] = -2;   // (over the highest or under the lowest: not probed, maybe where it ends)
                      continue;
                  }
                  const int slot = around[k][1] * kWallDirs + around[k][0];
                  nb[k] = level.walls[slot].state == 1 ? slot : -2;   // (nothing, or not probed yet: maybe where it ends)
              }
          },
          build.wallSpacing, build.wallRadius, radius);
    for (int s = 0; s < kWallSlots; ++s)
        if (wallHits[s] && within(*wallHits[s]))
            candidates.push_back({*wallHits[s], radius[s], (std::uint64_t(1) << 63) | std::uint64_t(s), build.wallSpacing});
    // largest first, each taken unless the spheres already taken cover its point and four points half its grid's spacing
    // around it on its plane (the surface between the probes: a dip between two spheres counts)
    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) { return a.r > b.r; });
    auto coveredAt = [&](const float* q) {
        for (const Sphere& s : out) {
            const float d[3] = {q[0] - s.c[0], q[1] - s.c[1], q[2] - s.c[2]};
            if (std::sqrt(Dot3(d, d)) - s.r <= kCover) return true;
        }
        return false;
    };
    for (const Candidate& c : candidates) {
        const float* n = c.hit.n;
        float t1[3] = {n[2], 0.0f, -n[0]};   // (n x y)
        if (!Normalize3(t1)) t1[0] = 1.0f, t1[1] = 0.0f, t1[2] = 0.0f;
        const float t2[3] = {n[1] * t1[2] - n[2] * t1[1], n[2] * t1[0] - n[0] * t1[2], n[0] * t1[1] - n[1] * t1[0]};
        bool covered = coveredAt(c.hit.p);
        for (int k = 0; k < 4 && covered; ++k) {
            const float* t = k < 2 ? t1 : t2;
            const float f = (k & 1 ? -0.5f : 0.5f) * c.spacing;
            const float q[3] = {c.hit.p[0] + t[0] * f, c.hit.p[1] + t[1] * f, c.hit.p[2] + t[2] * f};
            covered = coveredAt(q);
        }
        if (covered) continue;
        Sphere s;
        s.key = c.key;
        s.r = c.r;
        for (int k = 0; k < 3; ++k) s.c[k] = c.hit.p[k] - c.hit.n[k] * (c.r + kSink);
        out.push_back(s);
    }
    if (int(out.size()) > maxSpheres) {   // the ones nearest the middle
        auto gap = [&](const Sphere& s) {
            const float d[3] = {s.c[0] - middle[0], s.c[1] - middle[1], s.c[2] - middle[2]};
            return std::sqrt(Dot3(d, d)) - s.r;
        };
        std::sort(out.begin(), out.end(), [&](const Sphere& a, const Sphere& b) { return gap(a) < gap(b); });
        out.resize(std::size_t(maxSpheres));
    }
    if (build.grow != 0.0f)
        for (Sphere& s : out) s.r += build.grow;
}
// The hair's: around its middle, kReach, kMaxSpheres (or maxSpheres), no growth.
inline void BuildSpheres(const Level& level, const float middle[3], std::vector<Sphere>& out, int maxSpheres = kMaxSpheres) {
    Build build;
    for (int k = 0; k < 3; ++k) build.middle[k] = middle[k];
    build.maxSpheres = maxSpheres;
    BuildSpheres(level, build, out);
}

// (v1.1.17) How far a sphere's surface is from a box (a cloth state's knots): negative when they overlap.
inline float BoxGap(const float lo[3], const float hi[3], const Sphere& s) {
    float d2 = 0.0f;
    for (int k = 0; k < 3; ++k) {
        const float d = s.c[k] < lo[k] ? lo[k] - s.c[k] : (s.c[k] > hi[k] ? s.c[k] - hi[k] : 0.0f);
        d2 += d * d;
    }
    return std::sqrt(d2) - s.r;
}

// (v1.1.17) The area around points (the cloth's free knots, xyz after xyz) and the build for it: the cells within reach
// (sideways, a square of cells) of a cell with a point in it, probed downward from above over the highest point to below
// under the lowest; the walls sideways from the points' middle at their top, their bottom (10 cm up) and between, their
// half width + 30 cm long (40..160); a cell kept while within the half width + reach + 2 cells of the middle. The build:
// around the same middle, everything probed within reach, the walls' heights apart, maxSpheres, grow. Returns the
// points' half width (sideways; negative: no points).
inline float AreaAround(const std::vector<float>& xyz, float reach, float above, float below, float grow, int maxSpheres,
                        std::vector<std::uint64_t>& wanted, Area& area, Build& build) {
    const std::size_t n = xyz.size() / 3;
    wanted.clear();
    if (!n) return -1.0f;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    std::vector<std::uint64_t> pointCells;
    pointCells.reserve(n);
    for (std::size_t i = 0; i < n; ++i) {
        const float* p = &xyz[i * 3];
        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
        pointCells.push_back(CellAt(p[0], p[1]));
    }
    std::sort(pointCells.begin(), pointCells.end());
    pointCells.erase(std::unique(pointCells.begin(), pointCells.end()), pointCells.end());
    const int around = int(std::ceil(reach / kCell));
    for (const std::uint64_t key : pointCells) {
        const int ix = int(std::int32_t(std::uint32_t(key >> 32))), iy = int(std::int32_t(std::uint32_t(key)));
        for (int dx = -around; dx <= around; ++dx)
            for (int dy = -around; dy <= around; ++dy) wanted.push_back(CellKey(ix + dx, iy + dy));
    }
    std::sort(wanted.begin(), wanted.end());
    wanted.erase(std::unique(wanted.begin(), wanted.end()), wanted.end());
    const float halfX = 0.5f * (hi[0] - lo[0]), halfY = 0.5f * (hi[1] - lo[1]);
    const float halfWidth = std::sqrt(halfX * halfX + halfY * halfY);
    for (int k = 0; k < 3; ++k) area.middle[k] = build.middle[k] = 0.5f * (lo[k] + hi[k]);
    area.top = hi[2] + above;
    area.bottom = lo[2] - below;
    const float wallHigh = hi[2], wallLow = std::min(lo[2] + 10.0f, hi[2]);
    area.wallZ[0] = wallHigh;
    area.wallZ[1] = 0.5f * (wallHigh + wallLow);
    area.wallZ[2] = wallLow;
    area.wallLength = std::clamp(halfWidth + 30.0f, 40.0f, 160.0f);
    area.keep = halfWidth + reach + 2.0f * kCell;
    build.reach = area.keep + (hi[2] - lo[2]) + above + below;
    build.wallSpacing = std::max(5.0f, 0.5f * (wallHigh - wallLow));
    build.wallRadius = kWallRadius;
    build.maxSpheres = maxSpheres;
    build.grow = grow;
    return halfWidth;
}
}  // namespace LevelSpheres
