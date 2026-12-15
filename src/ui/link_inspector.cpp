#include "ui/link_inspector.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace zaagbaker::ui {
namespace {

constexpr double kPad = 14, kLaneHeight = 124, kResultHeight = 112, kHistorySeconds = 1.0 / 30.0;
constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

struct Units {
  double scale;
  std::string unit;
  int decimals;
};

Units units_of(const Destination& d) {
  switch (d.kind) {
    case DestKind::BandGain: return {24.0, "dB", 1};
    case DestKind::BandFreq: return {5.0, "oct", 2};
    case DestKind::BandQ: return {4.0, "Q oct", 2};
    case DestKind::Level: return {100.0, "%", 0};
    case DestKind::Setting:
    case DestKind::OscSetting:
      return {d.info->mod_scale, d.info->unit, std::clamp(d.info->decimals, 0, 3)};
    default: return {1.0, "", 3};
  }
}

std::string join_unit(const std::string& number, const std::string& unit) {
  if (unit.empty()) return number;
  return unit == "%" ? number + "%" : number + " " + unit;
}

std::string signed_text(double stored, const Units& u) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%+.*f", u.decimals, stored * u.scale);
  return join_unit(buf, u.unit);
}

std::string plain_text(double value, int decimals, const std::string& unit) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.*f", decimals, value);
  return join_unit(buf, unit);
}

std::string hertz(double f) {
  char buf[32];
  if (f < 1000.0) std::snprintf(buf, sizeof buf, "%.0f Hz", f);
  else std::snprintf(buf, sizeof buf, "%.2f kHz", f / 1000.0);
  return buf;
}

std::string source_name(const Patch& p, int slot) {
  if (!p.macro[slot]) return "ENV " + std::to_string(slot + 1);
  int n = 0;
  for (int i = 0; i < mod_count(p); ++i) {
    if (!p.macro[mod_slot(p, i)]) continue;
    ++n;
    if (mod_slot(p, i) == slot) break;
  }
  return "MACRO " + std::to_string(n);
}

// The part of a destination's name after its module ("EQ 3 GAIN" -> "GAIN").
std::string short_destination(const Patch& p, int target) {
  const std::string full = destination_name(p, target);
  const std::size_t at = full.find_last_of(' ');
  return at == std::string::npos ? full : full.substr(at + 1);
}

bool in(const Rect& r, double x, double y) { return r.contains(x, y); }

}  // namespace

// ---- Building ----

LinkInspector::LinkInspector(EditorModel& model, std::string name, std::vector<int> targets, int macro, double x,
                             double y, Size window, double now)
    : model_(model), name_(std::move(name)), targets_(std::move(targets)), macro_(macro), window_(window),
      anchor_x_(x), anchor_y_(y), last_tick_(now) {
  id = "inspector";
  if (name_.empty() && macro_ >= 0) name_ = source_name(model_.preset(), macro_);
  for (auto& row : history_) std::fill(std::begin(row), std::end(row), kNaN);
  std::fill(std::begin(history_key_), std::end(history_key_), -1LL);
  std::fill(std::begin(result_history_), std::end(result_history_), kNaN);
  refresh();
  // Beside the pointer; flipped where it would leave the window.
  layout();
  double left = anchor_x_ + 22;
  if (left + kWidth > window_.w - 6) left = anchor_x_ - 22 - kWidth;
  left = std::clamp(left, 6.0, std::max(6.0, window_.w - 6 - kWidth));
  bounds_.x = std::floor(left);
  layout();
}

void LinkInspector::refresh() {
  const Patch& p = model_.preset();
  all_.clear();
  for (int r = 0; r < std::min(p.route_count, kMaxRoutes); ++r) {
    const RouteData& route = p.routes[r];
    if (route.source < 0 || route.source >= kModSources || route.target < 1) continue;
    const bool wanted = macro_ >= 0 ? route.source == macro_
                                    : std::find(targets_.begin(), targets_.end(), route.target) != targets_.end();
    if (wanted) all_.push_back({route.source, route.target});
  }
  if (all_.empty() && !(macro_ >= 0 && has_mod(p, macro_) && p.macro[macro_])) {
    closed_ = true;
    return;
  }
  scroll_ = std::clamp(scroll_, 0, scroll_max());
  const std::size_t before = lanes_.size();
  lanes_.assign(all_.begin() + std::min<std::size_t>(scroll_, all_.size()),
                all_.begin() + std::min<std::size_t>(scroll_ + kMaxLanes, all_.size()));
  // A different destination means the combined trace starts over.
  const int result_target = result_available() ? common_target() : -1;
  const uint64_t result_key =
      result_target < 0 ? 0
                        : (static_cast<uint64_t>(result_target) << 1) |
                              (destination_of(p, result_target).kind == DestKind::Level ? 1u : 0u);
  if (result_key != result_key_) {
    std::fill(std::begin(result_history_), std::end(result_history_), kNaN);
    result_key_ = result_key;
  }
  update_axes();
  if (lanes_.size() != before && bounds_.w > 0) layout();
}

void LinkInspector::layout() {
  const double lanes = std::max<std::size_t>(lanes_.size(), 1);
  const double results = result_available() ? kResultHeight : 0.0;
  const double h = head_height() + 6 + lanes * kLaneHeight + results + (scroll_max() > 0 ? 18 : 0) + 4;
  const double top = bounds_.w > 0 ? bounds_.y : anchor_y_ - 40;
  bounds_ = {bounds_.x, std::clamp(top, 6.0, std::max(6.0, window_.h - 6 - h)), kWidth, h};
}

const RouteData* LinkInspector::route_of(const Lane& lane) const {
  const Patch& p = model_.preset();
  for (int r = 0; r < std::min(p.route_count, kMaxRoutes); ++r)
    if (p.routes[r].source == lane.source && p.routes[r].target == lane.target) return &p.routes[r];
  return nullptr;
}

double LinkInspector::limit(const Lane& lane) const {
  if (scales_level(lane)) return kMaxLevelFactor;
  return 4.0 * max_strength(destination_of(model_.preset(), lane.target).kind);
}

bool LinkInspector::scales_level(const Lane& lane) const {
  return target_osc(lane.target) >= 0 && !model_.preset().macro[lane.source];
}

int LinkInspector::common_target() const {
  int target = -1;
  for (const Lane& lane : all_) {
    if (target < 0) target = lane.target;
    else if (lane.target != target) return -1;
  }
  return target;
}

bool LinkInspector::result_available() const {
  const int target = common_target();
  if (target < 0) return false;
  const Destination d = destination_of(model_.preset(), target);
  if (d.kind == DestKind::Unknown) return false;
  // A macro into an oscillator's level does not use the level-factor form below.
  if (d.kind == DestKind::Level)
    for (const Lane& lane : all_)
      if (model_.preset().macro[lane.source]) return false;
  return true;
}

double LinkInspector::contribution(const Lane& lane, const View& view, const Patch& patch) const {
  const double depth = patch.macro[lane.source] ? patch.macro_tune[lane.source].depth : 1.0;
  return view.now * depth;
}

// Where a value from `offset` sits in its own range, 0..1. Frequency-like ranges are logarithmic.
double LinkInspector::normalised_value(int target, double offset) const {
  const Patch& p = model_.preset();
  const Destination d = destination_of(p, target);
  const auto lin = [](double v, double lo, double hi) {
    return hi > lo ? std::clamp((v - lo) / (hi - lo), 0.0, 1.0) : 0.0;
  };
  const auto log = [](double v, double lo, double hi) {
    return lo > 0.0 && hi > lo && v > 0.0 ? std::clamp(std::log(v / lo) / std::log(hi / lo), 0.0, 1.0) : 0.0;
  };
  switch (d.kind) {
    case DestKind::Level: {
      const int slot = d.uid - kOscUidBase;
      return has_osc(p, slot) ? std::clamp<double>(p.osc[slot].level + offset, 0.0, 1.0) : 0.0;
    }
    case DestKind::BandGain:
    case DestKind::BandFreq:
    case DestKind::BandQ: {
      const ModuleData* m = find_module(p.rack, d.uid);
      if (!m || d.band < 0) return 0.0;
      const float o = static_cast<float>(offset);
      const BandData b = modulated_band(m->eq.band[d.band], d.kind == DestKind::BandGain ? o : 0.0f,
                                        d.kind == DestKind::BandFreq ? o : 0.0f,
                                        d.kind == DestKind::BandQ ? o : 0.0f, m->eq.mod_gain_limit);
      if (d.kind == DestKind::BandGain) return lin(b.gain_db, kMinGain, kMaxGain);
      if (d.kind == DestKind::BandFreq) return log(b.freq, kMinFreq, kMaxFreq);
      return log(b.q, kMinQ, kMaxQ);
    }
    case DestKind::OscSetting: {
      const int slot = d.uid - kOscUidBase;
      if (!has_osc(p, slot)) return 0.0;
      const Oscillator& o = p.osc[slot];
      const double moved = offset * d.info->mod_scale;
      double value = 0.0;
      switch (d.param) {
        case OscOctave: value = std::clamp<double>(o.octave + moved, -3.0, 3.0); break;
        case OscSemitone: value = std::clamp<double>(o.semi + moved, -12.0, 12.0); break;
        case OscFine: value = std::clamp<double>(o.fine + moved, -100.0, 100.0); break;
        case OscPhase: value = std::fmod(std::fmod(o.phase_deg + moved, 360.0) + 360.0, 360.0); break;
        case OscHighCut: value = std::clamp<double>(o.lowpass_hz * std::exp2(moved), 20.0, 20000.0); break;
        case OscPosition: value = std::clamp<double>(o.position + offset, 0.0, 1.0); break;
        default: value = std::clamp<double>(o.blend + offset, 0.0, 1.0); break;
      }
      if (d.param == OscBlend || d.param == OscPosition) return std::clamp(value, 0.0, 1.0);
      return d.param == OscHighCut || d.info->unit == std::string("Hz")
                 ? log(value, d.info->min, d.info->max)
                 : lin(value, d.info->min, d.info->max);
    }
    case DestKind::Setting: {
      const ModuleData* m = find_module(p.rack, d.uid);
      if (!m || d.param < 0 || d.param >= kMaxParams) return 0.0;
      const double v = std::clamp<double>(m->p[d.param] + offset * d.info->mod_scale, d.info->min, d.info->max);
      return d.info->unit == std::string("Hz") ? log(v, d.info->min, d.info->max) : lin(v, d.info->min, d.info->max);
    }
    default: return 0.0;
  }
}

LinkInspector::Result LinkInspector::combined() const {
  float env[kModSources];
  std::fill(std::begin(env), std::end(env), kModIdle);
  const bool playing = modulation_now(model_.preset(), model_.live(), env);
  return result_at(env, playing);
}

LinkInspector::Result LinkInspector::result_at(const float (&env)[kModSources], bool playing) const {
  Result out;
  out.target = common_target();
  if (out.target < 0 || !result_available()) return out;
  const Patch& p = model_.preset();
  const Destination d = destination_of(p, out.target);
  Lane probe = all_.front();
  probe.target = out.target;
  out.shown = true;
  out.active = false;
  if (d.kind == DestKind::Level) {
    out.level = true;
    const int slot = d.uid - kOscUidBase;
    const double base = has_osc(p, slot) ? std::clamp<double>(p.osc[slot].level, 0.0, 1.0) : 0.0;
    double factor = 1.0;
    for (const Lane& lane : all_) {
      const View v = view_of(lane, env, playing);
      factor *= v.now;
      out.active = out.active || v.has_now;
    }
    out.base_pct = base;
    out.result_pct = std::clamp(base * factor, 0.0, 1.0);
    out.delta_pct = out.result_pct - out.base_pct;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.0f%%", out.base_pct * 100.0);
    out.input_native = buf;
    std::snprintf(buf, sizeof buf, "%.0f%%", out.result_pct * 100.0);
    out.result_native = buf;
    std::snprintf(buf, sizeof buf, "%+.0f%%", out.delta_pct * 100.0);
    out.delta_native = buf;
  } else {
    double total = 0.0;
    for (const Lane& lane : all_) {
      const View v = view_of(lane, env, playing);
      total += contribution(lane, v, p);
      out.active = out.active || v.has_now;
    }
    out.base_pct = normalised_value(out.target, 0.0);
    out.result_pct = normalised_value(out.target, total);
    out.delta_pct = out.result_pct - out.base_pct;
    out.input_native = absolute(probe, 0.0);
    out.result_native = absolute(probe, total);
  }
  return out;
}

LinkInspector::View LinkInspector::view_of(const Lane& lane, const float (&env)[kModSources], bool playing) const {
  View v;
  const RouteData* r = route_of(lane);
  if (!r) return v;
  const Patch& p = model_.preset();
  const float value = playing ? env[lane.source] : kModIdle;
  v.has_now = value >= 0.0f && p.env[lane.source].enabled;
  if (scales_level(lane)) {
    v.a = level_endpoint(*r, false);
    v.b = level_endpoint(*r, true);
    v.base = 1.0;
    v.level = true;
    v.now = v.has_now ? std::lerp(v.a, v.b, std::clamp<double>(value, 0.0, 1.0)) : 1.0;
  } else {
    v.a = route_min(*r);
    v.b = route_max(*r);
    v.now = v.has_now ? route_shape(*r, value) : 0.0;
  }
  return v;
}

void LinkInspector::update_axes() {
  const float idle[kModSources]{};
  for (int i = 0; i < static_cast<int>(lanes_.size()); ++i) {
    const Lane& lane = lanes_[i];
    const long long key = lane.source * 1000003LL + lane.target;
    Axis& axis = axes_[i];
    const View v = view_of(lane, idle, false);
    if (v.level) {
      axis = {0.0, kMaxLevelFactor};
      axis_key_[i] = key;
      continue;
    }
    const double room = limit(lane) * 0.125;
    const double lo = std::min({v.base - room, v.a, v.b}), hi = std::max({v.base + room, v.a, v.b});
    const double pad = 0.18 * std::max(hi - lo, limit(lane) * 0.25);
    if (axis_key_[i] != key) {
      axis_key_[i] = key;
      axis = {lo - pad, hi + pad};
    } else if (drag_.zone != Zone::Track || drag_.lane != i) {
      // Typed and wheel edits can extend the scale. Live movement and releasing a drag never do.
      if (lo < axis.lo) axis.lo = lo - pad;
      if (hi > axis.hi) axis.hi = hi + pad;
    }
  }
}

// ---- Geometry ----

double LinkInspector::track_x(int lane, double value) const {
  const Rect track = zone_rect(lane, Zone::Track);
  const Axis& axis = axes_[lane];
  return track.x + 10 + (track.w - 20) * std::clamp((value - axis.lo) / (axis.hi - axis.lo), 0.0, 1.0);
}

double LinkInspector::track_end_x(int lane, bool end) const {
  const float idle[kModSources]{};
  const View v = view_of(lanes_[lane], idle, false);
  return track_x(lane, end ? v.b : v.a);
}

Rect LinkInspector::zone_rect(int lane, Zone zone) const {
  const double bx = bounds_.x + kPad, w = bounds_.w - 2 * kPad;
  const double top = bounds_.y + head_height() + 6 + lane * kLaneHeight;
  switch (zone) {
    case Zone::Close: return {bounds_.x + bounds_.w - 32, bounds_.y + 8, 22, 22};
    case Zone::Pin: return {bounds_.x + bounds_.w - 58, bounds_.y + 8, 22, 22};
    case Zone::Header: return {bounds_.x, bounds_.y, bounds_.w, 34};
    case Zone::Depth: return {bx, bounds_.y + 44, w, 22};
    case Zone::Position: return {bx, bounds_.y + 72, w - 84, 22};
    case Zone::Manual: return {bx + w - 78, bounds_.y + 72, 78, 22};
    case Zone::Remove: return {bx + w - 24, top + 2, 24, 18};
    case Zone::Invert: return {bx + w - 24 - 4 - 44, top + 2, 44, 18};
    case Zone::Track: return {bx, top + 26, w, 30};
    case Zone::MinBox: return {bx, top + 96, 92, 22};
    case Zone::MaxBox: return {bx + 98, top + 96, 92, 22};
    case Zone::Curve: return {bx + 196, top + 96, w - 196, 22};
    default: return {};
  }
}

LinkInspector::Hit LinkInspector::hit_at(double x, double y) const {
  if (!bounds_.contains(x, y)) return {};
  if (in(zone_rect(0, Zone::Close), x, y)) return {-1, Zone::Close};
  if (in(zone_rect(0, Zone::Pin), x, y)) return {-1, Zone::Pin};
  if (in(zone_rect(0, Zone::Header), x, y)) return {-1, Zone::Header};
  if (macro_ >= 0) {
    for (Zone z : {Zone::Depth, Zone::Position, Zone::Manual})
      if (in(zone_rect(0, z), x, y)) return {-1, z};
  }
  for (int i = 0; i < static_cast<int>(lanes_.size()); ++i)
    for (Zone z : {Zone::Remove, Zone::Invert, Zone::Track, Zone::MinBox, Zone::MaxBox, Zone::Curve})
      if (in(zone_rect(i, z), x, y)) return {i, z};
  return {-1, Zone::Scroll};
}

// ---- Editing ----

void LinkInspector::apply_route(const RouteData& r) {
  const auto* old = route_of({r.source, r.target});
  if (old && old->amount == r.amount && old->lo == r.lo && old->centered == r.centered && old->curve == r.curve &&
      old->level_range == r.level_range) return;
  model_.send(Edit::of_route(r));
  update_axes();
}

void LinkInspector::apply_ends(const Lane& lane, double a, double b) {
  const RouteData* current = route_of(lane);
  if (!current) return;
  const double lim = limit(lane);
  const bool level = scales_level(lane);
  a = std::clamp(a, level ? 0.0 : -lim, lim);
  b = std::clamp(b, level ? 0.0 : -lim, lim);
  RouteData r = *current;
  if (level && a == level_endpoint(r, false) && b == level_endpoint(r, true)) return;
  r.level_range = level;
  r.centered = 0;
  r.lo = static_cast<float>(a);
  r.amount = static_cast<float>(b - a);
  apply_route(r);
}

void LinkInspector::set_depth(double depth) {
  if (macro_ < 0) return;
  model_.send(Edit::of(EditKind::MacroTune, macro_, 0, static_cast<float>(std::clamp(depth, -1.0, 2.0))));
}

void LinkInspector::set_position(double position) {
  if (macro_ < 0) return;
  if (!model_.preset().macro_tune[macro_].manual) model_.send(Edit::of(EditKind::MacroTune, macro_, 2, 1.0f));
  model_.send(Edit::of(EditKind::MacroTune, macro_, 1, static_cast<float>(std::clamp(position, 0.0, 1.0))));
}

void LinkInspector::begin_edit(int lane, int which) {
  if (lane < 0 || lane >= static_cast<int>(lanes_.size())) return;
  edit_ = {lane, which, {}};
}

void LinkInspector::commit_edit() {
  if (edit_.lane < 0) return;
  const Typing typed = edit_;
  edit_ = {};
  if (typed.lane >= static_cast<int>(lanes_.size()) || typed.text.empty()) return;
  char* end = nullptr;
  const double value = std::strtod(typed.text.c_str(), &end);
  if (end == typed.text.c_str() || !std::isfinite(value)) return;
  const Lane lane = lanes_[typed.lane];
  const Units u = units_of(destination_of(model_.preset(), lane.target));
  const RouteData* r = route_of(lane);
  if (!r || u.scale == 0.0) return;
  const float idle[kModSources]{};
  const View v = view_of(lane, idle, false);
  double a = v.a, b = v.b;
  (typed.which == 0 ? a : b) = value / u.scale;
  apply_ends(lane, a, b);
}

bool LinkInspector::cancel_edit() {
  if (edit_.lane < 0) return false;
  edit_ = {};
  return true;
}

bool LinkInspector::key(const KeyEvent& e) {
  if (edit_.lane < 0) return false;
  auto accept = [&](char32_t c) {
    if ((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+') {
      if (edit_.text.size() < 12) edit_.text.push_back(static_cast<char>(c));
    }
  };
  switch (e.key) {
    case Key::Char: accept(e.ch); break;
    case Key::Text:
      for (const char c : e.text) accept(static_cast<unsigned char>(c));
      break;
    case Key::Backspace:
      if (!edit_.text.empty()) edit_.text.pop_back();
      break;
    case Key::Enter: commit_edit(); break;
    default: break;
  }
  return true;
}

bool LinkInspector::press(const MouseEvent& e) {
  const Hit h = hit_at(e.x, e.y);
  if (edit_.lane >= 0) {
    const bool same = h.lane == edit_.lane && h.zone == (edit_.which == 0 ? Zone::MinBox : Zone::MaxBox);
    if (same) return true;
    commit_edit();
  }
  if (e.button != MouseButton::Left) return true;
  drag_ = {};
  drag_.zone = h.zone;
  drag_.lane = h.lane;
  drag_.x0 = e.x;
  drag_.y0 = e.y;
  const Patch& p = model_.preset();
  float env[kModSources];
  std::fill(std::begin(env), std::end(env), kModIdle);
  switch (h.zone) {
    case Zone::Close:
      closed_ = true;
      drag_ = {};
      return true;
    case Zone::Pin:
      pinned_ = !pinned_;
      drag_ = {};
      return true;
    case Zone::Header:
      dragging_header_ = true;
      grabbed_x_ = e.x - bounds_.x;
      grabbed_y_ = e.y - bounds_.y;
      drag_ = {};
      return true;
    case Zone::Manual:
      model_.send(Edit::of(EditKind::MacroTune, macro_, 2, p.macro_tune[macro_].manual ? 0.0f : 1.0f));
      drag_ = {};
      return true;
    case Zone::Depth:
      if (e.clicks >= 2) set_depth(1.0);
      else drag_to(e);
      return true;
    case Zone::Position: drag_to(e); return true;
    default: break;
  }
  if (h.lane < 0 || h.lane >= static_cast<int>(lanes_.size())) {
    drag_ = {};
    return true;
  }
  const Lane lane = lanes_[h.lane];
  const RouteData* r = route_of(lane);
  if (!r) {
    drag_ = {};
    return true;
  }
  const View v = view_of(lane, env, false);
  switch (h.zone) {
    case Zone::Remove: {
      drag_ = {};
      model_.send(Edit::remove_route(lane.source, lane.target));
      return true;
    }
    case Zone::Invert: {
      drag_ = {};
      if (!v.level || r->level_range) {
        apply_ends(lane, v.b, v.a);
      } else {
        const LinkMode next = static_cast<LinkMode>((static_cast<int>(link_mode(*r)) + 1) % 3);
        apply_route(make_route(lane.source, lane.target, next, std::fabs(r->amount)));
      }
      return true;
    }
    case Zone::Track: {
      const Rect tr = zone_rect(h.lane, Zone::Track);
      const Axis& axis = axes_[h.lane];
      const double tx0 = tr.x + 10, tw = tr.w - 20;
      const double xa = track_x(h.lane, v.a), xb = track_x(h.lane, v.b);
      const double da = std::fabs(e.x - xa), db = std::fabs(e.x - xb);
      double a = v.a, b = v.b;
      if (std::min(da, db) <= 9) {
        drag_.handle = std::fabs(xa - xb) < 12 ? (e.y < tr.y + tr.h / 2 ? 0 : 1) : (da <= db ? 0 : 1);
      } else if (e.x > std::min(xa, xb) && e.x < std::max(xa, xb)) {
        drag_.handle = 2;
      } else {  // outside the bracket: the nearer end jumps to the click
        drag_.handle = da < db ? 0 : 1;
        const double value = axis.lo + std::clamp((e.x - tx0) / tw, 0.0, 1.0) * (axis.hi - axis.lo);
        (drag_.handle == 0 ? a : b) = value;
        apply_ends(lane, a, b);
        const View updated = view_of(lane, env, false);
        a = updated.a;
        b = updated.b;
      }
      drag_.a0 = a;
      drag_.b0 = b;
      return true;
    }
    case Zone::MinBox:
    case Zone::MaxBox:
      if (e.clicks >= 2) {
        drag_ = {};
        begin_edit(h.lane, h.zone == Zone::MinBox ? 0 : 1);
        return true;
      }
      drag_.a0 = v.a;
      drag_.b0 = v.b;
      return true;
    case Zone::Curve:
      if (v.level && r->level_range) {
        drag_ = {};
      } else if (e.clicks >= 2 && !v.level) {
        RouteData next = *r;
        next.curve = 0.0f;
        apply_route(next);
        drag_ = {};
      } else {
        drag_to(e);
      }
      return true;
    default: drag_ = {}; return true;
  }
}

void LinkInspector::drag_to(const MouseEvent& e) {
  const Patch& p = model_.preset();
  switch (drag_.zone) {
    case Zone::Depth: {
      const Rect r = zone_rect(0, Zone::Depth);
      double depth = -1.0 + 3.0 * std::clamp((e.x - r.x - 74) / std::max(1.0, r.w - 74 - 56), 0.0, 1.0);
      for (const double notch : {-1.0, 0.0, 1.0, 2.0})
        if (!e.shift && std::fabs(depth - notch) < 0.04) depth = notch;
      set_depth(depth);
      return;
    }
    case Zone::Position: {
      const Rect r = zone_rect(0, Zone::Position);
      set_position((e.x - r.x - 74) / std::max(1.0, r.w - 74 - 40));
      return;
    }
    default: break;
  }
  if (drag_.lane < 0 || drag_.lane >= static_cast<int>(lanes_.size())) return;
  const Lane lane = lanes_[drag_.lane];
  const RouteData* r = route_of(lane);
  if (!r) return;
  const double fine = e.shift ? 0.1 : 1.0;
  switch (drag_.zone) {
    case Zone::Track: {
      const Rect tr = zone_rect(drag_.lane, Zone::Track);
      const Axis& axis = axes_[drag_.lane];
      const double per_pixel = (axis.hi - axis.lo) / (tr.w - 20);
      double dv = (e.x - drag_.x0) * per_pixel * fine;
      double a = drag_.a0, b = drag_.b0;
      const double lo = std::min({axis.lo, a, b}), hi = std::max({axis.hi, a, b});
      if (drag_.handle == 0) a = std::clamp(a + dv, lo, hi);
      else if (drag_.handle == 1) b = std::clamp(b + dv, lo, hi);
      else {
        dv = std::clamp(dv, std::min(0.0, std::max(lo, -limit(lane)) - std::min(a, b)),
                        std::max(0.0, std::min(hi, limit(lane)) - std::max(a, b)));
        a += dv;
        b += dv;
      }
      // The unmodulated setting pulls an end to it: zero offset, or unity for level.
      const double pull = 5.0 * per_pixel;
      const double base = scales_level(lane) ? 1.0 : 0.0;
      if (!e.ctrl && !e.shift) {
        if (drag_.handle == 0 && std::fabs(a - base) < pull) a = base;
        if (drag_.handle == 1 && std::fabs(b - base) < pull) b = base;
      }
      apply_ends(lane, a, b);
      return;
    }
    case Zone::MinBox:
    case Zone::MaxBox: {
      const double per_pixel = max_strength(destination_of(p, lane.target).kind) / 150.0;
      const double dv = (drag_.y0 - e.y) * per_pixel * fine;
      if (drag_.zone == Zone::MinBox) apply_ends(lane, drag_.a0 + dv, drag_.b0);
      else apply_ends(lane, drag_.a0, drag_.b0 + dv);
      return;
    }
    case Zone::Curve: {
      const Rect cr = zone_rect(drag_.lane, Zone::Curve);
      const double u = std::clamp((e.x - cr.x - 6) / std::max(1.0, cr.w - 12), 0.0, 1.0);
      RouteData next = *r;
      if (scales_level(lane)) {
        // An envelope on a level: the slider is its depth.
        if (r->level_range) return;
        next.amount = static_cast<float>(r->amount < 0 ? -u : u);
      } else {
        double bend = u * 2.0 - 1.0;
        if (!e.shift && std::fabs(bend) < 0.05) bend = 0.0;
        next.curve = static_cast<float>(bend);
      }
      apply_route(next);
      return;
    }
    default: return;
  }
}

void LinkInspector::drag(const MouseEvent& e) {
  // The header carries the whole panel; it stays inside the window.
  if (dragging_header_) {
    bounds_.x = std::clamp(e.x - grabbed_x_, 6.0, std::max(6.0, window_.w - 6 - bounds_.w));
    bounds_.y = std::clamp(e.y - grabbed_y_, 6.0, std::max(6.0, window_.h - 6 - bounds_.h));
    return;
  }
  if (drag_.zone == Zone::Nowhere) return;
  drag_to(e);
}

void LinkInspector::release(const MouseEvent&) {
  drag_ = {};
  dragging_header_ = false;
}

bool LinkInspector::wheel(const WheelEvent& e) {
  if (drag_.zone != Zone::Nowhere) return true;
  if (editing()) commit_edit();
  const Hit h = hit_at(e.x, e.y);
  const double step = e.ctrl ? 0.2 : 1.0;
  if (h.zone == Zone::Depth) {
    set_depth(model_.preset().macro_tune[macro_].depth + e.steps * 0.05 * step);
    return true;
  }
  if (h.zone == Zone::Position) {
    set_position(model_.preset().macro_tune[macro_].position + e.steps * 0.02 * step);
    return true;
  }
  if (h.lane >= 0 && h.lane < static_cast<int>(lanes_.size())) {
    const Lane lane = lanes_[h.lane];
    const RouteData* r = route_of(lane);
    if (!r) return true;
    const double unit = max_strength(destination_of(model_.preset(), lane.target).kind) * 0.02 * step;
    const float idle[kModSources]{};
    const View v = view_of(lane, idle, false);
    if (h.zone == Zone::MinBox) apply_ends(lane, v.a + e.steps * unit, v.b);
    else if (h.zone == Zone::MaxBox) apply_ends(lane, v.a, v.b + e.steps * unit);
    else if ((h.zone == Zone::Curve || h.zone == Zone::Track) && !v.level) {
      RouteData next = *r;
      next.curve = static_cast<float>(std::clamp(next.curve + e.steps * 0.05 * step, -1.0, 1.0));
      apply_route(next);
    } else if (h.zone == Zone::Curve && !r->level_range) {
      RouteData next = *r;
      next.amount = std::copysign(static_cast<float>(std::clamp(level_depth(*r) + e.steps * unit, 0.0, 1.0)), r->amount);
      apply_route(next);
    }
    if (h.zone == Zone::MinBox || h.zone == Zone::MaxBox || h.zone == Zone::Curve || h.zone == Zone::Track) return true;
  }
  if (scroll_max() > 0) {
    scroll_ = std::clamp(scroll_ - static_cast<int>(std::lround(e.steps)), 0, scroll_max());
    refresh();
  }
  return true;
}

// ---- Time ----

void LinkInspector::tick(double now) {
  const double dt = std::clamp(now - last_tick_, 0.0, 0.1);
  last_tick_ = now;
  open_ = std::min(1.0, open_ + dt / kOpenSeconds);
  refresh();
  if (closed_) return;
  sample_clock_ += dt;
  if (sample_clock_ < kHistorySeconds) return;
  sample_clock_ = std::fmod(sample_clock_, kHistorySeconds);
  float env[kModSources];
  std::fill(std::begin(env), std::end(env), kModIdle);
  const bool playing = modulation_now(model_.preset(), model_.live(), env);
  const Result result = result_at(env, playing);
  bool active = result.active;
  for (const Lane& lane : lanes_) active |= view_of(lane, env, playing).has_now;
  if (active) history_tail_ = kHistory;
  else if (history_tail_ > 0) --history_tail_;
  else return;
  for (std::size_t i = 0; i < static_cast<std::size_t>(kMaxLanes); ++i) {
    if (i >= lanes_.size()) {
      history_[i][head_] = kNaN;
      continue;
    }
    const long long key = lanes_[i].source * 1000003LL + lanes_[i].target;
    if (history_key_[i] != key) {
      std::fill(std::begin(history_[i]), std::end(history_[i]), kNaN);
      history_key_[i] = key;
    }
    const View v = view_of(lanes_[i], env, playing);
    history_[i][head_] = v.has_now ? static_cast<float>(v.now) : kNaN;
  }
  result_history_[head_] = result.shown ? static_cast<float>(result.result_pct) : kNaN;
  head_ = (head_ + 1) % kHistory;
  ++samples_;
}

// ---- Drawing ----

std::string LinkInspector::absolute(const Lane& lane, double offset) const {
  const Patch& p = model_.preset();
  const Destination d = destination_of(p, lane.target);
  auto osc_of = [&]() -> const Oscillator* {
    const int slot = d.uid - kOscUidBase;
    return has_osc(p, slot) ? &p.osc[slot] : nullptr;
  };
  switch (d.kind) {
    case DestKind::BandGain:
    case DestKind::BandFreq:
    case DestKind::BandQ: {
      const ModuleData* m = find_module(p.rack, d.uid);
      if (!m || d.band < 0) return {};
      const float o = static_cast<float>(offset);
      const BandData b = modulated_band(m->eq.band[d.band], d.kind == DestKind::BandGain ? o : 0.0f,
                                        d.kind == DestKind::BandFreq ? o : 0.0f,
                                        d.kind == DestKind::BandQ ? o : 0.0f, m->eq.mod_gain_limit);
      char buf[32];
      if (d.kind == DestKind::BandGain) {
        std::snprintf(buf, sizeof buf, "%+.1f dB", b.gain_db);
        return buf;
      }
      if (d.kind == DestKind::BandFreq) return hertz(b.freq);
      std::snprintf(buf, sizeof buf, "Q %.2f", b.q);
      return buf;
    }
    case DestKind::Level: {
      const Oscillator* o = osc_of();
      if (!o) return {};
      return plain_text(100.0 * std::clamp(o->level + offset, 0.0, 1.0), 0, "%");
    }
    case DestKind::OscSetting: {
      const Oscillator* o = osc_of();
      if (!o) return {};
      const double moved = offset * d.info->mod_scale;
      switch (d.param) {
        case OscOctave: return plain_text(std::clamp(o->octave + moved, -3.0, 3.0), 2, "oct");
        case OscSemitone: return plain_text(std::clamp(o->semi + moved, -12.0, 12.0), 2, "st");
        case OscFine: return plain_text(std::clamp(o->fine + moved, -100.0, 100.0), 1, "ct");
        case OscPhase: return plain_text(std::fmod(std::fmod(o->phase_deg + moved, 360.0) + 360.0, 360.0), 1, "deg");
        case OscHighCut: return hertz(std::clamp(o->lowpass_hz * std::exp2(moved), 20.0, 20000.0));
        case OscBlend: return plain_text(100.0 * std::clamp(o->blend + offset, 0.0, 1.0), 0, "%");
        case OscPosition: return plain_text(100.0 * std::clamp(o->position + offset, 0.0, 1.0), 0, "%");
        default: return {};
      }
    }
    case DestKind::Setting: {
      const ModuleData* m = find_module(p.rack, d.uid);
      if (!m || d.param < 0 || d.param >= kMaxParams) return {};
      const double v = std::clamp<double>(m->p[d.param] + offset * d.info->mod_scale, d.info->min, d.info->max);
      return plain_text(v, std::clamp(d.info->decimals, 0, 3), d.info->unit);
    }
    default: return {};
  }
}

void LinkInspector::paint(const Painter& p) {
  const Theme& t = p.t;
  const double u = 1.0 - open_, e = 1.0 - u * u * u;
  const Patch& patch = model_.preset();
  const Color base_accent = macro_ >= 0 ? t.env(macro_) : t.primary;
  // Avoid blurring the moving background, and keep the painted controls at their hit-test
  // positions even during the opening animation.
  const Rect box = bounds_;
  p.drop_shadow(box, 14, 10, (t.light ? 0.018 : 0.035) * e);
  p.r.fill(box, 14, mix(t.panel, t.text, 0.03).with(1));
  p.r.stroke(box, 14, base_accent.with(0.75 * e), 1.2);
  if (e < 0.5) return;

  const Hit hover = hovered_ ? hit_at(hx_, hy_) : Hit{};
  auto hot = [&](int lane, Zone z) { return hover.lane == lane && hover.zone == z; };
  auto button = [&](const Rect& r, const std::string& label, bool lit, bool hovering) {
    p.r.fill(r, 6, lit ? base_accent.with(0.9) : (hovering ? mix(t.well, t.text, 0.16) : t.well));
    p.label(r.x + r.w / 2, r.y + r.h / 2 + 3.4, label, 9, lit ? t.on_primary : (hovering ? t.text : t.text_dim), true,
            Align::Center);
  };

  // The title, with the grip that carries the panel by its header.
  const bool header_hot = dragging_header_ || (hover.lane == -1 && hover.zone == Zone::Header);
  const Color grip = header_hot ? t.text : t.text_faint;
  for (int c = 0; c < 2; ++c)
    for (int r = 0; r < 3; ++r) p.r.circle(box.x + 15 + 5 * c, box.y + 15 + 5 * r, 1.4, grip);
  char count[48];
  std::snprintf(count, sizeof count, "  \xC2\xB7  %d link%s", static_cast<int>(all_.size()), all_.size() == 1 ? "" : "s");
  p.label(box.x + 32, box.y + 23, name_ + count, 11, t.text, true);
  {
    const Rect pin = zone_rect(0, Zone::Pin);
    if (pinned_) p.r.fill(pin, 7, base_accent.with(0.9));
    else if (hot(-1, Zone::Pin)) p.r.fill(pin, 7, t.well);
    p.icon("pin", pin.x + pin.w / 2, pin.y + pin.h / 2, pinned_ ? ButtonState::On : ButtonState::Off);
  }
  {
    const Rect c = zone_rect(0, Zone::Close);
    const double cx = c.x + c.w / 2, cy = c.y + c.h / 2;
    if (hot(-1, Zone::Close)) p.r.fill(c, 7, t.well);
    const Color ink = hot(-1, Zone::Close) ? t.text : t.text_dim;
    const Point s1[] = {{cx - 4, cy - 4}, {cx + 4, cy + 4}}, s2[] = {{cx - 4, cy + 4}, {cx + 4, cy - 4}};
    p.r.polyline(s1, 2, ink, 1.6);
    p.r.polyline(s2, 2, ink, 1.6);
  }

  // A macro's own controls: depth, and a position it can be held at by hand.
  if (macro_ >= 0) {
    const MacroTune& mt = patch.macro_tune[macro_];
    auto slider = [&](const Rect& r, const char* caption, double norm, const std::string& value, bool active, bool hovering,
                      double notch) {
      p.r.fill(r, 8, t.well);
      if (hovering) p.r.stroke(r, 8, base_accent.with(0.5), 1);
      p.label(r.x + 10, r.y + r.h / 2 + 3.4, caption, 8.5, t.text_dim, true);
      const double x0 = r.x + 74, x1 = r.x + r.w - (r.w > 250 ? 56 : 40), cy = r.y + r.h / 2;
      p.r.fill({x0, cy - 1.5, x1 - x0, 3}, 1.5, t.text.with(0.15));
      if (notch >= 0) p.r.fill({x0 + (x1 - x0) * notch - 0.5, cy - 5, 1, 10}, 0, t.text.with(0.35));
      p.r.fill({x0, cy - 1.5, (x1 - x0) * norm, 3}, 1.5, base_accent.with(active ? 0.9 : 0.4));
      p.r.circle(x0 + (x1 - x0) * norm, cy, hovering ? 6 : 5, active ? base_accent : mix(t.text_dim, t.well, 0.3));
      p.label(r.x + r.w - 8, cy + 3.4, value, 9.5, t.text, true, Align::Right);
    };
    char text[32];
    std::snprintf(text, sizeof text, "%+.0f%%", mt.depth * 100.0);
    slider(zone_rect(0, Zone::Depth), "DEPTH", (mt.depth - kMacroMinDepth) / (kMacroMaxDepth - kMacroMinDepth), text, true,
           hot(-1, Zone::Depth) || drag_.zone == Zone::Depth, (1.0 - kMacroMinDepth) / (kMacroMaxDepth - kMacroMinDepth));
    std::snprintf(text, sizeof text, "%.0f%%", mt.position * 100.0);
    slider(zone_rect(0, Zone::Position), "POSITION", mt.position, text, mt.manual,
           hot(-1, Zone::Position) || drag_.zone == Zone::Position, -1);
    button(zone_rect(0, Zone::Manual), mt.manual ? "MANUAL" : "AUTO", mt.manual, hot(-1, Zone::Manual));
    if (lanes_.empty())
      p.label(box.x + box.w / 2, box.y + head_height() + 50, "Nothing linked yet. Press RECORD on the macro.", 9.5,
              t.text_dim, false, Align::Center);
  }

  // The links.
  float env[kModSources];
  std::fill(std::begin(env), std::end(env), kModIdle);
  const bool playing = modulation_now(patch, model_.live(), env);
  for (int i = 0; i < static_cast<int>(lanes_.size()); ++i) {
    const Lane& lane = lanes_[i];
    const RouteData* r = route_of(lane);
    if (!r) continue;
    const Color accent = t.env(lane.source);
    const Destination d = destination_of(patch, lane.target);
    const Units units = units_of(d);
    const View v = view_of(lane, env, playing);
    const Axis axis = axes_[i];
    const double top = bounds_.y + head_height() + 6 + i * kLaneHeight;
    const double bx = bounds_.x + kPad, w = bounds_.w - 2 * kPad;

    // The header: the source, where it goes, and the lane's buttons.
    if (i > 0) p.r.fill({bx, top - 4, w, 1}, 0, t.text.with(0.08));
    p.r.circle(bx + 5, top + 11, 4, accent);
    const std::string src = source_name(patch, lane.source);
    p.label(bx + 16, top + 14, src, 10.5, accent, true);
    const double after = p.r.text_width(src.c_str(), {10.5, accent, true, Align::Left});
    p.label(bx + 24 + after, top + 14, ">  " + short_destination(patch, lane.target), 9.5, t.text_dim);
    button(zone_rect(i, Zone::Invert), v.level && !r->level_range ? "MODE" : "SWAP", false, hot(i, Zone::Invert));
    button(zone_rect(i, Zone::Remove), "DEL", false, hot(i, Zone::Remove));

    // The track: the setting in the middle of its travel, the minimum and maximum, and the source now.
    const Rect tr = zone_rect(i, Zone::Track);
    p.r.fill(tr, 8, t.well);
    const double mid = tr.y + tr.h / 2;
    auto X = [&](double value) { return track_x(i, value); };
    // Mark the unmodulated setting above the rail so it never cuts through a range handle.
    p.r.fill({X(v.base) - 2.5, tr.y + 3, 5, 2.5}, 1.25, t.text.with(0.5));
    const double xa = X(v.a), xb = X(v.b);
    const double left = std::min(xa, xb), right = std::max(xa, xb);
    p.r.fill({tr.x + 10, mid - 1, tr.w - 20, 2}, 1, t.text.with(0.12));
    p.r.fill({left, mid - 3, std::max(1.0, right - left), 6}, 3, accent.with(0.38));
    if (std::fabs(xb - xa) > 14) {  // the way it travels, minimum to maximum
      const double dir = xb > xa ? 1.0 : -1.0, ax = (xa + xb) / 2;
      const Point chevron[] = {{ax - 3 * dir, mid - 3.5}, {ax + 2 * dir, mid}, {ax - 3 * dir, mid + 3.5}};
      p.r.polyline(chevron, 3, accent.with(0.85), 1.4);
    }
    const bool grab = drag_.zone == Zone::Track && drag_.lane == i;
    const bool track_hot = hot(i, Zone::Track) || grab;
    const bool split = std::fabs(xa - xb) < 12;
    auto handle = [&](double x, bool end, bool lit) {
      const double y = mid + (split ? (end ? 4 : -4) : 0);
      const double radius = (split ? 4.0 : 5.5) + (lit ? 1.0 : 0.0);
      p.r.circle(x, y, radius, accent);
      p.r.circle(x, y, radius - 2, end ? t.on_primary : t.well);
    };
    handle(xa, false, track_hot && (!grab || drag_.handle != 1));
    handle(xb, true, track_hot && (!grab || drag_.handle != 0));
    if (v.has_now) {
      const double nx = X(v.now);
      p.r.circle(nx, tr.y + tr.h - 3.5, 2, t.text);
    }

    // The scope: the last three seconds of what the source does to the setting.
    const Rect sc{bx, top + 62, w, 26};
    p.r.fill(sc, 8, t.well);
    auto Y = [&](double value) {
      return std::clamp(sc.y + sc.h - 4 - (value - axis.lo) / (axis.hi - axis.lo) * (sc.h - 8), sc.y + 2, sc.y + sc.h - 2);
    };
    for (const double edge : {v.a, v.b}) p.r.fill({sc.x + 6, Y(edge) - 0.5, sc.w - 12, 1}, 0, accent.with(0.30));
    p.r.fill({sc.x + 6, Y(v.base) - 0.5, sc.w - 12, 1}, 0, t.text.with(0.25));
    Point run[kHistory];
    std::size_t count = 0;
    auto flush = [&] {
      if (count >= 2) p.r.polyline(run, count, accent, 1.6);
      count = 0;
    };
    for (int k = 0; k < kHistory; ++k) {
      const float value = history_[i][(head_ + k) % kHistory];
      if (std::isnan(value)) {
        flush();
        continue;
      }
      if (history_key_[i] == lane.source * 1000003LL + lane.target)
        run[count++] = {sc.x + 6 + (sc.w - 12) * k / (kHistory - 1.0), Y(value)};
    }
    flush();
    if (!v.has_now) p.label(sc.x + sc.w / 2, sc.y + sc.h / 2 + 3.4, "IDLE", 8.5, t.text_faint, true, Align::Center);

    // The minimum and maximum, and the bend.
    auto field = [&](Zone zone, int which, const char* caption) {
      const Rect b = zone_rect(i, zone);
      const bool typing = edit_.lane == i && edit_.which == which;
      const bool lit = hot(i, zone) || (drag_.zone == zone && drag_.lane == i) || typing;
      p.r.fill(b, 8, t.well);
      p.r.stroke(b, 8, typing ? accent : (lit ? accent.with(0.5) : t.text.with(0.12)), 1);
      p.label(b.x + 9, b.y + b.h / 2 + 3, caption, 8, t.text_dim, true);
      std::string text = signed_text(which == 0 ? v.a : v.b, units);
      if (v.level) text = plain_text(100.0 * (which == 0 ? v.a : v.b), 1, "%");
      if (typing) text = edit_.text + "|";
      p.label(b.x + b.w - 8, b.y + b.h / 2 + 3.6, text, 10, t.text, true, Align::Right);
    };
    field(Zone::MinBox, 0, "MIN");
    field(Zone::MaxBox, 1, "MAX");
    if (!(v.level && r->level_range)) {
      const Rect c = zone_rect(i, Zone::Curve);
      const bool lit = hot(i, Zone::Curve) || (drag_.zone == Zone::Curve && drag_.lane == i);
      const double x0 = c.x + 6, x1 = c.x + c.w - 6, cy = c.y + 16;
      double norm;
      std::string text;
      if (!v.level) {
        norm = (r->curve + 1.0) / 2.0;
        char buf[16];
        if (r->curve == 0.0f) std::snprintf(buf, sizeof buf, "LINEAR");
        else std::snprintf(buf, sizeof buf, "%+.2f", r->curve);
        text = buf;
      } else {
        norm = std::clamp<double>(std::fabs(r->amount), 0.0, 1.0);
        char buf[16];
        std::snprintf(buf, sizeof buf, "%.0f%%", 100.0 * norm);
        text = buf;
      }
      p.label(c.x, c.y + 7, v.level ? "DEPTH" : "CURVE", 8, t.text_dim, true);
      p.label(c.x + c.w, c.y + 7, text, 8, t.text, true, Align::Right);
      p.r.fill({x0, cy - 1.5, x1 - x0, 3}, 1.5, t.text.with(0.15));
      if (!v.level) p.r.fill({(x0 + x1) / 2 - 0.5, cy - 4, 1, 8}, 0, t.text.with(0.35));
      p.r.circle(x0 + (x1 - x0) * norm, cy, lit ? 6 : 5, accent);
    }

  }

  // Under all the links: what they come to together, over time and as three numbers.
  const Result combined = result_at(env, playing);
  if (combined.shown) {
    const double bx = bounds_.x + kPad, w = bounds_.w - 2 * kPad;
    const double top = bounds_.y + head_height() + 6 + lanes_.size() * kLaneHeight;
    p.r.fill({bx, top, w, 1}, 0, t.text.with(0.08));
    p.label(bx, top + 11, "COMBINED", 8.5, t.text_dim, true);

    const Rect scope{bx, top + 18, w, 30};
    p.r.fill(scope, 8, t.well);
    const auto Y = [&](double norm) {
      return scope.y + scope.h - 4 - std::clamp(norm, 0.0, 1.0) * (scope.h - 8);
    };
    p.r.fill({scope.x + 6, Y(combined.base_pct) - 0.5, scope.w - 12, 1}, 0, t.text.with(0.25));
    Point run[kHistory];
    std::size_t count = 0;
    const auto flush = [&] {
      if (count >= 2) p.r.polyline(run, count, t.primary, 1.6);
      count = 0;
    };
    for (int k = 0; k < kHistory; ++k) {
      const float value = result_history_[(head_ + k) % kHistory];
      if (std::isnan(value)) {
        flush();
        continue;
      }
      run[count++] = {scope.x + 6 + (scope.w - 12) * k / (kHistory - 1.0), Y(value)};
    }
    flush();

    const auto percent = [](double norm, bool sign) {
      char buf[32];
      std::snprintf(buf, sizeof buf, sign ? "%+.0f%%" : "%.0f%%", 100.0 * norm);
      return std::string(buf);
    };
    struct Column { const char* caption; std::string value, native; };
    const Column columns[3] = {
        {"INPUT", percent(combined.base_pct, false), combined.input_native},
        {"DELTA", percent(combined.delta_pct, true), combined.delta_native},
        {"RESULT", percent(combined.result_pct, false), combined.result_native},
    };
    const double col_y = top + 56, col_w = (w - 12) / 3;
    for (int i = 0; i < 3; ++i) {
      const Rect c{bx + i * (col_w + 6), col_y, col_w, 46};
      p.r.fill(c, 8, t.well);
      p.label(c.x + 8, c.y + 12, columns[i].caption, 8, t.text_dim, true);
      p.label(c.x + 8, c.y + 29, columns[i].value, 13, t.text, true);
      if (!columns[i].native.empty() && columns[i].native != columns[i].value)
        p.label(c.x + 8, c.y + 41, columns[i].native, 8, t.text_dim);
    }
  }
  if (scroll_max() > 0) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%d-%d of %d  \xC2\xB7  wheel to scroll", scroll_ + 1,
                  scroll_ + static_cast<int>(lanes_.size()), static_cast<int>(all_.size()));
    p.label(box.x + box.w / 2, box.y + box.h - 10, buf, 8.5, t.text_faint, false, Align::Center);
  }
}

void LinkInspector::hash(Hash& h) const {
  h.add(bounds_.x).add(bounds_.y).add(bounds_.h).add(name_).add(macro_).add(pinned_);
  h.add(result_available()).add(common_target());
}

void LinkInspector::live_hash(Hash& h) const {
  h.add(open_).add(samples_).add(scroll_).add(all_.size());
  h.add(static_cast<int>(drag_.zone)).add(drag_.lane).add(drag_.handle).add(edit_.lane).add(edit_.which).add(edit_.text);
  const Hit hover = hovered_ ? hit_at(hx_, hy_) : Hit{};
  h.add(hover.lane).add(static_cast<int>(hover.zone));
  float env[kModSources]{};
  const bool playing = modulation_now(model_.preset(), model_.live(), env);
  for (const Lane& lane : lanes_) {
    const View v = view_of(lane, env, playing);
    h.add(lane.source).add(lane.target).add(v.has_now).add(v.now);
  }
  const Result combined = result_at(env, playing);
  h.add(combined.shown).add(combined.active).add(combined.base_pct).add(combined.delta_pct).add(combined.result_pct);
}

}  // namespace zaagbaker::ui
