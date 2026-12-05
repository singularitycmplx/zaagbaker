// The places an envelope can be linked to: their names, the ways of modulating them and how a
// strength reads in their own units. A route's target is a module parameter (target_key).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "rack/patch.h"

namespace zaagbaker::ui {

enum class LinkMode : uint8_t { Up, Down, Center };

inline LinkMode link_mode(const RouteData& r) {
  return r.centered ? LinkMode::Center : (r.amount < 0 ? LinkMode::Down : LinkMode::Up);
}
inline RouteData make_route(int env, int target, LinkMode mode, float strength) {
  return {env, target, mode == LinkMode::Down ? -strength : strength, mode == LinkMode::Center ? 1 : 0};
}
// The position of `target` in an envelope's links, or -1.
inline int find_link(const EnvLinks& links, int target) {
  for (int i = 0; i < links.count; ++i)
    if (links.routes[i].target == target) return i;
  return -1;
}

enum class DestKind : uint8_t {
  BandGain, BandFreq, BandQ,
  Setting,  // a module's parameter
  Level,    // an oscillator's level
  OscSetting,
  Unknown   // no such module or parameter
};

struct Destination {
  DestKind kind = DestKind::Unknown;
  int uid = 0;
  int band = -1;   // EQ bands
  int param = -1;  // Setting
  const ParamInfo* info = nullptr;
};

inline Destination destination_of(const Patch& patch, int target) {
  const Rack& rack = patch.rack;
  if (osc_target_index(patch, target) >= 0) {
    const int param = target_param(target);
    if (param == OscLevel) return {DestKind::Level, target_uid(target), -1, -1, nullptr};
    return {DestKind::OscSetting, target_uid(target), -1, param, &kOscTargetInfo[param]};
  }
  const ModuleData* m = valid_target(patch, target) ? find_module(rack, target_uid(target)) : nullptr;
  if (!m) return {};
  const int param = target_param(target);
  if (m->type == ModuleType::Eq) return {static_cast<DestKind>(param % 3), m->uid, param / 3, -1, nullptr};
  return {DestKind::Setting, m->uid, -1, param, &module_info(m->type).param[param]};
}

// "EQ 3 GAIN", "SAT DRIVE", "FLANGER FEEDBACK".
inline std::string destination_name(const Patch& patch, int target) {
  const Rack& rack = patch.rack;
  const Destination d = destination_of(patch, target);
  if (d.kind == DestKind::Unknown) return "?";
  if (d.kind == DestKind::Level) return osc_name(patch, target_osc(target)) + " LEVEL";
  if (d.kind == DestKind::OscSetting) return osc_name(patch, osc_target_index(patch, target)) + " " + d.info->name;
  const std::string module = module_short_name(rack, d.uid);
  if (d.kind == DestKind::Setting) return module + " " + d.info->name;
  static constexpr const char* kWhat[3] = {" GAIN", " FREQ", " Q"};
  return module + " " + std::to_string(d.band + 1) + kWhat[static_cast<int>(d.kind)];
}

// The strength slider's range (the stored amount), and what a new link starts at.
inline float max_strength(DestKind k) { return k == DestKind::BandGain ? 4.0f : 1.0f; }
inline float default_strength(DestKind k) {
  switch (k) {
    case DestKind::BandGain: return 0.5f;   // 12 dB
    case DestKind::BandFreq: return 0.2f;   // one octave
    case DestKind::Level: return 1.0f;      // the level follows the envelope completely
    default: return 0.25f;
  }
}

// A strength in the destination's units (see modulated_band and ParamInfo::mod_scale).
inline std::string strength_text(const Destination& d, float strength) {
  char buf[48];
  const double s = strength;
  switch (d.kind) {
    case DestKind::BandGain: std::snprintf(buf, sizeof buf, "%.1f dB", s * 24.0); break;
    case DestKind::BandFreq: std::snprintf(buf, sizeof buf, "%.2f oct", s * 5.0); break;
    case DestKind::BandQ: std::snprintf(buf, sizeof buf, "x%.2f", std::exp2(s * 4.0)); break;
    case DestKind::Level: std::snprintf(buf, sizeof buf, "%.0f %%", std::min(1.0, s) * 100.0); break;
    case DestKind::OscSetting:
    case DestKind::Setting: {
      const double v = s * d.info->mod_scale;
      const std::string unit = d.info->unit;
      if (unit == "%") std::snprintf(buf, sizeof buf, "%.0f %%", v);
      else std::snprintf(buf, sizeof buf, "%.2f%s%s", v, unit.empty() ? "" : " ", unit.c_str());
      break;
    }
    default: std::snprintf(buf, sizeof buf, "%.3f", s); break;
  }
  return buf;
}

}  // namespace zaagbaker::ui
