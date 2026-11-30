#include "game_build.h"
#include "log.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace GameBuild {
namespace {
// A row of game_patterns.inc (tools/patterns/make_patterns.py). kind 0: the address is `offset` bytes into the
// pattern's match; kind 1: the match holds an instruction referring to the address (its disp32 at `disp`, the
// instruction ending at `end`), the address being that instruction's target plus `delta`; kind 2: the same offset in
// a section of the same size; kind 3: not in the build of a timestamp; kind 4: in that build, `delta` bytes from another
// address; kind 5 (v1.1.0): in that build, this address (0: not in it), the group's first row and final there (a build
// known exactly, its addresses checked one by one: EGS's).
struct Pattern {
    std::uint32_t rva;   // in the Steam build
    std::int8_t kind;    // -1: no pattern
    std::uint16_t offset, disp, end;
    std::int32_t delta;
    std::int16_t anchor;   // 4 fixed bytes of the pattern the scan looks for first (-1: none)
    const char* pattern;   // "48 8B ?? ..."
    std::uint64_t mask[4];   // bit k: byte rva + k moves with the layout (not compared by VerifyBytes)
    const char* names;     // "file.cpp:kRvaName ..."
};

const Pattern kPatterns[] = {
#include "game_patterns.inc"
};
constexpr std::size_t kPatternCount = sizeof(kPatterns) / sizeof(kPatterns[0]);
constexpr std::size_t kMaskBytes = 256;

struct Header {
    std::uintptr_t base = 0;
    std::uint32_t timestamp = 0, imageSize = 0;
    std::uint32_t textRva = 0, textSize = 0, textRaw = 0, textRawSize = 0;
    bool valid = false;
};

Header ReadHeader() {
    Header h;
    h.base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
    if (!h.base) return h;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(h.base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return h;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(h.base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return h;
    h.timestamp = nt->FileHeader.TimeDateStamp;
    h.imageSize = nt->OptionalHeader.SizeOfImage;
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        if (std::memcmp(sec[i].Name, ".text", 6) == 0) {
            h.textRva = sec[i].VirtualAddress;
            h.textSize = sec[i].Misc.VirtualSize;
            h.textRaw = sec[i].PointerToRawData;
            h.textRawSize = sec[i].SizeOfRawData;
        }
    }
    h.valid = h.textRva != 0;
    return h;
}

const Header& Hdr() {
    static const Header h = ReadHeader();
    return h;
}

// What the patterns found on a build other than Steam's
struct Found {
    std::uint32_t steamRva, rva;   // rva 0: not found
    std::uint16_t row;
    bool absent;   // not in this build's code (a kind 3 row): its uses check it and leave their feature off
    bool decided;  // (v1.1.0) a kind 5 row of this build settled it (its address, or 0: not in it): no pattern tried
};

struct State {
    bool steam = false, scanned = false;
    Found* found = nullptr;   // one per distinct Steam RVA, sorted by it
    std::uint32_t count = 0, foundCount = 0, absentCount = 0;
    std::uint32_t* byLive = nullptr;   // indices into `found` of those found, sorted by rva
    std::uint32_t liveCount = 0;
    ULONGLONG scanMs = 0;
    bool fromFile = false;
    const char* missingFiles[64] = {};
    std::uint32_t missingRva[64] = {};   // the first Steam RVA of that file not found (the report names it)
    std::uint32_t missingFileCount = 0;
};

SRWLOCK g_lock = SRWLOCK_INIT;

const char* FileName(const char* path) {
    if (!path) return "";
    const char* name = path;
    for (const char* p = path; *p; ++p)
        if (*p == '\\' || *p == '/') name = p + 1;
    return name;
}

int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

// "48 8B ?? 05": bytes and which of them are compared
struct Parsed {
    std::uint8_t bytes[512];
    bool fixed[512];
    std::uint16_t length = 0;
};

bool Parse(const char* text, Parsed& out) {
    out.length = 0;
    for (const char* p = text; *p;) {
        if (*p == ' ') { ++p; continue; }
        if (out.length >= sizeof(out.bytes) || !p[1]) return false;
        if (p[0] == '?' && p[1] == '?') {
            out.bytes[out.length] = 0;
            out.fixed[out.length++] = false;
        } else {
            const int hi = HexDigit(p[0]), lo = HexDigit(p[1]);
            if (hi < 0 || lo < 0) return false;
            out.bytes[out.length] = static_cast<std::uint8_t>(hi << 4 | lo);
            out.fixed[out.length++] = true;
        }
        p += 2;
    }
    return out.length != 0;
}

// The exe's code as it is in the file (before anything, the framework included, patched it in memory), else in memory
const std::uint8_t* ReadCode(const Header& h, std::size_t& size, bool& fromFile) {
    size = h.textSize;
    fromFile = false;
    wchar_t path[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (n && n < MAX_PATH && h.textRawSize) {
        HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
        if (file != INVALID_HANDLE_VALUE) {
            const std::size_t want = (std::min)(h.textSize, h.textRawSize);
            auto* buffer = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, want, MEM_COMMIT | MEM_RESERVE,
                                                                   PAGE_READWRITE));
            LARGE_INTEGER at{};
            at.QuadPart = h.textRaw;
            DWORD got = 0;
            const bool ok = buffer && SetFilePointerEx(file, at, nullptr, FILE_BEGIN) &&
                            ReadFile(file, buffer, static_cast<DWORD>(want), &got, nullptr) && got == want;
            CloseHandle(file);
            if (ok) {
                size = want;
                fromFile = true;
                return buffer;
            }
            if (buffer) VirtualFree(buffer, 0, MEM_RELEASE);
        }
    }
    return reinterpret_cast<const std::uint8_t*>(h.base + h.textRva);
}

// "<section name> <its size in hex>": the RVA `offset` bytes into that section of this build, 0 when it has none of
// that size
std::uint32_t SectionRva(const char* spec, std::uint32_t offset) {
    char name[9] = {};
    std::size_t n = 0;
    while (spec[n] && spec[n] != ' ' && n < 8) {
        name[n] = spec[n];
        ++n;
    }
    std::uint32_t size = 0;
    for (const char* p = spec + n; *p; ++p)
        if (HexDigit(*p) >= 0) size = size << 4 | static_cast<std::uint32_t>(HexDigit(*p));
    const Header& h = Hdr();
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(h.base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(h.base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i)
        if (std::strncmp(reinterpret_cast<const char*>(sec[i].Name), name, 8) == 0 && sec[i].Misc.VirtualSize == size &&
            offset < size)
            return sec[i].VirtualAddress + offset;
    return 0;
}

std::uint32_t Hash16(std::uint32_t v) {
    return (v * 2654435761u) >> 16;
}

struct AnchorKey {
    std::uint32_t value;
    std::uint16_t row;
};

const Found* FindSteam(const State& s, std::uintptr_t steamRva);

// "<hex> <hex>" (a kind 3 / 4 row's pattern)
void ParseTwoHex(const char* text, std::uint32_t& first, std::uint32_t& second) {
    first = second = 0;
    std::uint32_t* out = &first;
    for (const char* c = text; c && *c; ++c) {
        if (*c == ' ') {
            if (out == &first) out = &second;
            continue;
        }
        if (HexDigit(*c) >= 0) *out = *out << 4 | static_cast<std::uint32_t>(HexDigit(*c));
    }
}

// One pass over the code: every position whose 4 bytes are some pattern's anchor is compared with that pattern.
void Scan(State& s) {
    const Header& h = Hdr();
    const ULONGLONG started = GetTickCount64();
    std::size_t codeSize = 0;
    const std::uint8_t* code = ReadCode(h, codeSize, s.fromFile);

    auto* parsed = static_cast<Parsed*>(std::calloc(kPatternCount, sizeof(Parsed)));
    auto* keys = static_cast<AnchorKey*>(std::calloc(kPatternCount, sizeof(AnchorKey)));
    auto* hits = static_cast<std::uint32_t*>(std::calloc(kPatternCount, sizeof(std::uint32_t)));
    auto* at = static_cast<std::uint32_t*>(std::calloc(kPatternCount, sizeof(std::uint32_t)));
    auto* filter = static_cast<std::uint64_t*>(std::calloc(65536 / 64, sizeof(std::uint64_t)));
    std::size_t keyCount = 0;
    // (v1.1.0) a build with its own address table (kind 5 rows of its timestamp): nothing to look for
    bool tabled = false;
    for (std::size_t r = 0; r < kPatternCount && !tabled; ++r) {
        if (kPatterns[r].kind != 5) continue;
        std::uint32_t stamp = 0, unused = 0;
        ParseTwoHex(kPatterns[r].pattern, stamp, unused);
        tabled = stamp == h.timestamp;
    }
    if (parsed && keys && hits && at && filter && !tabled) {
        for (std::size_t r = 0; r < kPatternCount; ++r) {
            const Pattern& p = kPatterns[r];
            if (p.kind < 0 || !p.pattern || p.anchor < 0 || !Parse(p.pattern, parsed[r])) continue;
            const Parsed& q = parsed[r];
            if (p.anchor + 4 > q.length) continue;
            std::uint32_t v = 0;
            std::memcpy(&v, q.bytes + p.anchor, 4);
            keys[keyCount++] = {v, static_cast<std::uint16_t>(r)};
            const std::uint32_t k = Hash16(v);
            filter[k >> 6] |= 1ull << (k & 63);
        }
        std::sort(keys, keys + keyCount, [](const AnchorKey& a, const AnchorKey& b) { return a.value < b.value; });
        for (std::size_t i = 0; i + 4 <= codeSize; ++i) {
            std::uint32_t v;
            std::memcpy(&v, code + i, 4);
            const std::uint32_t k = Hash16(v);
            if (!(filter[k >> 6] >> (k & 63) & 1)) continue;
            const AnchorKey* lo = std::lower_bound(keys, keys + keyCount, v,
                                                   [](const AnchorKey& a, std::uint32_t x) { return a.value < x; });
            for (; lo < keys + keyCount && lo->value == v; ++lo) {
                const std::size_t r = lo->row;
                const Parsed& q = parsed[r];
                const std::size_t anchor = static_cast<std::size_t>(kPatterns[r].anchor);
                if (i < anchor || i - anchor + q.length > codeSize) continue;
                const std::uint8_t* start = code + i - anchor;
                bool same = true;
                for (std::size_t b = 0; b < q.length && same; ++b)
                    same = !q.fixed[b] || start[b] == q.bytes[b];
                if (!same) continue;
                if (hits[r]++ == 0) at[r] = static_cast<std::uint32_t>(i - anchor);
            }
        }
    }

    // a Steam RVA's rows in order: the first found exactly once is the address
    std::uint32_t distinct = 0;
    for (std::size_t r = 0; r < kPatternCount; ++r)
        if (r == 0 || kPatterns[r].rva != kPatterns[r - 1].rva) ++distinct;
    s.found = static_cast<Found*>(std::calloc(distinct ? distinct : 1, sizeof(Found)));
    s.byLive = static_cast<std::uint32_t*>(std::calloc(distinct ? distinct : 1, sizeof(std::uint32_t)));
    struct Pending {
        std::uint32_t found, from;
        std::int32_t delta;
        std::uint16_t row;
    };
    constexpr std::uint32_t kMaxPending = 256;
    Pending pending[kMaxPending];
    std::uint32_t pendingCount = 0;
    if (s.found && s.byLive) {
        for (std::size_t r = 0; r < kPatternCount; ++r) {
            const Pattern& p = kPatterns[r];
            if (r == 0 || p.rva != kPatterns[r - 1].rva)
                s.found[s.count++] = {p.rva, 0, static_cast<std::uint16_t>(r), false, false};
            Found& f = s.found[s.count - 1];
            if (f.rva || f.absent || f.decided) continue;
            if (p.kind == 5) {   // (v1.1.0) in the build of that timestamp, this address (0: not in it): the first row
                std::uint32_t stamp = 0, at = 0;
                ParseTwoHex(p.pattern, stamp, at);
                if (stamp == h.timestamp) {
                    f.decided = true;
                    f.rva = at < h.imageSize ? at : 0;
                    f.row = static_cast<std::uint16_t>(r);
                }
                continue;
            }
            if (p.kind == 4) {   // in the build of that timestamp, delta bytes from another address (below)
                std::uint32_t stamp = 0, from = 0;
                ParseTwoHex(p.pattern, stamp, from);
                if (stamp == h.timestamp && pendingCount < kMaxPending)
                    pending[pendingCount++] = {s.count - 1, from, p.delta, static_cast<std::uint16_t>(r)};
                continue;
            }
            if (p.kind == 3) {   // not in the build of that timestamp
                std::uint32_t stamp = 0, unused = 0;
                ParseTwoHex(p.pattern, stamp, unused);
                if (stamp == h.timestamp) {
                    f.absent = true;
                    f.row = static_cast<std::uint16_t>(r);
                    ++s.absentCount;
                }
                continue;
            }
            if (p.kind == 2) {   // the same offset in a section this build has too, of the same size
                f.rva = SectionRva(p.pattern, static_cast<std::uint32_t>(p.delta));
                if (f.rva) f.row = static_cast<std::uint16_t>(r);
                continue;
            }
            if (!hits || hits[r] != 1) continue;
            const std::uint32_t match = h.textRva + at[r];
            if (p.kind == 0) {
                f.rva = match + p.offset;
            } else {
                std::int32_t disp = 0;
                std::memcpy(&disp, code + at[r] + p.disp, 4);
                f.rva = static_cast<std::uint32_t>(static_cast<std::int64_t>(match) + p.end + disp + p.delta);
            }
            if (f.rva >= h.imageSize) f.rva = 0;
            else f.row = static_cast<std::uint16_t>(r);
        }
        for (std::uint32_t k = 0; k < pendingCount; ++k) {
            Found& f = s.found[pending[k].found];
            const Found* from = FindSteam(s, pending[k].from);
            if (f.rva || !from || !from->rva) continue;
            f.rva = static_cast<std::uint32_t>(static_cast<std::int64_t>(from->rva) + pending[k].delta);
            f.row = pending[k].row;
        }
        for (std::uint32_t i = 0; i < s.count; ++i)
            if (s.found[i].rva) s.byLive[s.liveCount++] = i;
        s.foundCount = s.liveCount;
        Found* found = s.found;
        std::sort(s.byLive, s.byLive + s.liveCount,
                  [found](std::uint32_t a, std::uint32_t b) { return found[a].rva < found[b].rva; });
    }

    std::free(parsed);
    std::free(keys);
    std::free(hits);
    std::free(at);
    std::free(filter);
    if (s.fromFile) VirtualFree(const_cast<std::uint8_t*>(code), 0, MEM_RELEASE);
    s.scanMs = GetTickCount64() - started;
    s.scanned = true;
}

State& Get() {
    static State* s = [] {
        auto* state = new State();
        const Header& h = Hdr();
        state->steam = h.valid && h.timestamp == kSteamTimestamp && h.imageSize == kSteamImageSize;
        if (h.valid && !state->steam) Scan(*state);
        return state;
    }();
    return *s;
}

const Found* FindSteam(const State& s, std::uintptr_t steamRva) {
    const Found* begin = s.found;
    const Found* end = begin + s.count;
    const Found* f = std::lower_bound(begin, end, steamRva,
                                      [](const Found& a, std::uintptr_t x) { return a.steamRva < x; });
    return f != end && f->steamRva == steamRva ? f : nullptr;
}

void MarkMissing(State& s, const char* file, std::uintptr_t steamRva) {
    const char* name = FileName(file);
    AcquireSRWLockExclusive(&g_lock);
    bool known = false;
    for (std::uint32_t i = 0; i < s.missingFileCount && !known; ++i)
        known = std::strcmp(s.missingFiles[i], name) == 0;
    if (!known && s.missingFileCount < sizeof(s.missingFiles) / sizeof(s.missingFiles[0])) {
        s.missingRva[s.missingFileCount] = static_cast<std::uint32_t>(steamRva);
        s.missingFiles[s.missingFileCount++] = name;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

// The build is one the framework runs on: Steam's, or one where the patterns found nearly every address
bool BuildUsable(const State& s) {
    if (s.steam) return true;
    return s.scanned && s.count && (s.foundCount + s.absentCount) * 10 >= s.count * 9;
}
}

std::uintptr_t Base() {
    return Hdr().base;
}

std::uint32_t ImageSize() {
    return Hdr().imageSize;
}

bool IsSteamBuild() {
    return Get().steam;
}

const char* BuildName() {
    if (!Hdr().valid) return "unknown";
    if (Get().steam) return "Steam";
    if (Hdr().timestamp == 0x68B817A8u) return "GOG";
    if (Hdr().timestamp == 0x61A4A2EDu) return "EGS";   // (v1.1.0: the Epic Games Store's, 2021)
    return "other";
}

std::uintptr_t Rva(std::uintptr_t steamRva, const char* file) {
    State& s = Get();
    if (s.steam) return steamRva;
    const Found* f = FindSteam(s, steamRva);
    if (f && f->rva) return f->rva;
    if (f && f->absent) return 0;
    MarkMissing(s, file, steamRva);
    return 0;
}

bool IsSupportedRetail(const char* file) {
    State& s = Get();
    if (s.steam) return true;
    if (!BuildUsable(s)) return false;
    const char* name = FileName(file);
    AcquireSRWLockShared(&g_lock);
    bool missing = false;
    for (std::uint32_t i = 0; i < s.missingFileCount && !missing; ++i)
        missing = std::strcmp(s.missingFiles[i], name) == 0;
    ReleaseSRWLockShared(&g_lock);
    return !missing;
}

bool VerifyBytes(std::uintptr_t rva, const std::uint8_t* bytes, std::size_t count) {
    if (!bytes || count == 0 || rva == 0) return false;
    const Header& h = Hdr();
    if (rva >= h.imageSize || count > h.imageSize - rva) return false;
    return CodeMatches(reinterpret_cast<const void*>(h.base + rva), bytes, count);
}

bool CodeMatches(const void* at, const void* bytes, std::size_t count) {
    if (!at || !bytes || count == 0) return false;
    const auto* live = static_cast<const std::uint8_t*>(at);
    const auto* want = static_cast<const std::uint8_t*>(bytes);
    State& s = Get();
    if (s.steam) return std::memcmp(live, want, count) == 0;
    const Header& h = Hdr();
    const std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(at);
    if (addr < h.base || addr - h.base >= h.imageSize) return std::memcmp(live, want, count) == 0;
    const std::uint32_t rva = static_cast<std::uint32_t>(addr - h.base);
    // the found addresses at most kMaskBytes before `rva`: the bytes their masks mark are not compared
    const std::uint32_t* begin = s.byLive;
    const std::uint32_t* end = begin + s.liveCount;
    const std::uint32_t* first = std::upper_bound(begin, end, rva + static_cast<std::uint32_t>(count) - 1,
                                                  [&s](std::uint32_t x, std::uint32_t i) { return x < s.found[i].rva; });
    for (std::size_t b = 0; b < count; ++b) {
        if (live[b] == want[b]) continue;
        const std::uint32_t byteRva = rva + static_cast<std::uint32_t>(b);
        bool moves = false;
        for (const std::uint32_t* p = first; p != begin && !moves;) {
            --p;
            const Found& f = s.found[*p];
            if (f.rva > byteRva) continue;
            if (byteRva - f.rva >= kMaskBytes) break;
            const std::uint32_t k = byteRva - f.rva;
            moves = (kPatterns[f.row].mask[k / 64] >> (k % 64) & 1) != 0;
        }
        if (!moves) return false;
    }
    return true;
}

namespace {
void Append(char* line, std::size_t size, std::size_t& len, const char* text) {
    if (len >= size - 1) return;
    const int n = std::snprintf(line + len, size - len, "%s%s", len ? ", " : "", text);
    if (n > 0) len = (std::min)(size - 1, len + static_cast<std::size_t>(n));
}
}

void LogAddressReport() {
    const Header& h = Hdr();
    State& s = Get();
    if (!h.valid) return;
    if (s.steam) {
        Log::Detail("Game build: Steam ROTTR.exe; game addresses used as written");
        return;
    }
    std::uint32_t tabled = 0;   // (v1.1.0) a build with its own address table (kind 5 rows): no pattern looked for
    for (std::uint32_t i = 0; i < s.count; ++i) tabled += s.found[i].decided ? 1u : 0u;
    if (tabled)
        Log::Writef("Game build: %s ROTTR.exe (timestamp %08X, image size %X): %u of %u game addresses from its own "
                    "address table in %llu ms, %u known not to be in it",
                    BuildName(), h.timestamp, h.imageSize, s.foundCount, s.count, s.scanMs, s.absentCount);
    else
        Log::Writef("Game build: %s ROTTR.exe (timestamp %08X, image size %X): %u of %u game addresses found by pattern "
                    "in %llu ms (code read from the %s), %u known not to be in it",
                    BuildName(), h.timestamp, h.imageSize, s.foundCount, s.count, s.scanMs,
                    s.fromFile ? "file" : "memory", s.absentCount);
    if (!BuildUsable(s)) {
        Log::Write("Game build: too few addresses found; this is not a build the framework knows");
        return;
    }
    char line[1024];
    std::size_t len = 0;
    unsigned listed = 0;
    for (int absent = 0; absent < 2; ++absent) {
        const char* what = absent ? "Game build: not in this build (those features stay off): %s"
                                  : tabled ? "Game build: not in its address table: %s" : "Game build: not found: %s";
        // (v1.1.0) the same names once, with their count (EGS: a hundred unnamed rows of one file)
        struct Named {
            const char* names;
            unsigned count;
        };
        Named named[128];
        unsigned distinct = 0;
        for (std::uint32_t i = 0; i < s.count; ++i) {
            if (s.found[i].rva || s.found[i].absent != (absent != 0)) continue;
            const char* names = kPatterns[s.found[i].row].names;
            if (!names) names = "?";
            unsigned k = 0;
            while (k < distinct && std::strcmp(named[k].names, names) != 0) ++k;
            if (k < distinct) ++named[k].count;
            else if (distinct < sizeof(named) / sizeof(named[0])) named[distinct++] = {names, 1};
        }
        len = 0;
        listed = 0;
        for (unsigned k = 0; k < distinct; ++k) {
            char entry[256];
            if (named[k].count > 1) std::snprintf(entry, sizeof(entry), "%s (%u addresses)", named[k].names, named[k].count);
            else std::snprintf(entry, sizeof(entry), "%s", named[k].names);
            Append(line, sizeof(line), len, entry);
            if (++listed % 6 == 0 || len > sizeof(line) - 200) {
                Log::Writef(what, line);
                len = 0;
            }
        }
        if (len) Log::Writef(what, line);
    }
    if (s.missingFileCount) {
        len = 0;
        for (std::uint32_t i = 0; i < s.missingFileCount; ++i) {
            char entry[160];
            std::snprintf(entry, sizeof(entry), "%s (0x%X)", s.missingFiles[i], s.missingRva[i]);
            Append(line, sizeof(line), len, entry);
        }
        Log::Writef("Game build: features left off (an address they use was not found): %s", line);
    }
}
}
