#pragma once
#include <Windows.h>
#include <cstdint>
#include <cstddef>
#include <initializer_list>

// (v1.1.0) The game addresses in the source are the Steam ROTTR.exe's (kSteamTimestamp). On that build they are used as
// written. On another build of the same game (GOG's) each is found by a byte pattern (game_patterns.inc, made by
// tools/patterns/make_patterns.py) when the framework is loaded; a file one of whose addresses is not found there keeps
// its features off (IsSupportedRetail).
namespace GameBuild {
constexpr std::uint32_t kSteamTimestamp = 0x632D2D99u;
constexpr std::uint32_t kSteamImageSize = 0x037F0000u;

std::uintptr_t Base();
std::uint32_t ImageSize();
bool IsSteamBuild();

// The address in this build of `steamRva` (an address of the Steam build); 0 when it is not found here (and `file`'s
// features stay off). Called where the source names an address: `file` is that source file.
std::uintptr_t Rva(std::uintptr_t steamRva, const char* file = __builtin_FILE());

// Whether this build is one the framework runs on and every game address `file` names was found in it.
bool IsSupportedRetail(const char* file = __builtin_FILE());

// Whether the code at `rva` (an address of this build, from Rva) is `bytes`; on another build than Steam's the bytes
// of the operands that move with the layout (calls, jumps, RIP-relative addresses) are not compared.
bool VerifyBytes(std::uintptr_t rva, const std::uint8_t* bytes, std::size_t count);
bool CodeMatches(const void* at, const void* bytes, std::size_t count);

// (v1.1.0) Where builds compiled the same function otherwise (registers, a field's offset the code only passes on): the
// index of the first of `sigs` (each one build's exact bytes) the code at `rva` matches, -1 for none
struct Sig {
    const std::uint8_t* bytes;
    std::size_t size;
};
inline int MatchingSig(std::uintptr_t rva, std::initializer_list<Sig> sigs) {
    int i = 0;
    for (const Sig& s : sigs) {
        if (VerifyBytes(rva, s.bytes, s.size)) return i;
        ++i;
    }
    return -1;
}

// The log lines saying which build this is and, on another than Steam's, what the patterns found (after Log::Init).
void LogAddressReport();
const char* BuildName();
}
