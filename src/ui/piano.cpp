#include "ui/piano.h"
#include "ui/popup_menu.h"
#include "ui/special_assignment.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <utility>

namespace zaagbaker::ui {
namespace {

bool is_black(int pitch) {
  const int n = pitch % 12;
  return n == 1 || n == 3 || n == 6 || n == 8 || n == 10;
}

// The white keys from the lowest note up to (not including) `pitch`.
int whites_before(int pitch) {
  int n = 0;
  for (int p = Piano::kLow; p < pitch; ++p) n += !is_black(p);
  return n;
}

constexpr int kWhiteKeys = 43;   // C2 to C8
constexpr double kBlackWidth = 0.62, kBlackHeight = 0.62;  // of a white key
const Color kBakeColor = rgb(0x5ed67a);  // as the baker's key markers

}  // namespace

Piano::Piano(EditorModel& model) : model_(model) { id = "piano"; }

// Keys are laid out in whole white-key widths; a black key sits on the line between the white
// keys on either side of it.
Rect Piano::key_rect(int pitch) const {
  const double ww = bounds_.w / kWhiteKeys;
  if (!is_black(pitch)) return {bounds_.x + whites_before(pitch) * ww, bounds_.y, ww, bounds_.h};
  const double bw = ww * kBlackWidth;
  return {bounds_.x + whites_before(pitch) * ww - bw / 2, bounds_.y, bw, bounds_.h * kBlackHeight};
}

int Piano::key_at(double x, double y) const {
  for (int p = kLow; p <= kHigh; ++p)  // black keys are on top of the white ones
    if (is_black(p) && key_rect(p).contains(x, y)) return p;
  for (int p = kLow; p <= kHigh; ++p)
    if (!is_black(p) && key_rect(p).contains(x, y)) return p;
  return -1;
}

bool Piano::down(int pitch) const {
  if (pitch == held_) return true;
  const LiveState* live = model_.live();
  return live && live->key_down[pitch].load(std::memory_order_relaxed);
}

void Piano::start(int pitch) {
  held_ = pitch;
  model_.play(pitch, true, static_cast<float>(kVelocity));
}

void Piano::stop() {
  if (held_ >= 0) model_.play(held_, false, 0.0f);
  held_ = -1;
}

bool Piano::press(const MouseEvent& e) {
  const int key = key_at(e.x, e.y);
  if (key < 0) return false;
  if (e.button == MouseButton::Right) {
    if (const auto* live = model_.live(); live && live->freeze_setup.load() == 2) return true;
    MenuItem item;
    item.label = "Set as Ideal Note";
    item.action = [this, key] { model_.send(Edit::of(EditKind::IdealNote, 0, 0, static_cast<float>(key))); };
    model_.open_menu({item}, "NOTE", e.x, bounds_.y - (PopupMenu::kPad * 2 + PopupMenu::kTitle + PopupMenu::kItem) - 4);
    return true;
  }
  if (e.button != MouseButton::Left) return false;
  if (e.ctrl) {
    drag_origin_ = key;
    drag_x_ = e.x;
    drag_y_ = e.y;
    return true;
  }
  start(key);
  return true;
}

void Piano::hover(double x, double y) {
  hovered_ = true;
  const int note = key_at(x, y);
  model_.hover_special_assignment(note, note >= 0 ? key_rect(note) : Rect{});
}

// Sliding onto another key releases the one before and plays the next; off the keys, it releases.
void Piano::drag(const MouseEvent& e) {
  if (drag_origin_ >= 0) {
    if (e.ctrl && std::hypot(e.x - drag_x_, e.y - drag_y_) >= 6.0 &&
        block_of(model_.preset()).has(drag_origin_)) {
      const int origin = std::exchange(drag_origin_, -1);
      model_.drag_baked_key(origin);
    }
    return;
  }
  if (held_ < 0) return;
  const int key = key_at(e.x, e.y);
  if (key == held_) return;
  stop();
  if (key >= 0) start(key);
}

void Piano::release(const MouseEvent&) { drag_origin_ = -1; stop(); }

void Piano::cancel() {
  drag_origin_ = -1;
  stop();
  hovered_ = false;
}

// The guessed note's dot: it moves, grows and trails sparks. Each tick is a frame of that animation.
double Piano::random() {
  seed_ = seed_ * 1664525u + 1013904223u;
  return static_cast<double>(seed_ >> 8) / 16777216.0;
}

BakeBlock Piano::bake_draft() const {
  BakeBlock draft;
  const LiveState* live = model_.live();
  if (!live || live->bake_preview.load(std::memory_order_relaxed) < 0) return draft;
  draft.anchor = live->bake_preview.load(std::memory_order_relaxed);
  draft.below = live->bake_preview_below.load(std::memory_order_relaxed);
  draft.above = live->bake_preview_above.load(std::memory_order_relaxed);
  return draft;
}

BakeBlock Piano::bake_block() const {
  const BakeBlock draft = bake_draft();
  return draft.anchor >= 0 ? draft : block_of(model_.preset());
}

void Piano::tick_bake(double dt) {
  const LiveState* live = model_.live();
  const bool busy = live && bake_block().anchor >= 0 && live->bake_busy.load(std::memory_order_acquire);
  bake_presence_ += ((busy ? 1.0 : 0.0) - bake_presence_) * (1.0 - std::exp(-dt * (busy ? 14.0 : 4.0)));
  if (!busy && bake_presence_ < 0.01) bake_presence_ = 0.0;
  bool moving = busy || bake_presence_ > 0.0;
  for (int i = 0; i < dsp::kBakeSlots; ++i) {
    const double target = live ? std::clamp<double>(live->bake_progress[i].load(std::memory_order_relaxed), 0.0, 1.0) : 0.0;
    if (target < bake_fill_[i] - 0.25 || bake_presence_ == 0.0) bake_fill_[i] = 0.0;  // starting over
    if (bake_presence_ > 0.0) bake_fill_[i] += (target - bake_fill_[i]) * (1.0 - std::exp(-dt * 12.0));
    const bool done = target >= 1.0;
    if (done && !bake_done_[i] && bake_presence_ > 0.1) bake_flash_[i] = 1.0;
    bake_done_[i] = done;
    bake_flash_[i] *= std::exp(-dt * 5.0);
    if (bake_flash_[i] < 0.01) bake_flash_[i] = 0.0;
    moving = moving || bake_flash_[i] > 0.0;
  }
  bake_animating_ = moving;
}

void Piano::paint_bake_key(const Painter& p, int pitch, const Rect& key, bool black) const {
  const BakeBlock block = bake_block();
  if (!block.has(pitch)) return;
  const int i = pitch - block.anchor + dsp::kBakeMaxReach;
  const double presence = bake_presence_, flash = bake_flash_[i];
  if (presence <= 0.0 && flash <= 0.0) return;
  const Color hot = mix(kBakeColor, rgb(0xFFFFFF), black ? 0.7 : 0.35);
  const double corner = black ? 2 : 3;
  if (presence > 0.0) {
    p.r.fill(key, corner, kBakeColor.with(0.10 * presence));
    const double height = key.h * bake_fill_[i];
    const double top = key.y + key.h - height;
    if (height > 1.0)
      p.r.gradient({key.x, top, key.w, height}, std::min(corner, height / 2),
                   kBakeColor.with(0.70 * presence), kBakeColor.with(0.28 * presence));
    // The band of light: one pass over the keys in a little under a second.
    const double ww = bounds_.w / kWhiteKeys;
    const double from = key_rect(std::max(kLow, block.lo())).x - 2 * ww;
    const Rect last = key_rect(std::min(kHigh, block.hi()));
    const double span = last.x + last.w + 2 * ww - from;
    const double at = from + span * std::fmod(last_tick_ * 1.15, 1.0);
    const double d = (key.x + key.w / 2 - at) / (1.15 * ww);
    p.r.fill(key, corner, hot.with(0.55 * std::exp(-d * d) * presence));
    if (height > 1.0 && bake_fill_[i] < 0.99) {  // the glowing top of the fill
      p.r.fill({key.x, top - 2, key.w, 6}, 2, kBakeColor.with(0.30 * presence));
      p.r.fill({key.x + 1, top, key.w - 2, 2}, 1, hot.with(0.95 * presence));
    }
  }
  if (flash > 0.0) p.r.fill(key, corner, hot.with(0.80 * flash));
}

// A thin bar along the top of the keys: how far the whole bake is.
void Piano::paint_bake_rail(const Painter& p) const {
  const BakeBlock block = bake_block();
  if (block.anchor < 0 || bake_presence_ <= 0.0) return;
  const Rect first = key_rect(std::max(kLow, block.lo()));
  const Rect last = key_rect(std::min(kHigh, block.hi()));
  const Rect rail{first.x + 1, bounds_.y, last.x + last.w - first.x - 2, 3};
  double done = 0.0;
  for (int s = dsp::kBakeMaxReach - block.below; s <= dsp::kBakeMaxReach + block.above; ++s)
    done += bake_fill_[s] / block.count();
  p.r.fill(rail, 1.5, rgb(0x000000).with(0.55 * bake_presence_));
  const double width = rail.w * std::clamp(done, 0.0, 1.0);
  if (width < 1.0) return;
  p.r.fill({rail.x, rail.y, width, rail.h}, 1.5, kBakeColor.with(bake_presence_));
  p.r.circle(rail.x + width, rail.y + 1.5, 4.5, kBakeColor.with(0.30 * bake_presence_));
  p.r.circle(rail.x + width, rail.y + 1.5, 1.8, rgb(0xFFFFFF).with(0.95 * bake_presence_));
}

void Piano::tick(double now) {
  const double dt = last_tick_ < 0 ? 0.0 : std::min(now - last_tick_, 0.1);
  last_tick_ = now;
  tick_bake(dt);
  const int guess = model_.suggested_note();
  const bool known = guess >= kLow && guess <= kHigh;
  const double confidence = std::clamp(model_.suggested_confidence(), 0.0, 1.0);
  // Sure of the note, the dot is big; unsure, it is small; with no note, it goes.
  const double want_radius = known ? 2.0 + 4.5 * confidence : 0.0;
  const double x_before = dot_x_;
  if (known) {
    const Rect r = key_rect(guess);
    const double target = r.x + r.w / 2;
    dot_x_ = dot_x_ < 0 ? target : dot_x_ + (target - dot_x_) * (1.0 - std::exp(-dt * 9.0));
    dot_y_ = bounds_.y + 12;
  }
  dot_radius_ += (want_radius - dot_radius_) * (1.0 - std::exp(-dt * 6.0));
  if (!known && dot_radius_ < 0.05) dot_radius_ = 0.0;
  const double moved = dot_x_ >= 0 && x_before >= 0 ? std::abs(dot_x_ - x_before) : 0.0;
  const double speed = dt > 0 ? moved / dt : 0.0;

  // A trail while the dot shows, thicker while it moves.
  if (dot_x_ >= 0 && dot_radius_ > 0.3) {
    spawn_ += dt * (30.0 + std::min(speed, 300.0) * 0.1);
    while (spawn_ >= 1.0 && sparks_.size() < 80) {
      spawn_ -= 1.0;
      Spark s{};
      s.x = dot_x_ + (random() - 0.5) * dot_radius_ * 1.5;
      s.y = dot_y_ + (random() - 0.5) * dot_radius_ * 1.5;
      s.vx = (random() - 0.5) * 18.0;
      s.vy = 6.0 + random() * 14.0;  // drift down, as if falling off the dot
      s.life = 0.45 + random() * 0.35;
      sparks_.push_back(s);
    }
  } else {
    spawn_ = 0.0;
  }
  for (Spark& s : sparks_) {
    s.age += dt;
    s.x += s.vx * dt;
    s.y += s.vy * dt;
  }
  sparks_.erase(std::remove_if(sparks_.begin(), sparks_.end(), [](const Spark& s) { return s.age >= s.life; }),
                sparks_.end());
  animating_ = !sparks_.empty() || moved > 0.05 || std::abs(dot_radius_ - want_radius) > 0.01;
}

void Piano::paint_dot(const Painter& p) const {
  // Orange, whatever the theme: the dot is the one thing on the piano that is not in the theme's colour.
  const Color orange = rgb(0xFF8A2A);
  for (const Spark& s : sparks_) {
    const double k = 1.0 - s.age / s.life;
    p.r.circle(s.x, s.y, (1.0 + 0.3 * dot_radius_) * k, orange.with(0.6 * k));
  }
  if (dot_x_ < 0 || dot_radius_ < 0.2) return;
  const double r = dot_radius_;
  p.r.circle(dot_x_, dot_y_, r * 3.0, orange.with(0.07));  // the glow, in rings
  p.r.circle(dot_x_, dot_y_, r * 2.0, orange.with(0.18));
  p.r.circle(dot_x_, dot_y_, r, orange.with(0.85));
  p.r.circle(dot_x_, dot_y_, r * 0.45, mix(orange, rgb(0xFFFFFF), 0.7).with(0.95));
}

void Piano::live_hash(Hash& h) const {
  h.add(drag_origin_);
  h.add(model_.key_mapped_pitch());
  h.add(model_.suggested_note());
  // While it animates, the time is in the hash, so the piano is painted every frame.
  h.add(static_cast<int>(dot_x_ * 4)).add(static_cast<int>(dot_radius_ * 20)).add(sparks_.size());
  h.add(animating_ ? static_cast<long long>(last_tick_ * 30) : 0LL);
  h.add(model_.preset().ideal_note);
  for (const FreezeKey& k : model_.preset().freezes) h.add(k.note).add(k.beat);
  h.add(model_.preset().bake_note);
  const BakeBlock draft = bake_draft();
  h.add(draft.anchor).add(draft.below).add(draft.above);
  h.add(bake_animating_ ? static_cast<long long>(last_tick_ * 60) : -1LL);
  if (const auto* live = model_.live()) h.add(live->freeze_setup.load()).add(live->freeze_capture.load()).add(live->bake_preview.load());
  for (int p = kLow; p <= kHigh; ++p) h.add(down(p));
}

void Piano::paint(const Painter& p) {
  const Theme& t = p.t;
  const Color white = mix(t.panel, t.text, 0.85), white_lit = t.primary;
  const Color black = mix(t.bg, t.text, 0.10), black_lit = lighten(t.primary, -0.22);
  int preview_freeze = -1;
  if (const auto* live = model_.live(); live && live->freeze_setup.load() == 2) {
    const auto capture = live->freeze_capture.load(std::memory_order_acquire);
    if (capture) {
      const int note = freeze_capture_note(capture);
      if (freeze_index(model_.preset(), note) < 0) preview_freeze = note;
    }
  }
  const BakeBlock preview_bake = bake_draft();
  const auto annotate = [&](int pitch, const Rect& key) {
    Color color;
    if (note_annotation_color(model_.preset(), t, pitch, preview_freeze, color, preview_bake))
      p.r.fill(note_annotation_bounds(key), 1, color);
  };
  // The note the master output sounds most like (octave 3), shown as a tint on its key.
  const int guess = model_.suggested_note();
  for (int pitch = kLow; pitch <= kHigh; ++pitch) {
    if (is_black(pitch)) continue;
    const Rect r = key_rect(pitch);
    const bool lit = down(pitch);
    // A key is a little narrower than its place, so neighbours show a seam.
    const bool mapped = model_.key_mapped_pitch() && pitch >= 84;
    const bool heard = pitch == guess;
    p.r.fill({r.x, r.y, r.w - 1, r.h}, 3,
             lit ? white_lit : heard ? mix(white, t.primary, 0.55) : mapped ? mix(white, t.primary, 0.35) : white);
    if (pitch % 12 == 0) {
      char name[8];
      std::snprintf(name, sizeof name, "C%d", pitch / 12 - 1);
      p.label(r.x + r.w / 2, r.y + r.h - 9, name, 9, lit ? t.on_primary : t.text_dim, true, Align::Center);
    }
    paint_bake_key(p, pitch, {r.x, r.y, r.w - 1, r.h}, false);
    annotate(pitch, r);
  }
  for (int pitch = kLow; pitch <= kHigh; ++pitch) {
    if (!is_black(pitch)) continue;
    const Rect r = key_rect(pitch);
    const bool mapped = model_.key_mapped_pitch() && pitch >= 84;
    p.r.fill(r, 2,
             down(pitch) ? black_lit : pitch == guess ? mix(black, t.primary, 0.6) : mapped ? mix(black, t.primary, 0.42) : black);
    paint_bake_key(p, pitch, r, true);
    annotate(pitch, r);
  }
  paint_bake_rail(p);
  paint_dot(p);
  if (drag_origin_ >= 0) {
    const bool baked = block_of(model_.preset()).has(drag_origin_);
    const Rect key = key_rect(drag_origin_);
    const double width = baked ? 178.0 : 132.0;
    const double x = std::clamp(key.x + key.w / 2 - width / 2, bounds_.x, bounds_.x + bounds_.w - width);
    const Rect tip{x, bounds_.y + bounds_.h - 25, width, 21};
    p.r.fill(tip, 4, t.bg.with(0.94));
    p.label(tip.x + tip.w / 2, tip.y + 14, baked ? "Ctrl-drag to export sample" : "Not a baked key",
            10, t.text, true, Align::Center);
  }
}

}  // namespace zaagbaker::ui
