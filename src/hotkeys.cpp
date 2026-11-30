// (v1.1.7) The user's own hotkeys for the framework's actions (see hotkeys.h).
#include "hotkeys.h"

#include "log.h"
#include "overlay.h"

#include <Windows.h>
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace Hotkeys {
namespace {
constexpr int kCount = static_cast<int>(Action::Count);
// an action's key: vk (bits 0-7), Ctrl 0x100, Shift 0x200, Alt 0x400; 0: none
constexpr int kCtrl = 0x100, kShift = 0x200, kAlt = 0x400;
constexpr const char* kIniNames[kCount] = {"GlowstickHand", "GlowstickBelt", "GlowstickLetGo", "SlowMotion"};
constexpr const char* kActionNames[kCount] = {"glowstick in her hand", "glowstick on her belt", "let go of the glowstick", "slow motion"};
constexpr ULONGLONG kPressLifeMs = 500;   // (a press the game thread did not take by then is dropped: no late action)

std::atomic<int> g_keys[kCount];
std::atomic<ULONGLONG> g_pressedAt[kCount];   // the last press's time
std::atomic<unsigned> g_presses[kCount];       // presses so far, and the count taken (a tick's time can hold two)
std::atomic<unsigned> g_taken[kCount];
std::atomic<int> g_capturing{-1};   // the action whose key is being set (-1: none)
std::mutex g_noteMutex;
std::string g_note;                 // said under the button while setting (a key refused)
std::once_flag g_loaded;

const char* IniPath() {
    static char path[MAX_PATH]{};
    if (path[0]) return path;
    char root[MAX_PATH]{};
    GetModuleFileNameA(nullptr, root, MAX_PATH);
    char* slash = root;
    for (char* p = root; *p; ++p)
        if (*p == '\\' || *p == '/') slash = p + 1;
    *slash = '\0';
    strcpy_s(path, root);
    strcat_s(path, "ROTTRFramework.ini");
    return path;
}

struct Named {
    int vk;
    const char* name;
};
// (no '+' in a name: it joins the parts in the INI)
constexpr Named kNames[] = {
    {VK_SPACE, "Space"},       {VK_TAB, "Tab"},          {VK_CAPITAL, "Caps Lock"}, {VK_RETURN, "Enter"},
    {VK_INSERT, "Insert"},     {VK_HOME, "Home"},        {VK_END, "End"},           {VK_PRIOR, "Page Up"},
    {VK_NEXT, "Page Down"},    {VK_UP, "Up"},            {VK_DOWN, "Down"},         {VK_LEFT, "Left"},
    {VK_RIGHT, "Right"},       {VK_MULTIPLY, "Num *"},   {VK_ADD, "Num Plus"},      {VK_SUBTRACT, "Num -"},
    {VK_DECIMAL, "Num ."},     {VK_DIVIDE, "Num /"},     {VK_OEM_1, ";"},           {VK_OEM_PLUS, "="},
    {VK_OEM_COMMA, ","},       {VK_OEM_MINUS, "-"},      {VK_OEM_PERIOD, "."},      {VK_OEM_2, "/"},
    {VK_OEM_3, "`"},           {VK_OEM_4, "["},          {VK_OEM_5, "\\"},          {VK_OEM_6, "]"},
    {VK_OEM_7, "'"},           {VK_OEM_102, "<>"},       {VK_PAUSE, "Pause"},       {VK_SCROLL, "Scroll Lock"},
    {VK_APPS, "Menu"},         {VK_MBUTTON, "Mouse 3"},  {VK_XBUTTON1, "Mouse 4"},  {VK_XBUTTON2, "Mouse 5"},
};

std::string KeyName(int vk) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, char(vk));
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "Num " + std::to_string(vk - VK_NUMPAD0);
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    for (const auto& n : kNames)
        if (n.vk == vk) return n.name;
    return "#" + std::to_string(vk);
}

std::string Text(int packed) {
    if (!(packed & 0xFF)) return {};
    std::string s;
    if (packed & kCtrl) s += "Ctrl+";
    if (packed & kShift) s += "Shift+";
    if (packed & kAlt) s += "Alt+";
    return s + KeyName(packed & 0xFF);
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string Trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && s[a] == ' ') ++a;
    while (b > a && s[b - 1] == ' ') --b;
    return s.substr(a, b - a);
}

int Parse(const std::string& text) {
    int mods = 0;
    std::size_t at = 0;
    std::string last;
    while (true) {
        const std::size_t plus = text.find('+', at);
        const std::string part = Trim(text.substr(at, plus == std::string::npos ? std::string::npos : plus - at));
        if (plus == std::string::npos) {
            last = part;
            break;
        }
        const std::string l = Lower(part);
        if (l == "ctrl" || l == "control") mods |= kCtrl;
        else if (l == "shift") mods |= kShift;
        else if (l == "alt") mods |= kAlt;
        else return 0;
        at = plus + 1;
    }
    if (last.empty()) return 0;
    int vk = 0;
    const std::string l = Lower(last);
    if (last.size() == 1 && std::isalnum(static_cast<unsigned char>(last[0]))) vk = std::toupper(static_cast<unsigned char>(last[0]));
    else if (l[0] == '#') vk = std::atoi(l.c_str() + 1);
    else if (l.rfind("num ", 0) == 0 && l.size() == 5 && std::isdigit(static_cast<unsigned char>(l[4]))) vk = VK_NUMPAD0 + (l[4] - '0');
    else if (l[0] == 'f' && l.size() <= 3 && std::isdigit(static_cast<unsigned char>(l[1]))) vk = VK_F1 + std::atoi(l.c_str() + 1) - 1;
    else
        for (const auto& n : kNames)
            if (Lower(n.name) == l) vk = n.vk;
    return vk > 0 && vk < 256 ? (vk | mods) : 0;
}

void Load() {
    for (int a = 0; a < kCount; ++a) {
        char text[64]{};
        GetPrivateProfileStringA("Hotkeys", kIniNames[a], "", text, sizeof(text), IniPath());
        g_keys[a].store(Parse(text));
        if (g_keys[a].load()) Log::Detailf("Hotkeys: %s = %s", kIniNames[a], Text(g_keys[a].load()).c_str());
    }
}
void EnsureLoaded() { std::call_once(g_loaded, Load); }

void Save(int action) {
    const std::string text = Text(g_keys[action].load());
    WritePrivateProfileStringA("Hotkeys", kIniNames[action], text.c_str(), IniPath());
    Log::Writef("Hotkeys: %s set to %s", kActionNames[action], text.empty() ? "none" : text.c_str());
}

bool IsModifier(int vk) {
    return vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU || vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_LCONTROL ||
           vk == VK_RCONTROL || vk == VK_LMENU || vk == VK_RMENU || vk == VK_LWIN || vk == VK_RWIN;
}

int HeldModifiers() {   // (as the message being handled sees them)
    return (GetKeyState(VK_CONTROL) < 0 ? kCtrl : 0) | (GetKeyState(VK_SHIFT) < 0 ? kShift : 0) | (GetKeyState(VK_MENU) < 0 ? kAlt : 0);
}

void SetNote(const std::string& note) {
    std::lock_guard<std::mutex> lock(g_noteMutex);
    g_note = note;
}

bool GameWindowInFront() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}
}  // namespace

bool HandleMessage(unsigned msg, unsigned long long wParam, long long lParam, bool overlayOwnsInput) {
    EnsureLoaded();
    int vk = 0;
    bool down = false, repeat = false;
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        vk = int(wParam & 0xFF), down = true, repeat = (lParam & (1ll << 30)) != 0;
        // (the left / right variants: as the plain key)
    } else if (msg == WM_MBUTTONDOWN) {
        vk = VK_MBUTTON, down = true;
    } else if (msg == WM_XBUTTONDOWN) {
        vk = HIWORD(wParam) == XBUTTON2 ? VK_XBUTTON2 : VK_XBUTTON1, down = true;
    }
    // a key being set: the next key pressed is it (its other messages taken too: ImGui does not type it)
    const int capturing = g_capturing.load();
    if (capturing >= 0 && capturing < kCount) {
        const bool keyMessage = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN || msg == WM_KEYUP || msg == WM_SYSKEYUP ||
                                msg == WM_CHAR || msg == WM_SYSCHAR;
        if (!down || repeat) return keyMessage;
        if (vk == VK_F8) {   // (the menu's own key: closes it, and nothing is set)
            g_capturing.store(-1);
            return false;
        }
        if (vk == VK_ESCAPE) {
            g_capturing.store(-1);
        } else if (vk == VK_BACK || vk == VK_DELETE) {
            g_keys[capturing].store(0);
            Save(capturing);
            g_capturing.store(-1);
        } else if (IsModifier(vk)) {
            // (held for a combination: the key with it is waited for)
        } else if (vk >= VK_F1 && vk <= VK_F12) {
            SetNote(KeyName(vk) + " is the framework's or the game's own key: choose another one");
        } else {
            // (v1.1.9) one key, one action: another action that had it loses it (1.1.8: both ran, belt and let go)
            const int key = vk | HeldModifiers();
            for (int other = 0; other < kCount; ++other)
                if (other != capturing && g_keys[other].load() == key) {
                    g_keys[other].store(0);
                    Log::Writef("Hotkeys: %s taken from %s (one key, one action)", Text(key).c_str(), kActionNames[other]);
                    Save(other);
                }
            g_keys[capturing].store(key);
            Save(capturing);
            g_capturing.store(-1);
        }
        return true;
    }
    if (!down || repeat || overlayOwnsInput || !vk) return false;
    // the actions whose key this is: the ones naming exactly the modifiers held; else every one whose modifiers are held
    const int held = HeldModifiers();
    int exact = 0, loose = 0;   // (bits: actions)
    for (int a = 0; a < kCount; ++a) {
        const int k = g_keys[a].load(std::memory_order_relaxed);
        if (!k || (k & 0xFF) != vk) continue;
        const int need = k & (kCtrl | kShift | kAlt);
        if ((need & held) != need) continue;
        if (need == held) exact |= 1 << a;
        else loose |= 1 << a;
    }
    const int fire = exact ? exact : loose;
    const ULONGLONG now = GetTickCount64();
    for (int a = 0; a < kCount; ++a)
        if (fire & (1 << a)) {
            g_pressedAt[a].store(now);
            g_presses[a].fetch_add(1);
            Log::Detailf("Hotkeys: %s (%s)", kActionNames[a], Text(g_keys[a].load()).c_str());
        }
    return false;   // (the key goes on to the game)
}

bool TakePress(Action action) {
    const int a = static_cast<int>(action);
    if (a < 0 || a >= kCount) return false;
    const unsigned presses = g_presses[a].load();
    if (presses == g_taken[a].load()) return false;
    g_taken[a].store(presses);
    return GetTickCount64() - g_pressedAt[a].load() <= kPressLifeMs;
}

bool Held(Action action) {
    EnsureLoaded();
    const int a = static_cast<int>(action);
    if (a < 0 || a >= kCount) return false;
    const int k = g_keys[a].load(std::memory_order_relaxed);
    if (!k || Overlay::OwnsInput() || !GameWindowInFront()) return false;
    if ((GetAsyncKeyState(k & 0xFF) & 0x8000) == 0) return false;
    if ((k & kCtrl) && (GetAsyncKeyState(VK_CONTROL) & 0x8000) == 0) return false;
    if ((k & kShift) && (GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0) return false;
    if ((k & kAlt) && (GetAsyncKeyState(VK_MENU) & 0x8000) == 0) return false;
    return true;
}

bool Bound(Action action) {
    EnsureLoaded();
    const int a = static_cast<int>(action);
    return a >= 0 && a < kCount && g_keys[a].load() != 0;
}

std::string Name(Action action) {
    EnsureLoaded();
    const int a = static_cast<int>(action);
    return a >= 0 && a < kCount ? Text(g_keys[a].load()) : std::string();
}

bool Edit(Action action, const char* id, float width) {
    EnsureLoaded();
    const int a = static_cast<int>(action);
    if (a < 0 || a >= kCount) return false;
    static int s_seen[kCount] = {-1, -1, -1, -1};
    if (s_seen[a] < 0) s_seen[a] = g_keys[a].load();
    const bool capturing = g_capturing.load() == a;
    const std::string name = Text(g_keys[a].load());
    const std::string label = (capturing ? std::string("Press a key...") : name.empty() ? std::string("Set a hotkey") : name) + "##" + id;
    if (capturing) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    if (ImGui::Button(label.c_str(), ImVec2(width, 0))) {
        g_capturing.store(capturing ? -1 : a);
        SetNote({});
    }
    if (capturing) ImGui::PopStyleColor();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip(capturing ? "Press the key (with Ctrl / Shift / Alt, or not), or the mouse's middle or side button.\n"
                                      "Esc: no change. Backspace or Delete: no hotkey. Click again: stop."
                                    : "Click, then press a key for it. The key still reaches the game too.\n"
                                      "Kept in ROTTRFramework.ini [Hotkeys].");
    if (capturing) {
        std::string note;
        {
            std::lock_guard<std::mutex> lock(g_noteMutex);
            note = g_note;
        }
        if (!note.empty()) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "%s", note.c_str());
    }
    const int now = g_keys[a].load();
    const bool changed = now != s_seen[a];
    s_seen[a] = now;
    return changed;
}

bool ActionButton(const char* label, Action action, const char* id, const char* tooltip) {
    EnsureLoaded();
    const int a = static_cast<int>(action);
    if (a < 0 || a >= kCount) return false;
    const bool capturing = g_capturing.load() == a;
    const std::string key = Text(g_keys[a].load());
    const ImGuiStyle& style = ImGui::GetStyle();
    const char* shown = capturing ? "Press a key..." : label;
    const float labelWidth = ImGui::CalcTextSize(shown).x;
    const float keyWidth = !capturing && !key.empty() ? ImGui::CalcTextSize(key.c_str()).x : 0.0f;
    const float gap = keyWidth > 0.0f ? ImGui::GetFontSize() * 0.9f : 0.0f;
    const ImVec2 size(labelWidth + gap + keyWidth + style.FramePadding.x * 2.0f, 0.0f);
    // (the label at the left, the key drawn at the right, dimmed)
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.0f, 0.5f));
    if (capturing) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    const bool clicked = ImGui::Button((std::string(shown) + "##" + id).c_str(), size);
    if (capturing) ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    if (keyWidth > 0.0f) {   // (the text's color, faded: readable on the button hovered too)
        const ImVec2 max = ImGui::GetItemRectMax(), min = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText(ImVec2(max.x - style.FramePadding.x - keyWidth, min.y + style.FramePadding.y),
                                            ImGui::GetColorU32(ImGuiCol_Text, 0.6f), key.c_str());
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) {
        g_capturing.store(capturing ? -1 : a);
        SetNote({});
    }
    if (clicked && capturing) {   // (a left click while waiting: no key set, the action not done)
        g_capturing.store(-1);
        return false;
    }
    if (capturing) {   // (a key refused: said at the mouse)
        std::string note;
        {
            std::lock_guard<std::mutex> lock(g_noteMutex);
            note = g_note;
        }
        ImGui::SetTooltip("%s", note.empty() ? "Press its key (with Ctrl / Shift / Alt or not),\n"
                                               "or the mouse's middle or side button.\n"
                                               "Esc: no change. Backspace or Delete: no hotkey. Click: stop."
                                             : note.c_str());
    } else if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        ImGui::SetTooltip("%s\n\n%s", tooltip ? tooltip : "",
                          key.empty() ? "No hotkey. Right click: set one." : ("Hotkey: " + key + ". Right click: change it.").c_str());
    }
    return clicked && !capturing;
}
}  // namespace Hotkeys
