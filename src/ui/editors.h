// The point editors: an EQ bank, an envelope and the waveshaper curve. Each can be placed any
// number of times; what it edits is given to its constructor.
#pragma once

#include <cmath>
#include <functional>

#include "ui/point_editor.h"

namespace zaagbaker::ui {

// An EQ plot: log frequency across, dB up and down.
struct Axes {
  double x = 0, y = 0, w = 0, h = 0;
  double fx(double f) const { return x + w * std::log(f / 20.0) / std::log(1000.0); }
  double fy(double db) const { return y + h * (48.0 - db) / 84.0; }
  double freq_at(double px) const { return 20.0 * std::pow(1000.0, (px - x) / w); }
  double db_at(double py) const { return 48.0 - (py - y) * 84.0 / h; }
  Rect rect() const { return {x, y, w, h}; }
};

// The magnitude (dB) of one band, and of every enabled band of a list, at frequency f.
double band_response(const BandData& band, double f, double sample_rate);

// An EQ module's bands over the output spectrum. Bounds are the plot area.
class EqEditor : public PointEditor {
 public:
  EqEditor(EditorModel& model, int uid) : PointEditor(model), uid_(uid) {}

  int uid() const { return uid_; }
  Axes axes() const { return {bounds_.x, bounds_.y, bounds_.w, bounds_.h}; }

  // A band that modulation is moving right now: where it is, shown as a ghost point.
  struct Ghost {
    int band;
    BandData now;
    Point at;
  };
  // Empty unless a note is held, the EQ is on and an envelope moves one of its bands.
  std::vector<Ghost> ghosts() const;
  // The response as the plot draws it, with a point on every peak tip.
  std::vector<Point> response_curve() const { return curve_points(module().eq.band, kEqBands); }

  int slots() const override { return kEqBands; }
  bool present(int i) const override { return band(i).enabled; }
  Point position(int i) const override;
  void move_to(int i, double x, double y) override;
  int add_at(double x, double y) override;
  bool removable(int) const override { return true; }
  void remove(int i) override;
  // The band last picked, when it is a MULTI PEAK: its settings panel is shown.
  int multi_peak_band() const;
  bool press(const MouseEvent& e) override;
  std::vector<MenuItem> type_items(int i) override;
  bool adjust(int i, double steps, bool secondary, bool fine) override;
  Readout describe(int i) const override;
  Color colour(const Theme& t, int i) const override { return t.band(i); }
  void link_targets(std::vector<LinkTarget>& out) const override;
  std::string full_message() const override;
  bool selectable() const override { return true; }
  void begin_group_move(const std::set<int>& points) override;
  void move_group(double dx, double dy) override;

  void scene(StaticScene& s) const override;
  void decorate(const Painter& p) const override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;
  void live_hash(Hash& h) const override;
  void live_rects(std::vector<Rect>& out) const override { out.push_back(bounds_.grown(kGhostReach)); }

 private:
  static constexpr double kGhostReach = 14;  // a ghost point's halo beyond the plot

  const ModuleData& module() const;
  const BandData& band(int i) const { return module().eq.band[i]; }
  void put(int i, const BandData& b) { model_.send(Edit::of_band(uid_, i, b)); }
  void paint_spectrum(const Painter& p) const;
  std::vector<Point> curve_points(const BandData* bands, int count) const;
  Point point_of(const BandData& band) const;
  // Frequencies for the drawn curve: a dense log grid plus every peak's centre, so a narrow
  // resonance cannot fall between two samples.
  std::vector<double> sample_frequencies() const;
  void add_response(const BandData& band, const std::vector<double>& freqs, std::vector<double>& db) const;
  std::vector<Point> to_points(const std::vector<double>& freqs, const std::vector<double>& db) const;
  // The whole response as modulation has it. `rest` keeps the part that holds still.
  struct Still {
    std::vector<double> db;
    uint64_t key = 0;
  };
  std::vector<Point> modulated_curve(const std::vector<Ghost>& moving, Still& rest) const;
  Still still_;

  // Where the bands of a group move started.
  struct Start {
    int band;
    float freq, gain_db;
  };
  std::vector<Start> group_start_;

  int uid_;
  int focus_ = -1;  // the band the pointer last picked
};

// Per-envelope rhythmic ruler settings. Grid values are note lengths in quarter-note beats;
// meter values are numerator/denominator pairs. These are editor preferences, not patch data.
inline constexpr int kGridCount = 8;
inline constexpr double kGridBeats[kGridCount] = {0.0, 4.0, 2.0, 1.0, 0.5, 0.25, 2.0 / 3.0, 1.0 / 3.0};
inline constexpr int kGridDefault = 5;  // sixteenth note
inline constexpr const char* kGridNames[kGridCount] = {"OFF", "1/1", "1/2", "1/4", "1/8", "1/16", "1/8T", "1/16T"};
inline constexpr int kMeterCount = 2;
inline constexpr int kMeterNumerator[kMeterCount] = {3, 4};
inline constexpr const char* kMeterNames[kMeterCount] = {"3/4", "4/4"};
inline std::string grid_key(int env) { return "grid.env" + std::to_string(env); }
inline std::string meter_key(int env) { return "meter.env" + std::to_string(env); }
inline std::string snap_key(int env) { return "snap.env" + std::to_string(env); }
// Default to ruler-line snapping; choices are line, off, and beat.
inline int snap_index(EditorModel& model, int env) { return model.choice(snap_key(env)) == 1 ? 1 : 0; }
inline int grid_index(EditorModel& model, int env) {
  const int stored = model.choice(grid_key(env));
  return stored == 0 ? kGridDefault : std::clamp(stored - 1, 0, kGridCount - 1);
}
inline int meter_index(EditorModel& model, int env) {
  const int stored = model.choice(meter_key(env));
  return stored == 2 ? 0 : 1;  // Preserve the old stored values for 3/4 and 4/4.
}

// One envelope. Bounds are the curve's area. Editing an envelope that is off turns it on.
class EnvelopeEditor : public PointEditor {
 public:
  EnvelopeEditor(EditorModel& model, int env) : PointEditor(model), env_(env) {}

  int env() const { return env_; }
  double beats() const;     // the envelope's length in beats
  double grid_step() const; // quarter-note beats per visible ruler interval
  bool legacy() const;  // the envelope of an oscillator that uses its ADSR settings instead
  EnvShape shape() const { return read_env(model_.preset(), env_); }
  Color line_colour(const Theme& t) const { return t.env(env_); }  // of the whole envelope

  int slots() const override { return kMaxEnvPoints; }
  bool present(int i) const override { return i < shape().points; }
  Point position(int i) const override;
  void move_to(int i, double x, double y) override;
  int add_at(double x, double y) override;
  bool removable(int i) const override { return env_point_removable(shape(), i); }
  void remove(int i) override;
  std::vector<MenuItem> type_items(int i) override;
  bool adjust(int i, double steps, bool secondary, bool fine) override;
  Readout describe(int i) const override;
  Color colour(const Theme& t, int) const override { return line_colour(t); }
  bool editable() const override { return !legacy(); }
  double pick_radius() const override { return 16.0; }

  void paint(const Painter& p) override;
  void hash(Hash& h) const override;
  void live_hash(Hash& h) const override;
  void live_rects(std::vector<Rect>& out) const override;

 private:
  void put(EnvShape e) {
    e.enabled = true;
    model_.send(Edit::of_env(env_, e));
  }
  Point at(double x, double y) const { return {bounds_.x + bounds_.w * x, bounds_.y + bounds_.h * (1.0 - y)}; }

  int env_;
};

// The waveshaper's transfer curve: straight lines between its points.
class ShaperEditor : public PointEditor {
 public:
  ShaperEditor(EditorModel& model, int uid) : PointEditor(model), uid_(uid) {}

  int slots() const override { return kMaxShaperPoints; }
  bool present(int i) const override { return i < curve().points; }
  Point position(int i) const override;
  void move_to(int i, double x, double y) override;
  int add_at(double x, double y) override;
  bool removable(int i) const override { return shaper_point_removable(curve(), i); }
  void remove(int i) override;
  Readout describe(int i) const override;
  Color colour(const Theme& t, int) const override { return t.primary; }

  void scene(StaticScene& s) const override;
  void decorate(const Painter& p) const override;
  void paint(const Painter& p) override;
  void hash(Hash& h) const override;

 private:
  const ModuleData& module() const;
  const ShaperData& curve() const { return module().shaper; }
  void put(const ShaperData& s) { model_.send(Edit::of_curve(uid_, s)); }

  int uid_;
};

}  // namespace zaagbaker::ui
