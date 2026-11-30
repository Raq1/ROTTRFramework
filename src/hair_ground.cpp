// PureHair against the ground (see hair_ground.h).
#include "hair_ground.h"

#include "features.h"
#include "game_build.h"
#include "level_spheres.h"
#include "log.h"

#include <Windows.h>
#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace HairGround {
namespace {

// cdc::GetNumCollisionCapsules(Instance*) (TR2 0x140299F40): the capsules the hair will collide with, counted when
// DynamicHairDrawable::SetupHairResources makes the hair (its +0x54, and the hair's setup): push rbx; sub rsp,0x20;
// mov rdx,[rcx+0x68]; xor ebx,ebx; mov rax,0xFFFFFFFF00000000
const std::uintptr_t kRvaGetNumCapsules = GameBuild::Rva(0x0027B920ull);
constexpr std::uint8_t kGetNumCapsulesSig[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x51, 0x68, 0x33, 0xDB,
                                               0x48, 0xB8, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF};
// cdc::UpdateSimulationCollisionCapsules(ClothComponent*, slice {CollisionCapsule* data, u64 room}*, u32* count) (TR2
// 0x1402A5310), from DynamicHairDrawable::Draw every frame: the slice cleared (room x 0x20 bytes: shl r8,5), then the
// colliding cloth state's primitives of type 1 (+0x90 == 1: capsules) written while there is room: p0.xyz +0, p1.xyz
// +0xC, the half height +0x18 (the primitive's +0x84), the radius +0x1C (its +0x80); the count stored last.
const std::uintptr_t kRvaUpdateCapsules = GameBuild::Rva(0x00286C70ull);
constexpr std::uint8_t kUpdateCapsulesSig[] = {0x4C, 0x89, 0x44, 0x24, 0x18, 0x53, 0x56, 0x41, 0x54, 0x41, 0x57, 0x48,
                                               0x81, 0xEC, 0xD8, 0x00, 0x00, 0x00, 0x4D, 0x8B, 0xE0, 0x4C, 0x8B, 0xFA};
const std::uintptr_t kRvaUpdateCapsulesShl = GameBuild::Rva(0x00286CACull);
constexpr std::uint8_t kUpdateCapsulesShlSig[] = {0x49, 0xC1, 0xE0, 0x05};   // shl r8,5 (0x20 a capsule)
const std::uintptr_t kRvaUpdateCapsulesType = GameBuild::Rva(0x00286D34ull);
constexpr std::uint8_t kUpdateCapsulesTypeSig[] = {0x80, 0xBC, 0x2B, 0x90, 0x00, 0x00, 0x00, 0x01};   // cmp [rbx+rbp+0x90],1
const std::uintptr_t kRvaUpdateCapsulesRadius = GameBuild::Rva(0x00286E4Dull);
constexpr std::uint8_t kUpdateCapsulesRadiusSig[] = {0xF3, 0x0F, 0x11, 0x64, 0x07, 0x1C};   // movss [rdi+rax+0x1C],xmm4
const std::uintptr_t kRvaUpdateCapsulesHalf = GameBuild::Rva(0x00286E56ull);
constexpr std::uint8_t kUpdateCapsulesHalfSig[] = {0x8B, 0x84, 0x2B, 0x84, 0x00, 0x00, 0x00,   // mov eax,[rbx+rbp+0x84]
                                                   0x89, 0x44, 0x0F, 0x18};                    // mov [rdi+rcx+0x18],eax
const std::uintptr_t kRvaUpdateCapsulesCount = GameBuild::Rva(0x00286E92ull);
constexpr std::uint8_t kUpdateCapsulesCountSig[] = {0x41, 0x89, 0x34, 0x24};   // mov [r12],esi
// cdc::CollisionSceneClient::LineProbe(u32 mask, const Vector3& from, const Vector3& to, LineProbeResult&, Instance*
// ignored, bool) (TR2 0x1401D58B0): sub rsp,0x48; movaps xmm0,[r9]; xorps xmm1,xmm1; subps xmm0,[r8]; ... (16-byte
// aligned vectors). The result: +0 the point, +0x24 what was hit (0 nothing, 1 a mesh, 2 an instance's shape).
const std::uintptr_t kRvaLineProbe = GameBuild::Rva(0x001BB350ull);
constexpr std::uint8_t kLineProbeSig[] = {0x48, 0x83, 0xEC, 0x48, 0x41, 0x0F, 0x28, 0x01, 0x0F, 0x57, 0xC9, 0x41, 0x0F,
                                          0x5C, 0x00, 0x0F, 0x5C, 0xC8, 0x0F, 0x5F, 0xC8, 0x0F, 0xC2, 0x0D};
// FXEmitterInst::GetGroundPlane (TR2 0x14034C1B0, Steam 0x3292C0), the FX's ground probe, gives the probe's client and
// mask: mov rcx,[gMultibodySystem]; lea r8,[rsp+0x40]; mov edx,0x6250E3; mov [rsp+0x20],rax; mov rcx,[rcx+0x10];
// call CollisionSceneClient::LineProbe
const std::uintptr_t kRvaGroundPlaneProbe = GameBuild::Rva(0x0032934Eull);
constexpr std::uint8_t kGroundPlaneProbeSig[] = {0x48, 0x8B, 0x0D, 0xEB, 0xE0, 0xA2, 0x02, 0x4C, 0x8D, 0x44, 0x24, 0x40,
                                                 0xBA, 0xE3, 0x50, 0x62, 0x00, 0x48, 0x89, 0x44, 0x24, 0x20, 0x48, 0x8B,
                                                 0x49, 0x10, 0xE8};
constexpr std::uint32_t kGroundMask = 0x6250E3;
constexpr std::size_t kClothInstance = 0x08;   // ClothComponent +8: its instance

struct Capsule {   // pure::hair::CollisionCapsule (0x20)
    float p0[3];
    float p1[3];
    float halfHeight;
    float radius;
};
static_assert(sizeof(Capsule) == 0x20, "the game's capsules are 0x20 bytes");
struct CapsuleSlice {
    Capsule* data;
    std::uint64_t room;
};
using GetNumCapsulesFn = std::uint32_t(__fastcall*)(void* instance);
using UpdateCapsulesFn = void(__fastcall*)(void* cloth, CapsuleSlice* capsules, std::uint32_t* count);
using LineProbeFn = bool(__fastcall*)(void* client, std::uint32_t mask, const float* from, const float* to, void* result,
                                      void* ignored, bool flag);

// (v1.1.15) the level's collision, as the cloth's level collision probes it (features.cpp kClothLevelCollisionMask)
constexpr std::uint32_t kLevelMask = 0x80824037u;
constexpr int kSlots = LevelSpheres::kMaxSpheres;   // the hair's list gets this many more, always (see Publish)
constexpr int kProbesPerTick = 24;
constexpr double kProbeMsPerTick = 0.4;        // the probes' time a tick, all hairs together
constexpr ULONGLONG kSeenMs = 500;             // a hair drawn this lately is probed
constexpr ULONGLONG kFreshMs = 300;            // its spheres this young are used
constexpr int kMaxHairs = 4;
constexpr float kParkDepth = 1000.0f;          // cm under the middle an unused slot's speck waits
constexpr float kRebuildMove = 2.0f;           // cm the middle may move with no probe made before the spheres are built again

std::uintptr_t g_base = 0;
GetNumCapsulesFn g_originalGetNum = nullptr;
UpdateCapsulesFn g_originalUpdate = nullptr;
LineProbeFn g_lineProbe = nullptr;
void* const* g_multibodySystem = nullptr;
bool g_available = false;
std::atomic<bool> g_enabled{true};
std::string g_status = "not started";

// A slot of the hair's list keeps its sphere while it stays: the shader moves each capsule from last frame's to this
// frame's by its index over the frame's sub-steps, so a slot handed straight from one sphere to another would sweep
// through the hair. A slot let go waits one publication as a speck far under the middle (parking) before it is reused.
enum SlotState : std::uint8_t { kFree = 0, kUsed, kParking };
// Under g_lock, between the draw (the hook, any thread) and the game thread: what each draw saw, what it takes.
struct Sighting {
    void* instance = nullptr;
    float middle[3]{};
    ULONGLONG seenMs = 0;
};
struct Published {
    void* instance = nullptr;
    Capsule capsules[kSlots]{};
    ULONGLONG ms = 0;
};
// The game thread's alone: each hair's probes, slots and spheres.
struct Hair {
    void* instance = nullptr;
    ULONGLONG seenMs = 0;
    LevelSpheres::Level level;
    std::uint64_t slotKey[kSlots]{};
    std::uint8_t slotState[kSlots]{};
    std::vector<LevelSpheres::Sphere> spheres;
    float builtAt[3]{};   // the middle the spheres were built for
    bool built = false;
    bool logged = false;
};
SRWLOCK g_lock = SRWLOCK_INIT;
Sighting g_sightings[kMaxHairs];
Published g_published[kMaxHairs];
Hair g_hairs[kMaxHairs];
std::atomic<std::uint32_t> g_written{0}, g_noRoom{0}, g_faults{0}, g_probes{0}, g_ticks{0}, g_shapes{0}, g_builds{0};
double g_tickMs = 0.0;   // the game thread's time in TickGameThread since the last stats line (game thread only)
ULONGLONG g_statsMs = 0;

// An entry by instance, else (add) the one seen longest ago taken over.
template <class T>
T* FindEntry(T (&table)[kMaxHairs], void* instance, bool add, ULONGLONG (*age)(const T&)) {
    T* oldest = nullptr;
    for (T& e : table) {
        if (e.instance == instance) return &e;
        if (add && (!oldest || age(e) < age(*oldest))) oldest = &e;
    }
    if (!add || !oldest) return nullptr;
    *oldest = T{};
    oldest->instance = instance;
    return oldest;
}
ULONGLONG SightingAge(const Sighting& s) { return s.seenMs; }
ULONGLONG PublishedAge(const Published& p) { return p.ms; }
ULONGLONG HairAge(const Hair& h) { return h.seenMs; }

// A sphere as the game's capsule: 1 cm long (one of no length would divide by zero in the shader's nearest-point test).
Capsule SphereCapsule(const float c[3], float r) {
    Capsule k{};
    for (int i = 0; i < 3; ++i) k.p0[i] = k.p1[i] = c[i];
    k.p0[0] += 0.5f, k.p1[0] -= 0.5f;
    k.halfHeight = 0.5f;
    k.radius = r;
    return k;
}
Capsule Parked(const float middle[3]) {
    const float c[3] = {middle[0], middle[1], middle[2] - kParkDepth};
    return SphereCapsule(c, 0.01f);
}

std::uint32_t __fastcall HookGetNumCapsules(void* instance) {
    const std::uint32_t n = g_originalGetNum(instance);
    return n + kSlots;   // (room for the level, whatever the setting: it can be turned on later)
}

bool ReadCapsules(const CapsuleSlice* slice, std::uint32_t count, float middle[3], void** instance, void* cloth) {
    __try {
        *instance = *reinterpret_cast<void* const*>(static_cast<std::uint8_t*>(cloth) + kClothInstance);
        float sum[3] = {};
        for (std::uint32_t i = 0; i < count; ++i)
            for (int k = 0; k < 3; ++k) sum[k] += (slice->data[i].p0[k] + slice->data[i].p1[k]) * 0.5f;
        for (int k = 0; k < 3; ++k) middle[k] = sum[k] / static_cast<float>(count);
        return *instance && std::isfinite(middle[0]) && std::isfinite(middle[1]) && std::isfinite(middle[2]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
bool WriteCapsules(Capsule* at, const Capsule* from, int count) {
    __try {
        std::memcpy(at, from, sizeof(Capsule) * std::size_t(count));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// After the game's capsules, kSlots more, always (the shader pairs each capsule with last frame's of the same index, so
// the count stays the same): the level's spheres when the game thread's are fresh, else specks far under the hair.
void __fastcall HookUpdateCapsules(void* cloth, CapsuleSlice* capsules, std::uint32_t* count) {
    g_originalUpdate(cloth, capsules, count);
    if (!g_enabled.load(std::memory_order_relaxed) || !cloth || !capsules || !count || !capsules->data) return;
    const std::uint32_t n = *count;
    if (n == 0) return;   // (no capsule: nothing tells where the hair is)
    if (n + kSlots > capsules->room) {
        g_noRoom.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    float middle[3];
    void* instance = nullptr;
    if (!ReadCapsules(capsules, n, middle, &instance, cloth)) {
        g_faults.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const ULONGLONG now = GetTickCount64();
    Capsule out[kSlots];
    AcquireSRWLockExclusive(&g_lock);
    if (Sighting* s = FindEntry(g_sightings, instance, true, &SightingAge)) {
        for (int k = 0; k < 3; ++k) s->middle[k] = middle[k];
        s->seenMs = now;
    }
    const Published* p = FindEntry(g_published, instance, false, &PublishedAge);
    const bool fresh = p && p->ms && now - p->ms <= kFreshMs;
    if (fresh) std::memcpy(out, p->capsules, sizeof(out));
    ReleaseSRWLockExclusive(&g_lock);
    if (!fresh)
        for (Capsule& c : out) c = Parked(middle);
    if (!WriteCapsules(capsules->data + n, out, kSlots)) {
        g_faults.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    *count = n + kSlots;
    g_written.fetch_add(1, std::memory_order_relaxed);
}

// One line probe (game thread): the hit's point (+0) and normal (+0x10) of the game's LineProbeResult (0x50; what was
// hit at +0x24, 0 nothing).
bool ProbeOnce(void* client, void* ignored, const float* from, const float* to, float point[3], float normal[3]) {
    alignas(16) float a[4] = {from[0], from[1], from[2], 1.0f};
    alignas(16) float b[4] = {to[0], to[1], to[2], 1.0f};
    alignas(16) std::uint8_t result[0x60] = {};
    __try {
        if (!g_lineProbe(client, kLevelMask, a, b, result, ignored, true)) return false;
        if (*reinterpret_cast<const std::int32_t*>(result + 0x24) == 0) return false;
        const float* p = reinterpret_cast<const float*>(result);
        const float* n = reinterpret_cast<const float*>(result + 0x10);
        for (int k = 0; k < 3; ++k) {
            if (!std::isfinite(p[k]) || !std::isfinite(n[k])) return false;
            point[k] = p[k], normal[k] = n[k];
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faults.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
}
void* ProbeClient() {
    __try {
        auto* system = static_cast<std::uint8_t*>(*g_multibodySystem);
        return system ? *reinterpret_cast<void* const*>(system + 0x10) : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

// The spheres into the hair's slots (kept while they stay; a slot let go parks one publication first), published.
void Publish(Hair& h, const float middle[3], ULONGLONG now) {
    for (std::uint8_t& s : h.slotState)
        if (s == kParking) s = kFree;
    for (int i = 0; i < kSlots; ++i) {
        if (h.slotState[i] != kUsed) continue;
        bool stays = false;
        for (const LevelSpheres::Sphere& s : h.spheres) stays = stays || s.key == h.slotKey[i];
        if (!stays) h.slotState[i] = kParking;
    }
    Capsule caps[kSlots];
    for (int i = 0; i < kSlots; ++i) caps[i] = Parked(middle);
    int used = 0, walls = 0;
    for (const LevelSpheres::Sphere& s : h.spheres) {
        int slot = -1;
        for (int i = 0; i < kSlots && slot < 0; ++i)
            if (h.slotState[i] == kUsed && h.slotKey[i] == s.key) slot = i;
        for (int i = 0; i < kSlots && slot < 0; ++i)
            if (h.slotState[i] == kFree) slot = i, h.slotState[i] = kUsed, h.slotKey[i] = s.key;
        if (slot < 0) continue;   // (no slot free this time: next time)
        caps[slot] = SphereCapsule(s.c, s.r);
        ++used;
        walls += (s.key >> 63) != 0;
    }
    AcquireSRWLockExclusive(&g_lock);
    if (Published* p = FindEntry(g_published, h.instance, true, &PublishedAge)) {
        std::memcpy(p->capsules, caps, sizeof(caps));
        p->ms = now;
    }
    ReleaseSRWLockExclusive(&g_lock);
    g_shapes.fetch_add(std::uint32_t(used), std::memory_order_relaxed);
    if (!h.logged && used > 0) {
        h.logged = true;
        Log::Writef("HairGround: %s's hair collides with the level: %d shapes (%d on walls) from %d probes so far",
                    Features::InstanceObjectName(h.instance).c_str(), used, walls, h.level.probes);
    }
}

bool Matches(std::uintptr_t rva, const std::uint8_t* bytes, std::size_t size) { return GameBuild::VerifyBytes(rva, bytes, size); }

}  // namespace

bool Initialize() {
    if (g_available) return true;
    if (!GameBuild::IsSupportedRetail(__builtin_FILE())) {
        g_status = "unavailable for this game build";
        Log::Write("HairGround: unavailable for this game build: the hair does not collide with the ground");
        return false;
    }
    g_base = GameBuild::Base();
    struct Check {
        std::uintptr_t rva;
        const std::uint8_t* bytes;
        std::size_t size;
        const char* name;
    };
    const Check checks[] = {
        {kRvaGetNumCapsules, kGetNumCapsulesSig, sizeof(kGetNumCapsulesSig), "cdc::GetNumCollisionCapsules"},
        {kRvaUpdateCapsules, kUpdateCapsulesSig, sizeof(kUpdateCapsulesSig), "cdc::UpdateSimulationCollisionCapsules"},
        {kRvaUpdateCapsulesShl, kUpdateCapsulesShlSig, sizeof(kUpdateCapsulesShlSig), "its capsule size"},
        {kRvaUpdateCapsulesType, kUpdateCapsulesTypeSig, sizeof(kUpdateCapsulesTypeSig), "its capsule test"},
        {kRvaUpdateCapsulesRadius, kUpdateCapsulesRadiusSig, sizeof(kUpdateCapsulesRadiusSig), "its radius"},
        {kRvaUpdateCapsulesHalf, kUpdateCapsulesHalfSig, sizeof(kUpdateCapsulesHalfSig), "its half height"},
        {kRvaUpdateCapsulesCount, kUpdateCapsulesCountSig, sizeof(kUpdateCapsulesCountSig), "its count"},
        {kRvaLineProbe, kLineProbeSig, sizeof(kLineProbeSig), "CollisionSceneClient::LineProbe"},
        {kRvaGroundPlaneProbe, kGroundPlaneProbeSig, sizeof(kGroundPlaneProbeSig), "FXEmitterInst::GetGroundPlane's probe"},
    };
    for (const Check& c : checks)
        if (!Matches(c.rva, c.bytes, c.size)) {
            g_status = std::string("unexpected code at ") + c.name;
            Log::Writef("HairGround: unexpected code at %s: the hair does not collide with the ground", c.name);
            return false;
        }
    // the FX probe's call goes to LineProbe; its first instruction loads gMultibodySystem
    const auto* probe = reinterpret_cast<const std::uint8_t*>(g_base + kRvaGroundPlaneProbe);
    const std::uintptr_t call = g_base + kRvaGroundPlaneProbe + 0x1A;
    const std::uintptr_t target = call + 5 + static_cast<std::intptr_t>(*reinterpret_cast<const std::int32_t*>(call + 1));
    if (target != g_base + kRvaLineProbe) {
        g_status = "the FX ground probe calls something else";
        Log::Write("HairGround: FXEmitterInst::GetGroundPlane's probe does not call CollisionSceneClient::LineProbe: the hair "
                   "does not collide with the ground");
        return false;
    }
    g_multibodySystem = reinterpret_cast<void* const*>(g_base + kRvaGroundPlaneProbe + 7 +
                                                       static_cast<std::intptr_t>(*reinterpret_cast<const std::int32_t*>(probe + 3)));
    g_lineProbe = reinterpret_cast<LineProbeFn>(g_base + kRvaLineProbe);
    if (MH_CreateHook(reinterpret_cast<void*>(g_base + kRvaGetNumCapsules), reinterpret_cast<void*>(&HookGetNumCapsules),
                      reinterpret_cast<void**>(&g_originalGetNum)) != MH_OK) {
        g_status = "the capsule count hook was not created";
        Log::Write("HairGround: the cdc::GetNumCollisionCapsules hook was not created: the hair does not collide with the ground");
        return false;
    }
    if (MH_CreateHook(reinterpret_cast<void*>(g_base + kRvaUpdateCapsules), reinterpret_cast<void*>(&HookUpdateCapsules),
                      reinterpret_cast<void**>(&g_originalUpdate)) != MH_OK) {
        MH_RemoveHook(reinterpret_cast<void*>(g_base + kRvaGetNumCapsules));
        g_status = "the capsule update hook was not created";
        Log::Write("HairGround: the cdc::UpdateSimulationCollisionCapsules hook was not created: the hair does not collide "
                   "with the ground");
        return false;
    }
    g_available = true;
    g_status = "ready";
    Log::Writef("HairGround: ready (%s); a hair made from now on has room for the level (%d shapes)", g_enabled.load() ? "on" : "off",
                kSlots);
    return true;
}

bool Available() { return g_available; }
const char* Status() { return g_status.c_str(); }
void SetEnabled(bool on) { g_enabled.store(on); }
bool Enabled() { return g_enabled.load(); }

void TickGameThread() {
    if (!g_available || !g_enabled.load(std::memory_order_relaxed)) return;
    const ULONGLONG now = GetTickCount64();
    LARGE_INTEGER frequency{}, start{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    auto timeLeft = [&]() {
        LARGE_INTEGER t{};
        QueryPerformanceCounter(&t);
        return double(t.QuadPart - start.QuadPart) * 1000.0 / double(frequency.QuadPart) < kProbeMsPerTick;
    };
    Sighting seen[kMaxHairs];
    AcquireSRWLockShared(&g_lock);
    std::memcpy(static_cast<void*>(seen), g_sightings, sizeof(seen));
    ReleaseSRWLockShared(&g_lock);
    void* client = nullptr;
    int probes = 0;
    for (const Sighting& s : seen) {
        if (!s.instance || now - s.seenMs > kSeenMs) continue;
        if (!client && !(client = ProbeClient())) return;
        Hair& h = *FindEntry(g_hairs, s.instance, true, &HairAge);
        h.seenMs = now;
        void* instance = s.instance;
        const float* middle = s.middle;
        auto probe = [&](const float* from, const float* to, LevelSpheres::Hit& hit) {
            return ProbeOnce(client, instance, from, to, hit.p, hit.n);
        };
        const int made = LevelSpheres::ProbeStep(h.level, middle, now, kProbesPerTick - probes, probe, timeLeft);
        probes += made;
        // (v1.1.16) the spheres built again only when a probe was made or the middle moved: the same level, the same ones
        const float moved[3] = {middle[0] - h.builtAt[0], middle[1] - h.builtAt[1], middle[2] - h.builtAt[2]};
        if (made || !h.built || LevelSpheres::Dot3(moved, moved) > kRebuildMove * kRebuildMove) {
            LevelSpheres::BuildSpheres(h.level, middle, h.spheres);
            std::memcpy(h.builtAt, middle, sizeof(h.builtAt));
            h.built = true;
            g_builds.fetch_add(1, std::memory_order_relaxed);
        }
        Publish(h, middle, now);
    }
    g_probes.fetch_add(std::uint32_t(probes), std::memory_order_relaxed);
    g_ticks.fetch_add(1, std::memory_order_relaxed);
    {
        LARGE_INTEGER end{};
        QueryPerformanceCounter(&end);
        g_tickMs += double(end.QuadPart - start.QuadPart) * 1000.0 / double(frequency.QuadPart);
    }
    if (!g_statsMs) g_statsMs = now;
    if (now - g_statsMs >= 60000) {
        const std::uint32_t ticks = g_ticks.exchange(0), p = g_probes.exchange(0), shapes = g_shapes.exchange(0);
        Log::Detailf("HairGround: last %.0f s: %.1f probes, %.2f sphere builds and %.1f level shapes a tick on average, "
                     "%.3f ms a tick; %u hair draws given the level, %u without room, %u faults",
                     (now - g_statsMs) / 1000.0, ticks ? double(p) / ticks : 0.0,
                     ticks ? double(g_builds.exchange(0)) / ticks : 0.0, ticks ? double(shapes) / ticks : 0.0,
                     ticks ? g_tickMs / ticks : 0.0, g_written.exchange(0), g_noRoom.exchange(0), g_faults.exchange(0));
        g_tickMs = 0.0;
        g_statsMs = now;
    }
}
}  // namespace HairGround
