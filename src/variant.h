// Which of the two plugins this build makes. Both come from the same sources:
//   default              the instrument: oscillators, keyboard, master pitch, the factory presets
//   ZAAGBAKER_EFFECTS    the effects plugin: stereo input, the modulation envelopes and the signal
//                        path only, with one preset (Init), which is straight through
// Anything that differs between them reads these constants or is #ifdef'd on ZAAGBAKER_EFFECTS.
#pragma once

namespace zaagbaker {

#ifdef ZAAGBAKER_EFFECTS
inline constexpr bool kEffectsBuild = true;
#else
inline constexpr bool kEffectsBuild = false;
#endif

// Where this build keeps its settings and skin cache, so the two never share them.
inline constexpr const char* kFolderWindows = kEffectsBuild ? "ZAAGBAKER FX" : "ZAAGBAKER";
inline constexpr const char* kFolderLinux = kEffectsBuild ? "zaagbaker-fx" : "zaagbaker";
// Part of the skin's cache key: the two builds have different pictures for the same size.
inline constexpr const char* kVariantName = kEffectsBuild ? "effects" : "instrument";

}  // namespace zaagbaker
