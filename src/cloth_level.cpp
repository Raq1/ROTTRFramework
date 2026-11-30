// (v1.1.17) The player's cloth against the level inside the cloth's own solver (cloth_level.h).
#include "cloth_level.h"

#include "level_spheres.h"
#include "log.h"

#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace ClothLevel {
namespace {
// cdc::ClothState (TR2 PDB, the Steam exe checked; ClothState::Simulate 0x176CB0 runs SimulateStep 0x176D70 iterations x
// sub-steps times): knots +0x20 (0x80 each: position +0x30, on a bone (inverse mass zero) +0x78, corrupted +0x79), their
// count +0x3C; collision primitives +0x30 (0xA0 each), their count +0x44. SimulateStep runs every primitive's velocity
// pass once (+0x91: 0 ApplyCollisionVelocity, Steam 0x16FB60; 1 against the strips' segments; else none), then its
// position pass (ApplyCollisionPosition, 0x16F610) after every constraint pass; both switch on the type, +0x90. Type 0,
// a sphere: centre +0x00, its velocity +0x10, radius +0x30; a free knot inside is put on its surface
// (cdc::ApplyPositionConstraint), one within the radius + 2 cm has its velocity toward the centre (the sphere's own taken
// off) turned outward, to leave over the step (cdc::ApplyConstraint).
constexpr std::ptrdiff_t kKnots = 0x20;
constexpr std::ptrdiff_t kKnotCount = 0x3C;
constexpr std::size_t kKnotStride = 0x80;
constexpr std::ptrdiff_t kKnotPosition = 0x30;
constexpr std::ptrdiff_t kKnotOnBone = 0x78;
constexpr std::ptrdiff_t kKnotCorrupted = 0x79;
constexpr std::ptrdiff_t kCollisions = 0x30;
constexpr std::ptrdiff_t kCollisionCount = 0x44;
constexpr std::size_t kCollisionStride = 0xA0;
constexpr std::ptrdiff_t kSphereCentre = 0x00, kSphereRadius = 0x30;   // (its velocity, +0x10, left zero: the level stays)
constexpr std::ptrdiff_t kType = 0x90, kVelocityPass = 0x91;

constexpr int kMaxKnots = 16384;
constexpr float kClearance = 6.0f;        // cm the knots are kept off the level (as the correction after the solve)
constexpr float kKnotReach = 25.0f;       // cm around every free knot (sideways) the level is probed downward
constexpr float kAboveKnots = 20.0f;      // the downward probes start this far over the highest knot
constexpr float kBelowKnots = 60.0f;      // and end this far under the lowest
constexpr float kNear = 15.0f;            // cm: a state is given the spheres within this of its knots' box
constexpr float kFlungApart = 500.0f;     // cm: a cloth wider than twice this (sideways) gets no level
constexpr int kMaxSpheres = 384;          // for all the cloth (enough to cover what is probed)
constexpr int kMaxPerState = 96;          // a state's: the ones nearest its knots' box
constexpr unsigned kMaxGameCollisions = 64;   // a state with more primitives is given no level (the most seen: 23)
constexpr int kProbesPerTick = 64;
constexpr double kProbeMsPerTick = 0.6;
constexpr ULONGLONG kFreshMs = 300;       // spheres published longer ago are not given (the tick stopped)
constexpr float kRebuildMove = 2.0f;      // cm the cloth's middle may move with no probe made before the spheres are built again
constexpr int kBufferSlots = 64;          // the threads that simulate cloth with the level (their buffers, for GameCollisions)

struct Box {
    float lo[3] = {1e30f, 1e30f, 1e30f};
    float hi[3] = {-1e30f, -1e30f, -1e30f};
    bool Empty() const { return lo[0] > hi[0]; }
    void Add(const float* p) {
        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
    }
};

// published (the game thread writes, Simulate reads)
struct Published {
    void* state = nullptr;
    ULONGLONG ms = 0;
    std::vector<LevelSpheres::Sphere> spheres;
};
SRWLOCK g_lock = SRWLOCK_INIT;
std::vector<Published> g_published;   // g_lock
std::atomic<bool> g_any{false};
std::atomic<bool> g_reset{false};

// A thread's buffer while it stands in for a state's collision primitives: the game's own list and count.
struct BufferSlot {
    std::atomic<std::uintptr_t> buffer{0};
    std::atomic<std::uintptr_t> game{0};
    std::atomic<std::uint32_t> count{0};
};
BufferSlot g_buffers[kBufferSlots];
std::atomic<int> g_bufferSlotsUsed{0};

// game thread
LevelSpheres::Level g_level;
std::vector<LevelSpheres::Sphere> g_spheres;
float g_builtAt[3]{};
bool g_built = false;
bool g_logged = false;
ULONGLONG g_statsMs = 0;
double g_tickMs = 0.0;
std::uint64_t g_ticks = 0, g_probes = 0, g_builds = 0, g_statesGiven = 0, g_spheresBuilt = 0, g_perStateCapped = 0;
// any thread (Simulate)
std::atomic<std::uint32_t> g_simulations{0}, g_simulationsGiven{0}, g_spheresGiven{0}, g_tooMany{0};

bool Usable3(const float* p) {
    return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]) && std::fabs(p[0]) < 1e7f &&
           std::fabs(p[1]) < 1e7f && std::fabs(p[2]) < 1e7f;
}

void Publish(std::vector<Published>& next) {
    AcquireSRWLockExclusive(&g_lock);
    g_published.swap(next);
    g_any.store(!g_published.empty(), std::memory_order_release);
    ReleaseSRWLockExclusive(&g_lock);
}
}  // namespace

void Clear() {
    if (g_any.load(std::memory_order_acquire)) {
        std::vector<Published> none;
        Publish(none);
    }
    g_reset.store(true, std::memory_order_release);
}

bool GameCollisions(void* state, std::uint8_t*& collisions, unsigned int& count) {
    auto* bytes = static_cast<std::uint8_t*>(state);
    collisions = *reinterpret_cast<std::uint8_t* volatile*>(bytes + kCollisions);
    count = *reinterpret_cast<volatile std::uint32_t*>(bytes + kCollisionCount);
    const auto value = reinterpret_cast<std::uintptr_t>(collisions);
    const int used = std::min(g_bufferSlotsUsed.load(std::memory_order_acquire), kBufferSlots);
    for (int i = 0; i < used && value; ++i) {
        if (g_buffers[i].buffer.load(std::memory_order_acquire) != value) continue;
        collisions = reinterpret_cast<std::uint8_t*>(g_buffers[i].game.load(std::memory_order_relaxed));
        count = g_buffers[i].count.load(std::memory_order_relaxed);
        return true;
    }
    return false;
}

void TickGameThread(void* const* states, int count, ProbeFn probe, void* context) {
    if (!states || count <= 0 || !probe) {
        Clear();
        return;
    }
    LARGE_INTEGER frequency{}, start{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    const ULONGLONG now = GetTickCount64();
    if (g_reset.exchange(false, std::memory_order_acq_rel)) {
        g_level = LevelSpheres::Level{};
        g_spheres.clear();
        g_built = false;
    }

    // the knots: each state's box (its free knots), and all of them for the area
    struct StateBox {
        void* state;
        Box box;
    };
    static std::vector<StateBox> boxes;
    static std::vector<float> points;
    static std::vector<std::uint64_t> wanted;
    boxes.clear();
    points.clear();
    for (int i = 0; i < count; ++i) {
        void* state = states[i];
        if (!state) continue;
        auto* bytes = static_cast<std::uint8_t*>(state);
        const std::uint8_t* knots = *reinterpret_cast<std::uint8_t* const*>(bytes + kKnots);
        const int n = *reinterpret_cast<const int*>(bytes + kKnotCount);
        if (!knots || n <= 0 || n > kMaxKnots) continue;
        Box box;
        for (int k = 0; k < n; ++k) {
            const std::uint8_t* knot = knots + std::size_t(k) * kKnotStride;
            if (knot[kKnotOnBone] || knot[kKnotCorrupted]) continue;
            float p[3];
            std::memcpy(p, knot + kKnotPosition, sizeof(p));
            if (!Usable3(p)) continue;
            box.Add(p);
            points.insert(points.end(), p, p + 3);
        }
        if (!box.Empty()) boxes.push_back({state, box});
    }
    // the area: the cells around the knots probed downward, the walls from their middle (level_spheres.h, AreaAround)
    LevelSpheres::Area area;
    LevelSpheres::Build build;
    const float halfWidth = LevelSpheres::AreaAround(points, kKnotReach, kAboveKnots, kBelowKnots, kClearance, kMaxSpheres,
                                                     wanted, area, build);
    if (boxes.empty() || !(halfWidth >= 0.0f && halfWidth < kFlungApart)) {
        Clear();
        return;
    }
    auto timeLeft = [&]() {
        LARGE_INTEGER t{};
        QueryPerformanceCounter(&t);
        return double(t.QuadPart - start.QuadPart) * 1000.0 / double(frequency.QuadPart) < kProbeMsPerTick;
    };
    auto probeHit = [&](const float* from, const float* to, LevelSpheres::Hit& hit) {
        return probe(context, from, to, hit.p, hit.n);
    };
    const int made = LevelSpheres::ProbeArea(g_level, area, wanted, now, kProbesPerTick, probeHit, timeLeft);

    // the spheres, built again when a probe was made or the cloth moved
    const float moved[3] = {area.middle[0] - g_builtAt[0], area.middle[1] - g_builtAt[1], area.middle[2] - g_builtAt[2]};
    if (made || !g_built || LevelSpheres::Dot3(moved, moved) > kRebuildMove * kRebuildMove) {
        LevelSpheres::BuildSpheres(g_level, build, g_spheres);
        std::memcpy(g_builtAt, area.middle, sizeof(g_builtAt));
        g_built = true;
        ++g_builds;
    }

    // each state: the spheres near its knots
    std::vector<Published> next;
    std::uint32_t given = 0, spheres = 0;
    for (const StateBox& sb : boxes) {
        Published p;
        static std::vector<std::pair<float, int>> nearby;
        nearby.clear();
        for (int i = 0; i < int(g_spheres.size()); ++i) {
            const float gap = LevelSpheres::BoxGap(sb.box.lo, sb.box.hi, g_spheres[std::size_t(i)]);
            if (gap < kNear) nearby.push_back({gap, i});
        }
        if (nearby.empty()) continue;
        if (nearby.size() > std::size_t(kMaxPerState)) {
            std::nth_element(nearby.begin(), nearby.begin() + kMaxPerState, nearby.end());
            nearby.resize(std::size_t(kMaxPerState));
            ++g_perStateCapped;
        }
        for (const auto& n : nearby) p.spheres.push_back(g_spheres[std::size_t(n.second)]);
        p.state = sb.state;
        p.ms = now;
        ++given;
        spheres += std::uint32_t(p.spheres.size());
        next.push_back(std::move(p));
    }
    Publish(next);
    if (!g_logged && given) {
        g_logged = true;
        Log::Writef("ClothLevel: the level goes into the cloth's own solver: %u spheres near %u of the %zu cloth states "
                    "(%zu built from %d probes so far)",
                    spheres, given, boxes.size(), g_spheres.size(), g_level.probes);
    }

    ++g_ticks;
    g_probes += std::uint64_t(made);
    g_statesGiven += given;
    g_spheresBuilt += g_spheres.size();
    LARGE_INTEGER end{};
    QueryPerformanceCounter(&end);
    g_tickMs += double(end.QuadPart - start.QuadPart) * 1000.0 / double(frequency.QuadPart);
    if (!g_statsMs) g_statsMs = now;
    if (now - g_statsMs >= 60000) {
        const double ticks = g_ticks ? double(g_ticks) : 1.0;
        const std::uint32_t simulations = g_simulations.exchange(0), simulationsGiven = g_simulationsGiven.exchange(0);
        const std::uint32_t spheresGiven = g_spheresGiven.exchange(0);
        Log::Detailf("ClothLevel: last %.0f s: %.1f probes, %.2f sphere builds, %.1f spheres and %.1f states given the "
                     "level a tick (%llu times a state had more than %d near), %.3f ms a tick; %u of %u cloth "
                     "simulations given the level (%.1f spheres each), %u with too many primitives",
                     (now - g_statsMs) / 1000.0, double(g_probes) / ticks, double(g_builds) / ticks,
                     double(g_spheresBuilt) / ticks, double(g_statesGiven) / ticks,
                     (unsigned long long)g_perStateCapped, kMaxPerState, g_tickMs / ticks, simulationsGiven,
                     simulations, simulationsGiven ? double(spheresGiven) / simulationsGiven : 0.0, g_tooMany.exchange(0));
        g_ticks = g_probes = g_builds = g_statesGiven = g_spheresBuilt = g_perStateCapped = 0;
        g_tickMs = 0.0;
        g_statsMs = now;
    }
}

void Simulate(void* state, void (*simulate)(void*)) {
    if (!state || !g_any.load(std::memory_order_acquire)) {
        simulate(state);
        return;
    }
    g_simulations.fetch_add(1, std::memory_order_relaxed);
    thread_local std::vector<LevelSpheres::Sphere> mine;
    mine.clear();
    const ULONGLONG now = GetTickCount64();
    AcquireSRWLockShared(&g_lock);
    for (const Published& p : g_published)
        if (p.state == state) {
            if (now - p.ms <= kFreshMs) mine = p.spheres;
            break;
        }
    ReleaseSRWLockShared(&g_lock);
    if (mine.empty()) {
        simulate(state);
        return;
    }
    auto* bytes = static_cast<std::uint8_t*>(state);
    std::uint8_t* const game = *reinterpret_cast<std::uint8_t**>(bytes + kCollisions);
    const std::uint32_t gameCount = *reinterpret_cast<std::uint32_t*>(bytes + kCollisionCount);
    if (gameCount > kMaxGameCollisions || (gameCount && !game)) {
        g_tooMany.fetch_add(1, std::memory_order_relaxed);
        simulate(state);
        return;
    }
    // this thread's buffer: the game's primitives, then the spheres
    struct alignas(16) Block {
        std::uint8_t bytes[16];
    };
    static_assert(kCollisionStride % sizeof(Block) == 0);
    thread_local std::vector<Block> buffer;   // (its room taken once: its address stays, see GameCollisions)
    thread_local int slot = -1;
    if (buffer.empty()) buffer.resize((kMaxGameCollisions + kMaxPerState) * kCollisionStride / sizeof(Block));
    if (mine.size() > std::size_t(kMaxPerState)) mine.resize(std::size_t(kMaxPerState));
    const std::size_t total = gameCount + mine.size();
    auto* data = reinterpret_cast<std::uint8_t*>(buffer.data());
    if (gameCount) std::memcpy(data, game, gameCount * kCollisionStride);
    for (std::size_t i = 0; i < mine.size(); ++i) {
        std::uint8_t* primitive = data + (gameCount + i) * kCollisionStride;
        std::memset(primitive, 0, kCollisionStride);
        const float centre[4] = {mine[i].c[0], mine[i].c[1], mine[i].c[2], 1.0f};
        std::memcpy(primitive + kSphereCentre, centre, sizeof(centre));
        std::memcpy(primitive + kSphereRadius, &mine[i].r, sizeof(float));
        primitive[kType] = 0;
        primitive[kVelocityPass] = 0;
    }
    if (slot < 0) {
        const int claimed = g_bufferSlotsUsed.fetch_add(1, std::memory_order_acq_rel);
        slot = claimed < kBufferSlots ? claimed : kBufferSlots;   // (past the slots: no buffer slot, still used)
    }
    if (slot < kBufferSlots) {
        g_buffers[slot].game.store(reinterpret_cast<std::uintptr_t>(game), std::memory_order_relaxed);
        g_buffers[slot].count.store(gameCount, std::memory_order_relaxed);
        g_buffers[slot].buffer.store(reinterpret_cast<std::uintptr_t>(data), std::memory_order_release);
    }
    // in for the call: the list first, then the count; back: the count first, then the list
    *reinterpret_cast<std::uint8_t* volatile*>(bytes + kCollisions) = data;
    *reinterpret_cast<volatile std::uint32_t*>(bytes + kCollisionCount) = std::uint32_t(total);
    simulate(state);
    *reinterpret_cast<volatile std::uint32_t*>(bytes + kCollisionCount) = gameCount;
    *reinterpret_cast<std::uint8_t* volatile*>(bytes + kCollisions) = game;
    g_simulationsGiven.fetch_add(1, std::memory_order_relaxed);
    g_spheresGiven.fetch_add(std::uint32_t(mine.size()), std::memory_order_relaxed);
}
}  // namespace ClothLevel
