#pragma once
// (v1.1.4) Options > Display > Resolution Modifier in fullscreen too, from 50% to 200% of the selected resolution, its
// percentage in its label.
//
// The game's side (retail Steam RVAs; TR2_x64_final names): DisplaySettings +0x40 is the modifier in thousandths of the
// pixel count (the registry's Graphics\ResolutionModifier, 1000 by default): NxSwapChainImpl::ComputeGameRenderRect
// (0xCB3250) makes the game's render size the base one times sqrt(+0x40 / 1000), each side rounded up to even, only when
// neither exclusive nor borderless fullscreen (IsExclusiveFullscreen 0xC634A0, IsNonExclusiveFullscreen 0xC634E0): its
// two jumps past it (0xCB3319, 0xCB3325) are taken out, so it applies in every mode (borderless: on the resolution
// chosen there). UiMenuStateNixxesOptionsScreenDisplay::CreateResolutionModifierOption (0x8E2E00) adds it as slider 6
// (200 to 1000 by 50, disabled in fullscreen) through UiMenuStateNixxesOptionScreen::AddSlider (0x8D9140); UpdateItems
// sets its value and enabled state through UpdateSlider (0x962F10, flags 4 enabled, 8 value); the screen's
// OnSliderValueChanged (0x92C310) stores the value into both of its settings (+0x1E8, +0x1F8: +0x40) and applies them
// (NxApp vfunc +0x100). (v1.1.5) The function taking new display settings (0xC86530) keeps the modifier within
// 200..1000 (0xC8704E): its 1000 is made 4000.
// Here the slider is per side, in percent: 50 to 200 by 5 (100: the selected resolution), always enabled, its label the
// game's "Resolution Modifier" (MenuManager::GetLocalString) and the percentage; a value chosen is stored as the game's
// thousandths of the pixel count (percent squared / 10: 50% 250, 200% 4000).
namespace ResolutionScale {
// Before the hooks are enabled (MH_ALL_HOOKS): the render size patch and the options' hooks. False: none made.
bool Install();
const char* Status();
}  // namespace ResolutionScale
