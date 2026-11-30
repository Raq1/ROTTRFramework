// Options > Display > Resolution Modifier in fullscreen too, 50% to 200% (see resolution_scale.h). Addresses: the retail
// Steam ROTTR.exe's (GameBuild::Rva); every hooked or patched place is checked against its bytes first.
#include "resolution_scale.h"

#include "game_build.h"
#include "log.h"

#include <MinHook.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace ResolutionScale {
namespace {
const std::uintptr_t kRvaAddSlider = GameBuild::Rva(0x008D9140ull);      // UiMenuStateNixxesOptionScreen::AddSlider
const std::uintptr_t kRvaUpdateSlider = GameBuild::Rva(0x00962F10ull);   // UiMenuStateNixxesOptionScreen::UpdateSlider
const std::uintptr_t kRvaSliderChanged = GameBuild::Rva(0x0092C310ull);  // ...OptionsScreenDisplay::OnSliderValueChanged
const std::uintptr_t kRvaSliderStore = GameBuild::Rva(0x0092C3B2ull);    // (its slider 6: +0x40 of both settings)
const std::uintptr_t kRvaRenderRectGate1 = GameBuild::Rva(0x00CB3317ull);   // ComputeGameRenderRect: after IsExclusiveFullscreen
const std::uintptr_t kRvaRenderRectGate2 = GameBuild::Rva(0x00CB3323ull);   // ... after IsNonExclusiveFullscreen; +0x40 read
const std::uintptr_t kRvaModifierClamp = GameBuild::Rva(0x00C8704Eull);    // (v1.1.5) the settings' check: 200..1000
const std::uintptr_t kRvaMenuManagerPtr = GameBuild::Rva(0x02E1E700ull);    // MenuManager*
const std::uintptr_t kRvaGetLocalString = GameBuild::Rva(0x008B3D30ull);    // MenuManager::GetLocalString(const char* key)
constexpr std::uint8_t kAddSliderSig[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x70, 0x10, 0x48,
                                          0x89, 0x78, 0x18, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x68, 0xD8,
                                          0x48, 0x81, 0xEC, 0x10, 0x01, 0x00, 0x00};
constexpr std::uint8_t kUpdateSliderSig[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89,
                                             0x7C, 0x24, 0x18, 0x4C, 0x89, 0x74, 0x24, 0x20, 0x55, 0x48, 0x8B, 0xEC,
                                             0x48, 0x83, 0xEC, 0x70, 0x8B, 0x81, 0x68, 0x01};
// its sound, the arguments (id: args[0], the value: args[1]), "sub edx, 6; je": slider 6
constexpr std::uint8_t kSliderChangedSig[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0x01,
                                              0x48, 0x8B, 0xDA, 0xBA, 0x01, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xF9, 0xFF, 0x90,
                                              0xC0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0x43, 0x20, 0xF2, 0x0F, 0x2C, 0x50, 0x10,
                                              0xF2, 0x0F, 0x10, 0x40, 0x28, 0x66, 0x0F, 0x5A, 0xC0, 0x83, 0xEA, 0x06, 0x74};
// slider 6: mov rax, [rdi+0x1E8]; cvttss2si rcx, xmm0; mov [rax+0x40], ecx; mov rax, [rdi+0x1F8]; mov [rax+0x40], ecx
constexpr std::uint8_t kSliderStoreSig[] = {0x48, 0x8B, 0x87, 0xE8, 0x01, 0x00, 0x00, 0xF3, 0x48, 0x0F, 0x2C, 0xC8, 0x89,
                                            0x48, 0x40, 0x48, 0x8B, 0x87, 0xF8, 0x01, 0x00, 0x00, 0x89, 0x48, 0x40};
// test al, al; jne short (its distance each build's: Steam / EGS 0x68 and 0x5C, GOG 0x57 and 0x4B); then the next call,
// and the read of +0x40
constexpr std::uint8_t kGateJumpSig[] = {0x84, 0xC0, 0x75};
constexpr std::uint8_t kRenderRectGate1After[] = {0x48, 0x8B, 0xCB, 0xE8};               // mov rcx, rbx; call
constexpr std::uint8_t kRenderRectGate2After[] = {0x8B, 0x43, 0x40, 0x0F, 0x57, 0xC0};   // mov eax, [rbx+0x40]; xorps
// (v1.1.5) The display settings' check (retail 0xC8704E, in the function at 0xC86530 that takes new settings, the
// options' among them): the modifier (its copy's +0x40 at [rbp-0x40]) kept within 200..1000: mov ecx, [rbp-0x40];
// mov edx, 1000; cmp ecx, edx; ja; mov edx, ecx; mov eax, 200; cmp ecx, eax; jae; mov [rbp-0x40], eax; jmp; mov eax,
// edx; mov [rbp-0x40], edx; cmp eax, [rsi+0x40]. Its 1000 becomes 4000 (200%): 1.1.4's 105% came back as 100%, and the
// slider's refresh after it brought it down to 50%.
constexpr std::uint8_t kModifierClampSig[] = {0x8B, 0x4D, 0xC0, 0xBA, 0xE8, 0x03, 0x00, 0x00, 0x3B, 0xCA, 0x77, 0x10,
                                              0x8B, 0xD1, 0xB8, 0xC8, 0x00, 0x00, 0x00, 0x3B, 0xC8, 0x73, 0x05, 0x89,
                                              0x45, 0xC0, 0xEB, 0x05, 0x8B, 0xC2, 0x89, 0x55, 0xC0, 0x3B, 0x46, 0x40};
constexpr std::size_t kModifierClampMaxAt = 4;   // (mov edx, imm32: its value)
constexpr std::uint32_t kModifierMax = 4000;
constexpr std::uint8_t kGetLocalStringSig[] = {0x40, 0x55, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8D, 0x6C, 0x24, 0x20, 0x48,
                                               0x89, 0x5D, 0x20, 0x48};

constexpr int kSliderId = 6;
constexpr const char* kLabelKey = "$OptionsMenu_ResolutionModifier";
constexpr std::size_t kScreenSettings = 0x1F8, kSettingsModifier = 0x40;
constexpr double kMinPercent = 50.0, kMaxPercent = 200.0, kStepPercent = 5.0;
constexpr unsigned kFlagText = 1, kFlagEnabled = 4, kFlagValue = 8, kFlagMinimum = 0x10, kFlagMaximum = 0x20,
                   kFlagStep = 0x40;

// UiMenuStateNixxesOptionScreen::SliderItemData (as AddSlider and UpdateItem read it)
struct SliderItemData {
    std::int32_t id;
    std::uint8_t labelString[0x10];   // UTF8String (+0x08): its text at +0x18
    const char* label;
    std::uint8_t hintString[0x10];    // (+0x20): its text at +0x30
    const char* hint;
    std::uint8_t enabled;             // +0x38
    std::uint8_t pad[7];
    double value, minimum, maximum, step;   // +0x40
};
static_assert(sizeof(SliderItemData) == 0x60, "SliderItemData");
struct GfxArg {   // GFxValue: its number at +0x10
    void* iface;
    std::uint32_t type, pad;
    double number;
};
struct GfxParams {   // GFxFunctionHandler::Params: its arguments at +0x20
    std::uint8_t head[0x20];
    GfxArg* args;
    std::uint32_t count;
};

using AddSliderFn = void(__fastcall*)(void*, const SliderItemData*);
using UpdateSliderFn = void(__fastcall*)(void*, int, const SliderItemData*, unsigned);
using SliderChangedFn = void(__fastcall*)(void*, GfxParams*);
using GetLocalStringFn = const char*(__fastcall*)(void*, const char*);
AddSliderFn g_origAddSlider = nullptr;
UpdateSliderFn g_origUpdateSlider = nullptr;
SliderChangedFn g_origSliderChanged = nullptr;
std::atomic<void*> g_screen{nullptr};   // the Display screen (whose AddSlider was given the modifier's)
bool g_localStringOk = false;
bool g_renderPatched = false, g_sliderHooked = false;
char g_status[160] = "not installed";
char g_label[192];

double PercentFromThousandths(double thousandths) {
    const double percent = 100.0 * std::sqrt(std::max(thousandths, 0.0) / 1000.0);
    return std::clamp(std::round(percent / kStepPercent) * kStepPercent, kMinPercent, kMaxPercent);
}
std::uint32_t ThousandthsFromPercent(double percent) {
    return static_cast<std::uint32_t>(std::lround(percent * percent / 10.0));
}

// SEH only.
std::uint32_t ScreenThousandths(void* screen) noexcept {
    __try {
        const auto* settings = *reinterpret_cast<const std::uint8_t* const*>(static_cast<std::uint8_t*>(screen) + kScreenSettings);
        return settings ? *reinterpret_cast<const std::uint32_t*>(settings + kSettingsModifier) : 1000u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 1000u;
    }
}
const char* LocalLabel() noexcept {
    if (!g_localStringOk) return nullptr;
    __try {
        void* manager = *reinterpret_cast<void**>(GameBuild::Base() + kRvaMenuManagerPtr);
        if (!manager) return nullptr;
        const char* text = reinterpret_cast<GetLocalStringFn>(GameBuild::Base() + kRvaGetLocalString)(manager, kLabelKey);
        return text && text[0] && text[0] != '$' ? text : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
// "<the game's label>: 150%" (the game's text read each time: the language can change)
const char* LabelText(double percent) {
    const char* label = LocalLabel();
    char name[128];
    std::snprintf(name, sizeof(name), "%s", label ? label : "Resolution Modifier");
    std::snprintf(g_label, sizeof(g_label), "%s: %d%%", name, static_cast<int>(std::lround(percent)));
    return g_label;
}
void MakeOurs(SliderItemData& data, double percent) {
    data.enabled = 1;
    data.value = percent;
    data.minimum = kMinPercent;
    data.maximum = kMaxPercent;
    data.step = kStepPercent;
    data.label = LabelText(percent);
}

void __fastcall HookAddSlider(void* screen, const SliderItemData* data) {
    if (screen && data && data->label && std::strcmp(data->label, kLabelKey) == 0) {
        SliderItemData ours = *data;
        const double percent = PercentFromThousandths(data->value);
        MakeOurs(ours, percent);
        g_screen.store(screen, std::memory_order_release);
        static int logged = 0;
        if (logged++ < 2)
            Log::Detailf("ResolutionScale: the options' Resolution Modifier: %d%% (the game's %u), 50%% to 200%%, enabled",
                         static_cast<int>(percent), static_cast<unsigned>(data->value));
        g_origAddSlider(screen, &ours);
        return;
    }
    g_origAddSlider(screen, data);
}

void __fastcall HookUpdateSlider(void* screen, int id, const SliderItemData* data, unsigned flags) {
    if (screen && data && id == kSliderId && screen == g_screen.load(std::memory_order_acquire)) {
        SliderItemData ours = *data;
        MakeOurs(ours, PercentFromThousandths(ScreenThousandths(screen)));
        static int logged = 0;
        if (logged++ < 8)
            Log::Detailf("ResolutionScale: the slider set again by the game (flags 0x%X, its value %.0f): %.0f%%", flags,
                         data->value, ours.value);
        // (v1.1.5) the game's flags (its value and enabled state), the label: not the range, set by AddSlider already.
        // Its minimum set again made the movie's slider answer at once with 50 (1.1.4: the setting went down to 50%).
        g_origUpdateSlider(screen, id, &ours, (flags & (kFlagValue | kFlagEnabled)) | kFlagText | kFlagEnabled);
        return;
    }
    g_origUpdateSlider(screen, id, data, flags);
}

// The arguments as the movie sent them: their count, types and numbers (v1.1.5: what found the 1.1.4 bug; Verbose).
void LogSliderArgs(const GfxParams* params) noexcept {
    static int logged = 0;
    if (logged >= 6) return;
    ++logged;
    __try {
        const unsigned n = params->count;
        double v[4]{};
        unsigned t[4]{};
        for (unsigned i = 0; i < n && i < 4; ++i) v[i] = params->args[i].number, t[i] = params->args[i].type & 0x8F;
        Log::Detailf("ResolutionScale: the slider moved: %u argument(s): [0] type %u %.4f, [1] type %u %.4f, [2] type %u %.4f, "
                    "[3] type %u %.4f", n, t[0], v[0], t[1], v[1], t[2], v[2], t[3], v[3]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall HookSliderChanged(void* screen, GfxParams* params) {
    double percent = -1.0;
    __try {
        if (screen == g_screen.load(std::memory_order_acquire) && params && params->args && params->count >= 2 &&
            static_cast<int>(params->args[0].number) == kSliderId) {
            LogSliderArgs(params);
            percent = std::clamp(std::round(params->args[1].number / kStepPercent) * kStepPercent, kMinPercent, kMaxPercent);
            params->args[1].number = static_cast<double>(ThousandthsFromPercent(percent));   // (the game stores it)
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        percent = -1.0;
    }
    g_origSliderChanged(screen, params);
    if (percent < 0.0) return;
    SliderItemData label{};
    label.id = kSliderId;
    label.label = LabelText(percent);
    g_origUpdateSlider(screen, kSliderId, &label, kFlagText);
    static int logged = 0;
    if (logged++ < 12)
        Log::Detailf("ResolutionScale: Resolution Modifier %d%% (the game's %u: %.0f%% of the pixels)",
                     static_cast<int>(percent), ThousandthsFromPercent(percent), percent * percent / 100.0);
}

bool WriteValue(std::uintptr_t rva, std::uint32_t value) {
    auto* at = reinterpret_cast<std::uint8_t*>(GameBuild::Base() + rva);
    DWORD old = 0;
    if (!VirtualProtect(at, sizeof(value), PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(at, &value, sizeof(value));
    FlushInstructionCache(GetCurrentProcess(), at, sizeof(value));
    DWORD ignored = 0;
    VirtualProtect(at, sizeof(value), old, &ignored);
    return true;
}

bool WriteNops(std::uintptr_t rva, std::size_t count) {
    auto* at = reinterpret_cast<std::uint8_t*>(GameBuild::Base() + rva);
    DWORD old = 0;
    if (!VirtualProtect(at, count, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memset(at, 0x90, count);
    FlushInstructionCache(GetCurrentProcess(), at, count);
    DWORD ignored = 0;
    VirtualProtect(at, count, old, &ignored);
    return true;
}

bool Hook(std::uintptr_t rva, const std::uint8_t* sig, std::size_t size, void* detour, void** original, const char* what) {
    if (!GameBuild::VerifyBytes(rva, sig, size)) {
        Log::Writef("ResolutionScale: %s does not match this build", what);
        return false;
    }
    if (MH_CreateHook(reinterpret_cast<void*>(GameBuild::Base() + rva), detour, original) != MH_OK) {
        Log::Writef("ResolutionScale: the hook on %s could not be created", what);
        return false;
    }
    return true;
}
}  // namespace

bool Install() {
    if (!GameBuild::IsSupportedRetail()) {
        std::snprintf(g_status, sizeof(g_status), "unavailable (not a supported game build)");
        Log::Write("ResolutionScale: unavailable (not the supported game build)");
        return false;
    }
    // the render size: the modifier in fullscreen too (the two jumps past it taken out)
    if (GameBuild::VerifyBytes(kRvaRenderRectGate1, kGateJumpSig, sizeof(kGateJumpSig)) &&
        GameBuild::VerifyBytes(kRvaRenderRectGate1 + 4, kRenderRectGate1After, sizeof(kRenderRectGate1After)) &&
        GameBuild::VerifyBytes(kRvaRenderRectGate2, kGateJumpSig, sizeof(kGateJumpSig)) &&
        GameBuild::VerifyBytes(kRvaRenderRectGate2 + 4, kRenderRectGate2After, sizeof(kRenderRectGate2After)))
        g_renderPatched = WriteNops(kRvaRenderRectGate1 + 2, 2) && WriteNops(kRvaRenderRectGate2 + 2, 2);
    else
        Log::Write("ResolutionScale: NxSwapChainImpl::ComputeGameRenderRect does not match this build; the modifier stays "
                   "windowed only");
    // (v1.1.5) the settings' check: up to 4000 (200%) kept
    bool clampRaised = false;
    if (g_renderPatched && GameBuild::VerifyBytes(kRvaModifierClamp, kModifierClampSig, sizeof(kModifierClampSig)))
        clampRaised = WriteValue(kRvaModifierClamp + kModifierClampMaxAt, kModifierMax);
    else if (g_renderPatched)
        Log::Write("ResolutionScale: the display settings' check of the modifier does not match this build; the slider stays "
                   "the game's");
    // the options' slider: only with the render patch (in fullscreen it would do nothing without it) and the check raised
    if (g_renderPatched && clampRaised) {
        g_localStringOk = GameBuild::VerifyBytes(kRvaGetLocalString, kGetLocalStringSig, sizeof(kGetLocalStringSig)) ||
                          *reinterpret_cast<const std::uint8_t*>(GameBuild::Base() + kRvaGetLocalString) == 0xE9;   // (hooked)
        const bool store = GameBuild::VerifyBytes(kRvaSliderStore, kSliderStoreSig, sizeof(kSliderStoreSig));
        bool add = false, update = false, changed = false;
        if (store) {
            add = Hook(kRvaAddSlider, kAddSliderSig, sizeof(kAddSliderSig), reinterpret_cast<void*>(&HookAddSlider),
                       reinterpret_cast<void**>(&g_origAddSlider), "UiMenuStateNixxesOptionScreen::AddSlider");
            update = add && Hook(kRvaUpdateSlider, kUpdateSliderSig, sizeof(kUpdateSliderSig),
                                 reinterpret_cast<void*>(&HookUpdateSlider), reinterpret_cast<void**>(&g_origUpdateSlider),
                                 "UiMenuStateNixxesOptionScreen::UpdateSlider");
            changed = update && Hook(kRvaSliderChanged, kSliderChangedSig, sizeof(kSliderChangedSig),
                                     reinterpret_cast<void*>(&HookSliderChanged), reinterpret_cast<void**>(&g_origSliderChanged),
                                     "UiMenuStateNixxesOptionsScreenDisplay::OnSliderValueChanged");
        } else {
            Log::Write("ResolutionScale: the Display options' slider code does not match this build; the slider stays the game's");
        }
        g_sliderHooked = add && update && changed;
        if (!g_sliderHooked) {   // (all three or none)
            if (add) MH_RemoveHook(reinterpret_cast<void*>(GameBuild::Base() + kRvaAddSlider));
            if (update) MH_RemoveHook(reinterpret_cast<void*>(GameBuild::Base() + kRvaUpdateSlider));
            if (changed) MH_RemoveHook(reinterpret_cast<void*>(GameBuild::Base() + kRvaSliderChanged));
        }
    }
    std::snprintf(g_status, sizeof(g_status), "%s; %s", g_renderPatched ? "applies in fullscreen" : "windowed only (the game's)",
                  g_sliderHooked ? "the slider 50% to 200%" : "the game's slider");
    Log::Writef("ResolutionScale: the Resolution Modifier %s%s", g_status,
                g_localStringOk || !g_sliderHooked ? "" : " (its label in English: the game's text lookup differs)");
    return g_sliderHooked;
}

const char* Status() { return g_status; }
}  // namespace ResolutionScale
