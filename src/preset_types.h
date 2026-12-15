// The data layout of a fixed-path preset. The preset values themselves are not part of this
// repository.
#pragma once

namespace zaagbaker {

struct ShapePt { float x, y, curve; int type = 0; };  // type: how the segment to the next point runs (dsp.h)
struct OscData { int wave; bool enabled, env_enabled, legacy_adsr; float octave, semi, fine, level;
                 float position, blend, phase_deg, lowpass_hz;
                 float attack_ms, hold_ms, decay_ms, sustain, release_ms;
                 float beats; int points; ShapePt pts[12]; };
struct PitchEnvData { bool enabled, adsr, loop; float depth, attack_ms, decay_ms, sustain,
                      release_ms, beats; int targets; int points; ShapePt pts[12]; };
struct ShaperData { bool enabled; float mix; int points; float x[8]; float y[8]; };
struct BandData {
  bool enabled;
  int type;
  float freq, gain_db, q, slope, spread, comb_fb, comb_mix;
  float extra_peaks = 0.0f;  // obsolete: the old five-peak switch, read from earlier files only
  // MULTI PEAK only: how many peaks, how their spacing grows across the spread, and which way
  // they fan out (the values are dsp.h's kSpreadMode* and kSpreadDir*).
  int peaks = 3, spread_mode = 2, spread_dir = 2;
};
struct ClipData { float drive_db, ceiling_db, dist_clip, dist_tube, knee_db; bool bypassed; };
struct EnvData { bool enabled, loop; float beats; int points; ShapePt pts[16]; };
struct ColourData { float character, dist_mode, delay_ms, feedback; bool phaser_on;
                    float phaser_depth, phaser_feedback, fx2_flanger, fx2_delay, fx2_feedback; };
struct SpaceData { float amount, size, decay, damping, pre_delay_ms, side_low_cut; bool bypassed; };
struct GateData { bool enabled, post; float threshold_db, attack_ms, hold_ms, release_ms; };
// centered, lo and curve: see route_shape in rack/patch.h.
struct RouteData {
  int source; int target; float amount; int centered = 0; float lo = 0.0f; float curve = 0.0f;
  bool level_range = false;  // lo and lo + amount are explicit gain factors for an envelope-to-level link
  bool operator==(const RouteData&) const = default;
};
struct PresetData { const char* name; OscData osc[3]; PitchEnvData pitch;
                    ShaperData shaper; BandData pre[8]; BandData eq[16]; BandData post[8]; BandData side[8];
                    BandData post_side[8];
                    bool pre_on, eq_on, post_on, side_on, post_side_on; ClipData clip; float output_db;
                    EnvData env[8]; int route_count; RouteData routes[32];
                    bool phase_sync; int retrigger_mode; ColourData colour; GateData gate; SpaceData space;
                    int ideal_note = -1; };

// Saved states refer to a base preset by index; this bounds it.
inline constexpr int kPresetCount = 12;

}  // namespace zaagbaker
