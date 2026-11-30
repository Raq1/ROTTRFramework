#pragma once
// (v1.1.7) Hotkeys of the user's own for the framework's actions: the glowstick in Lara's hand, on her belt, let go
// (GlowColor::RequestHold), and the slow motion (CombatAir's slow motion button, its keyboard key). Any keyboard key, with
// Ctrl / Shift / Alt or not (not F1..F12: the framework's own and the game's), or the mouse's middle or side buttons. Set
// in the F8 menu (a button: click it, then press the key; Esc: no change; Backspace or Delete: none), kept in
// ROTTRFramework.ini [Hotkeys] as text (GlowstickHand=Ctrl+G).
//
// A press is seen in the game window's messages (Overlay's HookWndProc: HandleMessage), not while the F8 menu or the
// Cutscene Viewer takes the input, and the key still goes on to the game. A binding with Ctrl / Shift / Alt wants them
// held; one without takes the key with any of them held (Lara's sprint), unless another binding names that combination.
#include <string>

namespace Hotkeys {
enum class Action { GlowstickHand, GlowstickBelt, GlowstickLetGo, SlowMotion, Count };

// The game window's message: a binding being set takes the key (true: the message is taken, nothing else sees it); a
// bound key's press counted for its action. overlayOwnsInput: the F8 menu or the Cutscene Viewer takes the input.
bool HandleMessage(unsigned msg, unsigned long long wParam, long long lParam, bool overlayOwnsInput);
// An action's key was pressed since the last call (the presses taken).
bool TakePress(Action action);
// Its key held now (the game window in front, its Ctrl / Shift / Alt held; not while the overlay takes the input).
bool Held(Action action);
bool Bound(Action action);
std::string Name(Action action);   // "Ctrl+G", "Mouse 4"; "" none
// The F8 menu's button for an action: its key, or "Set a hotkey"; clicked: waits for a key. true: changed.
bool Edit(Action action, const char* id, float width);
// (v1.1.8) An action's own button with its hotkey in it (its key at the right, dimmed): a left click does the action
// (true), a right click waits for its key ("Press a key..." in it; Esc: no change; Backspace or Delete: none; a left
// click: stop). tooltip: what the action does (the right click's use added).
bool ActionButton(const char* label, Action action, const char* id, const char* tooltip);
}  // namespace Hotkeys
