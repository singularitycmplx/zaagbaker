// The data side and the signal path, without a UI: the conversion of factory presets and old
// states into racks, saving and loading, every edit, the chain's behaviour while it is being
// changed, modulation, and the envelope segment types.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "dsp.h"
#include "presets_generated.h"
#include "rack/chain.h"
#include "rack/legacy.h"
#include "rack/patch_io.h"
#include "ui/editor_state.h"
#include "ui/modulation.h"

using namespace zaagbaker;
using namespace zaagbaker::ui;
namespace legacy = zaagbaker::legacy;

namespace {

// A populated patch for exercising legacy conversion and rack operations, not the installed bank.
Patch fixture_patch(int index) { return legacy::from_preset(kPresets[std::clamp(index, 0, kPresetCount - 1)]); }

int failures = 0;
void check(bool ok, const std::string& what) {
  if (!ok) {
    if (++failures <= 40) std::printf("FAIL: %s\n", what.c_str());
  }
}

std::string preset_name(int i) { return std::string(" (") + kPresets[i].name + ")"; }
std::vector<uint8_t> bytes_of(const Patch& p) { return write_patch(p); }
int index_of(const Patch& p, int uid) { return module_index(p.rack, uid); }

// Whatever happened to a patch, these hold.
void check_valid(const Patch& p, const std::string& what) {
  check(p.rack.count >= 0 && p.rack.count <= kMaxModules, "module count " + what);
  std::set<int> uids;
  for (int i = 0; i < p.rack.count; ++i) {
    const ModuleData& m = p.rack.modules[i];
    check(static_cast<int>(m.type) < kModuleTypes && m.uid > 0 && uids.insert(m.uid).second, "unique uid " + what);
    for (int k = 0; k < module_info(m.type).params; ++k) check(std::isfinite(m.p[k]), "finite setting " + what);
    for (const BandData& b : m.eq.band)
      check(std::isfinite(b.freq) && std::isfinite(b.gain_db) && std::isfinite(b.q) && b.slope >= 0 && b.slope <= 4,
            "band in range " + what);
    check(m.shaper.points >= 0 && m.shaper.points <= kMaxShaperPoints, "curve in range " + what);
  }
  for (int t = 0; t < kModuleTypes; ++t)
    check(count_of(p.rack, static_cast<ModuleType>(t)) <= kModules[t].cap, "caps " + what);
  check(p.route_count >= 0 && p.route_count <= kMaxRoutes, "route count " + what);
  for (int r = 0; r < p.route_count; ++r)
    check(valid_target(p, p.routes[r].target) && p.routes[r].source >= 0 && p.routes[r].source < kModSources &&
              std::isfinite(p.routes[r].amount),
          "every route has a destination " + what);
  for (int id = 0; id < kModSources; ++id) {
    const EnvShape e = read_env(p, id);
    for (int k = 0; k < e.points; ++k) {
      const ShapePt& s = e.pts[k];
      check(s.x >= 0 && s.x <= 1 && s.y >= 0 && s.y <= 1 && s.curve >= -1 && s.curve <= 1 && s.type >= 0 &&
                s.type < dsp::kSegmentTypes && (k == 0 || s.x >= e.pts[k - 1].x),
            "envelope point in range " + what);
    }
  }
}

// ---- Factory presets become racks ----

void test_conversion() {
  using T = ModuleType;
  for (int i = 0; i < kPresetCount; ++i) {
    const PresetData& d = kPresets[i];
    const Patch p = fixture_patch(i);
    const std::string at = preset_name(i);
    check_valid(p, at);
    // The signal path, in the plugin's order, with the gate where the preset has it.
    std::vector<T> want = {T::Eq,         T::Shaper, T::Flanger, T::Space,   T::Eq,
                           T::Eq,         legacy::distortion_of(d.colour),    T::Eq,
                           T::Eq,         T::TubeSat, T::Clipper};
    want.insert(d.gate.post ? want.end() : want.begin() + 1, T::Gate);
    check(p.rack.count == static_cast<int>(want.size()), "module count" + at);
    for (int k = 0; k < p.rack.count && k < static_cast<int>(want.size()); ++k)
      check(p.rack.modules[k].type == want[k], "module " + std::to_string(k) + at);
    std::vector<std::string> names;
    for (int k = 0; k < p.rack.count; ++k)
      if (p.rack.modules[k].type == T::Eq) names.push_back(module_name(p.rack, p.rack.modules[k].uid));
    check(names == std::vector<std::string>{"MAIN EQ", "SIDE EQ", "PRE-CLIP EQ", "POST EQ", "POST SIDE EQ"},
          "equaliser order" + at);
    const ModuleData* main = find_module(p.rack, legacy::kUidMainEq);
    const ModuleData* side = find_module(p.rack, legacy::kUidSideEq);
    const ModuleData* post = find_module(p.rack, legacy::kUidPostEq);
    check(main && main->enabled == d.eq_on && same_band(main->eq.band[3], d.eq[3]) && main->eq.mod_bands == 7 &&
              main->eq.mod_gain_limit == 96.0f && !main->eq.single_precision,
          "main EQ" + at);
    check(side && side->eq.mode == kEqSide && side->eq.single_precision && same_band(side->eq.band[2], d.side[2]),
          "side EQ" + at);
    check(post && post->eq.mod_bands == 5 && post->eq.mod_gain_limit == 30.0f && !post->eq.band[8].enabled,
          "post EQ" + at);
    const ModuleData* dist = find_module(p.rack, legacy::kUidDistortion);
    check(dist && dist->p[0] == d.clip.dist_clip, "the distortion takes the clip drive" + at);
    const ModuleData* clip = find_module(p.rack, legacy::kUidClipper);
    check(clip && clip->enabled == !d.clip.bypassed && clip->p[0] == d.clip.drive_db && clip->p[2] == d.clip.knee_db,
          "clipper" + at);
    const ModuleData* gate = find_module(p.rack, legacy::kUidGate);
    check(gate && gate->enabled == d.gate.enabled && gate->p[0] == d.gate.threshold_db, "gate" + at);
    const ModuleData* space = find_module(p.rack, legacy::kUidSpace);
    check(space && space->p[0] == d.space.amount && space->p[5] == d.space.side_low_cut, "space" + at);
    // Every factory route to something that exists is kept, in order.
    int expected = 0;
    for (int r = 0; r < d.route_count; ++r)
      expected += d.routes[r].target > 0 && legacy::convert_target(p, d.routes[r].target - 1) > 0;
    check(p.route_count == expected + kOscEnvs, "routes" + at);
    // The oscillators' envelopes lead, looping and linked to their levels; the others follow.
    for (int o = 0; o < kOscEnvs; ++o) {
      const EnvData& e = p.env[o];
      const OscData& osc = d.osc[o];
      check(e.enabled == osc.env_enabled && e.loop && e.beats == osc.beats && e.points == osc.points &&
                std::memcmp(e.pts, osc.pts, sizeof(ShapePt) * osc.points) == 0,
            "oscillator envelope " + std::to_string(o) + at);
      const EnvLinks links = read_links(p, o);
      check(links.count >= 1 && links.routes[0].target == osc_level_target(o) && links.routes[0].amount == 1.0f &&
                !links.routes[0].centered,
            "level link " + std::to_string(o) + at);
    }
    for (int i = 0; i < kPresetEnvs; ++i)
      check(std::memcmp(&p.env[kOscEnvs + i], &d.env[i], sizeof(EnvData)) == 0, "envelope moves up" + at);
  }
  // The known distortion choices.
  auto type_of = [](int preset) {
    const Patch p = fixture_patch(preset);
    return find_module(p.rack, legacy::kUidDistortion)->type;
  };
  check(type_of(0) == T::HardClip && type_of(1) == T::Phaser && type_of(5) == T::Saturator, "distortion choices");
  const Patch smasher = fixture_patch(1);
  bool to_phaser = false;
  for (int r = 0; r < smasher.route_count; ++r)
    to_phaser = to_phaser || smasher.routes[r].target == target_key(legacy::kUidDistortion, 0);
  check(to_phaser, "a route to the clip drive follows the distortion");
  // The mapping of the saved modulation table.
  const Patch& r = smasher;
  check(legacy::convert_target(r, 6) == target_key(legacy::kUidMainEq, 6) &&
            legacy::convert_target(r, 124) == target_key(legacy::kUidPostEq, 12) &&
            legacy::convert_target(r, 232) == target_key(legacy::kUidPreEq, 9) &&
            legacy::convert_target(r, 123) == target_key(legacy::kUidTube, 0) &&
            legacy::convert_target(r, 147) == target_key(legacy::kUidFlanger, 1),
        "target mapping");
  check(legacy::convert_target(r, 97) == 0 && legacy::convert_target(r, 165) == 0 && legacy::convert_target(r, 36) == 0,
        "targets with no destination are dropped");

  // The clean path.
  Patch init = fixture_patch(3);
  apply_edit(init, Edit::init_rack());
  check_valid(init, "init");
  check(init.route_count == kOscEnvs && init.rack.count == 12, "init rack");
  for (int r = 0; r < init.route_count; ++r)
    check(target_osc(init.routes[r].target) == r, "init keeps the oscillators' level links");
  for (int i = 0; i < init.rack.count; ++i)
    for (const BandData& b : init.rack.modules[i].eq.band) check(!b.enabled, "init rack is flat");
  check(std::memcmp(init.env, fixture_patch(3).env, sizeof init.env) == 0, "init keeps the envelopes");
}

// ---- Saving ----

// A random edit of any kind. `layout`: also changes of the path.
Edit random_edit(std::mt19937& rng, const Patch& p, bool layout) {
  auto unit = [&] { return static_cast<float>(rng() % 10001) / 10000.0f; };
  const ModuleData* m = p.rack.count ? &p.rack.modules[rng() % p.rack.count] : nullptr;
  const int kind = rng() % (layout ? 9 : 5);
  if (kind >= 5 || !m) {
    switch (rng() % 7) {
      case 0:
      case 1:
      case 2: {
        ModuleData add = make_module(static_cast<ModuleType>(rng() % kModuleTypes), next_uid(p.rack), rng() & 1);
        if (add.type == ModuleType::Eq) add.eq.band[rng() % kEqBands] = new_band(20.0f + 5000.0f * unit(), 12.0f);
        return Edit::insert(add, rng() % (p.rack.count + 1));
      }
      case 3:
      case 4: return Edit::remove(m ? m->uid : 1);
      case 5: return Edit::move(m ? m->uid : 1, rng() % std::max(1, p.rack.count));
      default:
        if (rng() % 8 == 0) return Edit::init_rack();
        return Edit::move(m ? m->uid : 1, rng() % std::max(1, p.rack.count));
    }
  }
  switch (kind) {
    case 0: {
      const int env = rng() % kModSources;
      EnvLinks links = read_links(p, env);
      if (links.count && rng() % 3 == 0) --links.count;
      else if (links.count < kLinksPerEnvelope)
        links.routes[links.count++] = make_route(env, target_key(m->uid, rng() % kMaxModParams),
                                                 static_cast<LinkMode>(rng() % 3), unit());
      return Edit::of_links(env, links);
    }
    case 1: {
      BandData b = new_band(20.0f * std::pow(1000.0f, unit()), -36.0f + 84.0f * unit());
      b.type = kBandTypes[rng() % 9].id;
      b.enabled = rng() & 1;
      b.q = 0.05f + 20.0f * unit();
      b.slope = static_cast<float>(rng() % 5);
      return Edit::of_band(m->uid, rng() % kEqBands, b);
    }
    case 2:
      if (rng() & 1) return Edit::module_on(m->uid, rng() & 1);
      {
        const int n = module_info(m->type).params;
        const int i = n ? rng() % n : 0;
        const ParamInfo& info = module_info(m->type).param[i];
        return Edit::param(m->uid, i, info.min + (info.max - info.min) * unit());
      }
    case 3: {
      const int id = rng() % kModSources;
      EnvShape e = read_env(p, id);
      e.enabled = rng() & 1;
      switch (rng() % 3) {
        case 0: insert_env_point(e, kMaxEnvPoints, unit(), unit()); break;
        case 1: remove_env_point(e, rng() % kMaxEnvPoints); break;
        default: move_env_point(e, rng() % std::max(1, e.points), unit(), unit()); break;
      }
      if (e.points > 1) {
        ShapePt& s = e.pts[rng() % (e.points - 1)];
        s.type = rng() % dsp::kSegmentTypes;
        s.curve = 2.0f * unit() - 1.0f;
      }
      return Edit::of_env(id, e);
    }
    default: {
      ShaperData s = m->shaper;
      switch (rng() % 3) {
        case 0: insert_shaper_point(s, unit(), unit()); break;
        case 1: remove_shaper_point(s, rng() % kMaxShaperPoints); break;
        default: move_shaper_point(s, rng() % kMaxShaperPoints, unit(), unit()); break;
      }
      return Edit::of_curve(m->uid, s);
    }
  }
}

void test_saving() {
  std::mt19937 rng(5);
  for (int i = 0; i < kPresetCount; ++i) {
    const Patch factory = fixture_patch(i);
    Patch same = factory;
    const auto clean = bytes_of(factory);
    check(read_patch(same, clean.data(), clean.size()) && bytes_of(same) == clean,
          "factory patch unchanged by save and load" + preset_name(i));
    Patch edited = factory;
    for (int k = 0; k < 1500; ++k) {
      const Edit e = random_edit(rng, edited, true);
      apply_edit(edited, e);
      // Applying an edit twice leaves the same patch.
      if (k % 7 == 0) {
        const auto once = bytes_of(edited);
        apply_edit(edited, e);
        check(bytes_of(edited) == once, "an edit applied twice, kind " + std::to_string(static_cast<int>(e.kind)));
      }
      if (k % 100 == 99) check_valid(edited, "after random edits" + preset_name(i));
    }
    const auto saved = bytes_of(edited);
    Patch loaded = factory;
    check(read_patch(loaded, saved.data(), saved.size()), "edited patch loads" + preset_name(i));
    check(bytes_of(loaded) == saved, "edited patch round trip" + preset_name(i));
  }

  const Patch f = fixture_patch(5);
  const auto good = bytes_of(f);
  Patch p = f;
  for (std::size_t size = 0; size < good.size(); size += 1 + size / 97)
    check(!read_patch(p, good.data(), size), "cut off refused at " + std::to_string(size));
  auto longer = good;
  longer.push_back(0);
  check(!read_patch(p, longer.data(), longer.size()), "trailing bytes refused");
  check(bytes_of(p) == good, "a refused state changes nothing");
  for (int round = 0; round < 1500; ++round) {
    auto bad = good;
    if (round == 0) std::fill(bad.begin(), bad.end(), 0xFF);
    else if (round == 1) std::fill(bad.begin(), bad.end(), 0x7F);
    else
      for (int k = 0; k < 1 + round % 200; ++k) bad[rng() % bad.size()] = static_cast<uint8_t>(rng());
    Patch q = f;
    if (read_patch(q, bad.data(), bad.size())) check_valid(q, "damaged bytes");
  }

  // Module records: an unknown type is skipped, a shorter one keeps the defaults for what it
  // lacks, a longer one is cut to what is known.
  Patch bare = f;
  bare.rack = Rack{};
  bare.route_count = 0;
  const std::vector<uint8_t> empty = bytes_of(bare);
  io::Reader header{empty.data(), empty.size()};
  Patch header_patch;
  io::visit_body(header_patch, [&](auto& v) { header.get(v); });
  check(io::read_oscillators(header_patch, header), "module fixture oscillator records");
  header.get(header_patch.phase_sync);
  header.get(header_patch.retrigger_mode);
  const std::size_t head = header.at;  // the module count
  auto with = [&](std::initializer_list<std::vector<uint8_t>> records) {
    std::vector<uint8_t> out(empty.begin(), empty.begin() + head);
    io::put(out, static_cast<int>(records.size()));
    for (const auto& r : records) out.insert(out.end(), r.begin(), r.end());
    out.insert(out.end(), empty.begin() + head + sizeof(int), empty.end());
    return out;
  };
  auto record = [](int type, int uid, std::vector<uint8_t> body) {
    std::vector<uint8_t> out;
    io::put(out, type);
    io::put(out, uid);
    io::put(out, static_cast<int>(body.size()));
    out.insert(out.end(), body.begin(), body.end());
    return out;
  };
  std::vector<uint8_t> shorter, longer_body;
  io::put(shorter, false);
  io::put(shorter, 7.0f);
  longer_body = shorter;
  for (int k = 0; k < 20; ++k) io::put(longer_body, 3.0f);
  const int clipper = static_cast<int>(ModuleType::Clipper);
  const auto crafted = with({record(99, 1, longer_body), record(clipper, 2, shorter), record(clipper, 3, longer_body),
                             record(clipper, 3, shorter), record(clipper, 0, shorter)});
  Patch q = f;
  check(read_patch(q, crafted.data(), crafted.size()) && q.rack.count == 2, "unknown and duplicate records skipped");
  check(!q.rack.modules[0].enabled && q.rack.modules[0].p[0] == 7.0f && q.rack.modules[0].p[2] == -6.0f,
        "a shorter record keeps defaults");
  check(q.rack.modules[1].p[0] == 7.0f && q.rack.modules[1].p[1] == 3.0f, "a longer record loads");
}

// ---- States of earlier versions ----

void test_legacy_states() {
  for (int i = 0; i < kPresetCount; ++i) {
    PresetData same = kPresets[i];
    const auto clean = legacy::write_state(kPresets[i]);
    check(legacy::read_state(same, clean.data(), clean.size()) && legacy::write_state(same) == clean,
          "an unedited old state is the factory preset" + preset_name(i));
    // Loading it gives the factory rack (empty factory route slots aside).
    check(bytes_of(legacy::from_preset(same)) == bytes_of(fixture_patch(i)), "same rack" + preset_name(i));

    PresetData edited = kPresets[i];
    float k = 0.1f;
    legacy::visit_fields(edited, [&](float& v) { v = std::fmod(v + k, 3.0f); k += 0.37f; });
    const auto saved = legacy::snapshot_fields(edited);
    PresetData loaded = kPresets[i];
    legacy::apply_fields(loaded, saved);
    check(legacy::snapshot_fields(loaded) == saved, "GZ2 round trip" + preset_name(i));
    legacy::sanitize(loaded, kPresets[i]);
    check_valid(legacy::from_preset(loaded), "GZ2 conversion" + preset_name(i));
  }
  // MULTI PEAK settings round trip, and an older five-peak state keeps its five peaks.
  PresetData multi = kPresets[0];
  multi.eq[0].type = 6;
  multi.eq[0].peaks = 7;
  multi.eq[0].spread_mode = 1;
  multi.eq[0].spread_dir = 0;
  const auto multi_bytes = legacy::write_state(multi);
  PresetData multi_back = kPresets[0];
  check(legacy::read_state(multi_back, multi_bytes.data(), multi_bytes.size()) && multi_back.eq[0].peaks == 7 &&
            multi_back.eq[0].spread_mode == 1 && multi_back.eq[0].spread_dir == 0,
        "MULTI PEAK settings round trip");
  PresetData five = kPresets[0];
  five.eq[0].type = 6;
  five.eq[0].peaks = 5;
  const auto five_v5 = legacy::write_state(five, 5);
  PresetData five_back = kPresets[0];
  check(legacy::read_state(five_back, five_v5.data(), five_v5.size()) && five_back.eq[0].peaks == 5,
        "an older five-peak state loads as five peaks");

  PresetData p = kPresets[0];
  const auto good = legacy::write_state(p);
  for (const std::size_t size : {std::size_t{0}, std::size_t{10}, good.size() - 1, good.size() + 1}) {
    std::vector<uint8_t> bad(size, 0);
    check(!legacy::read_state(p, bad.data(), bad.size()), "wrong length refused " + std::to_string(size));
  }
  std::mt19937 rng(8);
  for (int round = 0; round < 300; ++round) {
    auto bytes = good;
    if (round == 0) std::fill(bytes.begin(), bytes.end(), 0xFF);  // NaNs and negative counts
    else if (round == 1) std::fill(bytes.begin(), bytes.end(), 0x7F);
    else
      for (int k = 0; k < 200; ++k) bytes[rng() % bytes.size()] = static_cast<uint8_t>(rng());
    PresetData q = kPresets[0];
    if (legacy::read_state(q, bytes.data(), bytes.size())) check_valid(legacy::from_preset(q), "damaged old state");
  }
  // The previous list format without the side bands.
  PresetData old = kPresets[0];
  std::vector<float> list;
  legacy::visit_legacy_fields(old, [&](float& v) { list.push_back(v + 1.0f); });
  PresetData loaded = kPresets[0];
  legacy::apply_fields(loaded, list);
  check(loaded.eq[0].freq == list[0] && loaded.side[0].gain_db == kPresets[0].side[0].gain_db, "legacy GZ2 list");
  // The clip colour knob chose the distortion: a saved project keeps its choice.
  PresetData colour = kPresets[5];
  colour.colour.character = 1.2f;
  check(find_module(legacy::from_preset(colour).rack, legacy::kUidDistortion)->type == ModuleType::HardClip,
        "a saved clip colour becomes a hard clip");
  colour.colour.character = 2.5f;
  check(find_module(legacy::from_preset(colour).rack, legacy::kUidDistortion)->type == ModuleType::Saturator,
        "the unmodelled mode stays a saturator");
}

// ---- Edits ----

void test_edits() {
  const Patch f = fixture_patch(5);
  Patch p = f;
  const int post = legacy::kUidPostEq;
  const BandData b = new_band(500.0f, 6.0f);
  apply_edit(p, Edit::of_band(post, 2, b));
  check(same_band(find_module(p.rack, post)->eq.band[2], b), "band edit");
  find_module(p.rack, post)->eq.band[2] = find_module(f.rack, post)->eq.band[2];
  check(bytes_of(p) == bytes_of(f), "a band edit touches only its band");
  apply_edit(p, Edit::of_band(post, kEqBands, b));
  apply_edit(p, Edit::of_band(999, 0, b));
  apply_edit(p, Edit::of_band(legacy::kUidShaper, 0, b));
  apply_edit(p, Edit::param(legacy::kUidTube, 1, 5.0f));
  apply_edit(p, Edit::param(legacy::kUidTube, 0, std::numeric_limits<float>::quiet_NaN()));
  apply_edit(p, Edit::of_env(kModSources, EnvShape{}));
  apply_edit(p, Edit::module_on(999, false));
  apply_edit(p, Edit::remove(999));
  apply_edit(p, Edit::move(999, 0));
  apply_edit(p, Edit::of_curve(post, ShaperData{}));
  check(bytes_of(p) == bytes_of(f), "impossible edits are ignored");

  check(Edit::of_band(1, 1, b).superseded_by(Edit::of_band(1, 1, b)) &&
            !Edit::of_band(1, 1, b).superseded_by(Edit::of_band(1, 2, b)) &&
            !Edit::move(1, 1).superseded_by(Edit::move(1, 2)) && !Edit::remove(1).superseded_by(Edit::remove(1)) &&
            !Edit::insert(make_module(ModuleType::Eq, 40), 0).superseded_by(
                Edit::insert(make_module(ModuleType::Eq, 40), 0)),
        "superseding");

  // Moving keeps everything, including the routes.
  Patch moved = f;
  apply_edit(moved, Edit::move(legacy::kUidSpace, 0));
  check(index_of(moved, legacy::kUidSpace) == 0 && index_of(moved, legacy::kUidMainEq) == 1 &&
            moved.rack.count == f.rack.count && moved.route_count == f.route_count,
        "move to the front");
  apply_edit(moved, Edit::move(legacy::kUidSpace, 99));
  check(index_of(moved, legacy::kUidSpace) == moved.rack.count - 1, "move clamps");
  apply_edit(moved, Edit::move(legacy::kUidSpace, 3));
  check(bytes_of(moved) == bytes_of(f), "and back");

  // Removing a module removes its links, and only those.
  Patch removed = f;
  int into_main = 0;
  for (int r = 0; r < f.route_count; ++r) into_main += target_uid(f.routes[r].target) == legacy::kUidMainEq;
  check(into_main > 0, "the test preset modulates the main EQ");
  apply_edit(removed, Edit::remove(legacy::kUidMainEq));
  check(removed.rack.count == f.rack.count - 1 && removed.route_count == f.route_count - into_main, "remove");
  check_valid(removed, "after removing");

  // Caps: eight equalisers, four of each other type, 32 modules.
  Patch full = f;
  apply_edit(full, Edit::init_rack());
  for (int t = 0; t < kModuleTypes; ++t)
    for (int k = 0; k < 40; ++k)
      apply_edit(full, Edit::insert(make_module(static_cast<ModuleType>(t), next_uid(full.rack)), 0));
  check(full.rack.count == kMaxModules, "the rack holds 32");
  check(count_of(full.rack, ModuleType::Eq) == 8, "eight equalisers");
  check_valid(full, "full rack");

  // Names.
  Patch two = f;
  ModuleData copy = *find_module(two.rack, legacy::kUidMainEq);
  copy.uid = next_uid(two.rack);
  apply_edit(two, Edit::insert(copy, 1));
  check(module_name(two.rack, legacy::kUidMainEq) == "MAIN EQ" && module_name(two.rack, copy.uid) == "MAIN EQ 2" &&
            module_short_name(two.rack, copy.uid) == "EQ#2",
        "duplicate names");
  ModuleData plain = make_module(ModuleType::Eq, next_uid(two.rack), kEqSide);
  apply_edit(two, Edit::insert(plain, 0));
  check(module_name(two.rack, plain.uid) == "SIDE EQ", "a new side EQ");

  // Envelope points: ends stay, order stays, capacity holds.
  for (const int id : {0, kOscEnvs + kPresetEnvs - 1}) {
    EnvShape e = read_env(f, id);
    std::mt19937 rng(9);
    while (insert_env_point(e, kMaxEnvPoints, (rng() % 1000) / 1000.0f, 0.5f) >= 0) {}
    check(e.points == kMaxEnvPoints, "fills to capacity");
    for (int i = 1; i < e.points; ++i) check(e.pts[i].x >= e.pts[i - 1].x, "sorted");
    check(e.pts[0].x == 0.0f && e.pts[e.points - 1].x == 1.0f, "ends stay");
    check(!remove_env_point(e, 0) && !remove_env_point(e, e.points - 1) && remove_env_point(e, 1), "ends stay put");
    const float end_x = e.pts[0].x;
    move_env_point(e, 0, 0.7f, 0.9f);
    check(e.pts[0].x == end_x && e.pts[0].y == 0.9f, "an end only moves up and down");
    move_env_point(e, 2, 5.0f, -3.0f);
    check(e.pts[2].x == e.pts[3].x && e.pts[2].y == 0.0f, "a point stops at its neighbour");
    Patch q = f;
    write_env(q, id, e);
    check(read_env(q, id).points == e.points, "write and read");
  }
  EnvShape two_points;
  two_points.points = 2;
  two_points.pts[0] = {0, 0, 0.5f, dsp::kSegmentStairs};
  two_points.pts[1] = {1, 1, 0};
  check(insert_env_point(two_points, 16, 0.5f, 0.5f) == 1 && two_points.pts[1].type == dsp::kSegmentStairs &&
            two_points.pts[1].curve == 0.5f,
        "a new point takes over its segment's type");

  ShaperData curve = find_module(f.rack, legacy::kUidShaper)->shaper;
  while (insert_shaper_point(curve, 0.5f, 0.5f) >= 0) {}
  check(curve.points == kMaxShaperPoints && !remove_shaper_point(curve, 0) && remove_shaper_point(curve, 1),
        "shaper limits");

  // A new band goes to a slot no envelope is routed to, if there is one.
  for (int i = 0; i < kPresetCount; ++i) {
    const Patch q = fixture_patch(i);
    for (int k = 0; k < q.rack.count; ++k) {
      const ModuleData& m = q.rack.modules[k];
      if (m.type != ModuleType::Eq) continue;
      const int slot = free_band(q, m.uid);
      if (slot < 0) continue;
      bool unrouted = false;
      for (int n = 0; n < kEqBands; ++n) unrouted = unrouted || (!m.eq.band[n].enabled && !band_routed(q, m.uid, n));
      check(!m.eq.band[slot].enabled && (!unrouted || !band_routed(q, m.uid, slot)), "free band choice");
    }
  }
}

// ---- The signal path at work ----

struct Player {
  std::unique_ptr<rack::Chain> chain = std::make_unique<rack::Chain>();
  std::unique_ptr<Patch> patch = std::make_unique<Patch>();
  float env[kModSources] = {};
  double phase = 0.0;
  int counter = 0;
  double peak = 0.0, step = 0.0, last_l = 0.0;  // the largest sample and jump seen
  bool finite = true;

  explicit Player(const Patch& p) {
    *patch = p;
    chain->load(*patch);
  }
  void edit(const Edit& e) {
    apply_edit(*patch, e);
    chain->apply(*patch, e);
  }
  std::vector<double> run(int n, double level = 0.5) {
    std::vector<double> out;
    for (int i = 0; i < n; ++i) {
      if (chain->take_control_request()) counter = 0;
      if (counter-- <= 0) {
        counter = 15;
        chain->control(*patch, env);
      }
      phase += 110.0 / 48000.0;
      double l = 0, r = 0;
      chain->process(level * std::sin(6.283185307179586 * phase), l, r);
      finite = finite && std::isfinite(l) && std::isfinite(r);
      peak = std::max({peak, std::fabs(l), std::fabs(r)});
      step = std::max(step, std::fabs(l - last_l));
      last_l = l;
      out.push_back(l);
      out.push_back(r);
    }
    return out;
  }
};

double difference(const std::vector<double>& a, const std::vector<double>& b) {
  double worst = a.size() == b.size() ? 0.0 : 1e9;
  for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) worst = std::max(worst, std::fabs(a[i] - b[i]));
  return worst;
}

// Only the given modules, no routes.
Patch rack_of(std::initializer_list<ModuleData> modules) {
  Patch p = fixture_patch(0);
  p.rack = Rack{};
  p.route_count = 0;
  for (const ModuleData& m : modules) insert_module(p.rack, m, p.rack.count);
  return p;
}

void test_chain() {
  // The clean path passes the signal through.
  {
    Patch init = fixture_patch(0);
    apply_edit(init, Edit::init_rack());
    Player a(init), nothing(rack_of({}));
    check(difference(a.run(4000), nothing.run(4000)) < 1e-6, "the init rack changes nothing");
  }
  // A change of the path fades: it settles on what the new path sounds like, without a jump.
  {
    ModuleData eq = make_module(ModuleType::Eq, 1);
    eq.eq.band[0] = new_band(110.0f, 12.0f);
    const ModuleData sat = make_module(ModuleType::HardClip, 2);
    Player live(rack_of({eq, sat})), other(rack_of({sat, eq}));
    live.run(24000);
    other.run(24000);
    live.step = 0;
    live.edit(Edit::move(2, 0));
    const auto during = live.run(600);
    double quietest = 1e9;
    for (std::size_t i = 150 * 2; i < 250 * 2; i += 2)
      quietest = std::min(quietest, std::fabs(during[i]) + std::fabs(during[i + 1]));
    check(quietest < 0.2, "the output dips while the path changes");
    other.run(600);
    live.run(48000);
    other.run(48000);
    check(difference(live.run(2000), other.run(2000)) < 1e-6, "a moved module settles on the new order");
    check(live.step < 0.2, "no jump while moving: " + std::to_string(live.step));
  }
  // Bypass fades both ways and ends exactly on the dry signal.
  {
    const ModuleData clip = [] {
      ModuleData m = make_module(ModuleType::Clipper, 1);
      m.p[0] = 12;  // loud and flat-topped, but without steps of its own
      m.p[1] = -6;
      return m;
    }();
    Player live(rack_of({clip})), dry(rack_of({}));
    live.run(4800);
    dry.run(4800);
    live.edit(Edit::module_on(1, false));
    live.step = 0;
    live.run(1000);
    dry.run(1000);
    check(difference(live.run(1000), dry.run(1000)) == 0.0, "bypassed is dry");
    check(live.step < 0.1, "no click on bypass");
    live.edit(Edit::module_on(1, true));
    live.step = 0;
    live.run(1000);
    check(live.step < 0.1, "no click on return");
    check(difference(live.run(1000), dry.run(1000)) > 0.01, "and it is back");
  }
  // Space makes the signal stereo for what follows it.
  {
    ModuleData space = make_module(ModuleType::Space, 1);
    space.p[0] = 100;
    ModuleData side = make_module(ModuleType::Eq, 2, kEqSide);
    side.eq.band[0] = new_band(110.0f, 24.0f);
    Player before(rack_of({side, space})), after(rack_of({space, side}));
    const auto a = before.run(9600), b = after.run(9600);
    double wide_a = 0, wide_b = 0;
    for (std::size_t i = 4000; i < a.size(); i += 2) {
      wide_a = std::max(wide_a, std::fabs(a[i] - a[i + 1]));
      wide_b = std::max(wide_b, std::fabs(b[i] - b[i + 1]));
    }
    check(wide_a > 0.01 && wide_b > wide_a * 1.5, "a side EQ works only after Space");
  }
  // Each copy of a module is modulated on its own.
  {
    ModuleData first = make_module(ModuleType::TubeSat, 1), second = make_module(ModuleType::TubeSat, 2);
    first.p[0] = second.p[0] = 0;
    Patch p = rack_of({first, second});
    p.env[0].enabled = true;
    EnvLinks links;
    links.routes[links.count++] = make_route(0, target_key(2, 0), LinkMode::Up, 0.8f);
    write_links(p, 0, links);
    Player live(p);
    live.env[0] = 1.0f;
    ModuleData driven = make_module(ModuleType::TubeSat, 2);
    driven.p[0] = 0.8f * 100.0f;
    Player want(rack_of({driven}));
    live.run(24000);
    want.run(24000);
    check(difference(live.run(1000), want.run(1000)) < 1e-4, "a route moves its own module");
    live.edit(Edit::of_links(0, EnvLinks{}));
    live.run(24000);
    Player clean(rack_of({}));
    clean.run(49000);
    check(difference(live.run(1000), clean.run(1000)) == 0.0, "without its links the module is back at its setting");
  }
  // A removed band route returns the band to its setting.
  {
    ModuleData eq = make_module(ModuleType::Eq, 1);
    eq.eq.band[0] = new_band(110.0f, 0.0f);
    Patch p = rack_of({eq});
    p.env[0].enabled = true;
    Player plain(p);
    EnvLinks links;
    links.routes[links.count++] = make_route(0, target_key(1, 0), LinkMode::Up, 0.5f);
    write_links(p, 0, links);
    Player live(p);
    live.env[0] = 1.0f;
    live.run(24000);
    plain.run(24000);
    check(difference(live.run(1000), plain.run(1000)) > 0.1, "the route boosts the band");
    live.edit(Edit::of_links(0, EnvLinks{}));
    live.run(24000);
    plain.run(24000);
    check(difference(live.run(1000), plain.run(1000)) < 1e-6, "and without it the band is flat again");
  }
  // Every module type can be added to a playing chain and does something.
  for (int t = 0; t < kModuleTypes; ++t) {
    const ModuleType type = static_cast<ModuleType>(t);
    Player live(rack_of({})), dry(rack_of({}));
    live.run(4800);
    dry.run(4800);
    ModuleData m = make_module(type, 1);
    if (type == ModuleType::Eq) m.eq.band[0] = new_band(110.0f, 18.0f);
    if (type == ModuleType::Shaper) m.shaper = {true, 1.0f, 2, {0.0f, 1.0f}, {1.0f, 1.0f}};
    if (type == ModuleType::Clipper) m.p[0] = 30;
    if (type == ModuleType::Gate) m.p[0] = -6;  // above the test tone's -6 dB: closed
    live.edit(Edit::insert(m, 0));
    live.run(4800);
    dry.run(4800);
    const double changed = difference(live.run(4800, 0.4), dry.run(4800, 0.4));
    check(changed > 0.01 && live.finite, std::string("adding changes the sound: ") + module_info(type).name);
    live.edit(Edit::remove(1));
    live.run(24000);
    dry.run(24000);
    live.run(100);
    dry.run(100);
    check(difference(live.run(1000), dry.run(1000)) == 0.0, std::string("removing restores it: ") + module_info(type).name);
  }
  // Random changes while playing, many of them before the chain has caught up, and whole
  // patches loaded in between: the pool never runs dry and the audio stays finite.
  std::mt19937 rng(21);
  for (int round = 0; round < 12; ++round) {
    Player live(fixture_patch(round));
    for (int k = 0; k < 1200; ++k) {
      live.edit(random_edit(rng, *live.patch, true));
      if (rng() % 50 == 0) {
        for (float& v : live.env) v = (rng() % 100) / 100.0f;
        live.run(1 + rng() % 400);
      }
      if (rng() % 400 == 0) {
        *live.patch = fixture_patch(rng() % kPresetCount);
        live.chain->load(*live.patch);
      }
      if (rng() % 500 == 0) live.chain->reset();
      if (rng() % 600 == 0) {
        live.chain->set_rate(rng() & 1 ? 44100.0 : 96000.0);
        live.chain->load(*live.patch);
      }
    }
    live.run(500);
    check(live.finite, "random changes stay finite, round " + std::to_string(round));
    // What is playing is the patch: a fresh chain of it settles on the same sound.
    check_valid(*live.patch, "random changes");
  }
  // Eight equalisers replaced by eight others, several times over.
  {
    auto eight = [](int first) {
      Patch p = rack_of({});
      for (int i = 0; i < 8; ++i) insert_module(p.rack, make_module(ModuleType::Eq, first + i), i);
      return p;
    };
    Player live(eight(1));
    for (int k = 0; k < 20; ++k) {
      *live.patch = eight(1 + (k % 3) * 100);
      live.chain->load(*live.patch);
      live.run(50);
    }
    for (int k = 0; k < 60; ++k) {
      live.edit(Edit::remove(live.patch->rack.modules[0].uid));
      live.edit(Edit::insert(make_module(ModuleType::Eq, 500 + k), 7));
      if (k % 5 == 0) live.run(30);
    }
    ModuleData boost = live.patch->rack.modules[7];
    live.run(1000);
    BandData b = new_band(110.0f, 24.0f);
    live.peak = 0;
    live.edit(Edit::of_band(boost.uid, 0, b));
    live.run(9600);
    check(live.peak > 2.0 && live.finite, "the newest module is playing");
  }
}

// The type 0 curve written out: its segment shape must stay exactly this.
double curve_formula(double t, double c) {
  c = std::clamp(c, -1.0, 1.0);
  if (c < 0.0) return t - ((1.0 - std::pow(1.0 - t, 4.0)) - t) * c;
  if (c > 0.0) return t + (std::pow(t, 4.0) - t) * c;
  return t;
}

void test_segments() {
  for (double c = -1.0; c <= 1.0; c += 0.05)
    for (double t = 0.0; t <= 1.0; t += 0.01)
      check(dsp::segment_shape(dsp::kSegmentCurve, t, c) == curve_formula(t, c), "type 0 matches the curve formula");
  for (int type = 0; type < dsp::kSegmentTypes; ++type) {
    for (double c = -1.0; c <= 1.0; c += 0.125) {
      check(std::fabs(dsp::segment_shape(type, 0.0, c)) < 1e-9, "starts at the first point");
      check(std::fabs(dsp::segment_shape(type, 1.0, c) - 1.0) < 1e-9, "ends at the second point");
      double last = -1e-9;
      for (int i = 0; i <= 1000; ++i) {
        const double v = dsp::segment_shape(type, i / 1000.0, c);
        check(v >= -1e-9 && v <= 1.0 + 1e-9 && v >= last - 1e-9, "monotonic, type " + std::to_string(type));
        last = v;
      }
    }
  }
  check(dsp::segment_shape(dsp::kSegmentHold, 0.999, 0) == 0.0, "hold holds");
  check(dsp::segment_shape(dsp::kSegmentLinear, 0.3, 0.9) == 0.3, "linear ignores the curve");
  for (int n = 2; n <= 16; ++n) check(dsp::stair_count(dsp::stair_curve(n)) == n, "stair count round trip");
  check(dsp::segment_shape(dsp::kSegmentSCurve, 0.25, 1.0) < 0.25 &&
            dsp::segment_shape(dsp::kSegmentSCurve, 0.25, -1.0) > 0.25,
        "the S bends both ways");
  const ShapePt pts[3] = {{0, 0, 0, dsp::kSegmentHold}, {0.5f, 1, 0, dsp::kSegmentLinear}, {1, 0, 0}};
  check(dsp::shape_eval(pts, 3, 0.49) == 0.0 && std::fabs(dsp::shape_eval(pts, 3, 0.75) - 0.5) < 1e-9,
        "shape_eval uses the segment types");
}

// The modulation formula the synth and the editor share.
void test_modulation() {
  const BandData base = new_band(1000.0f, 6.0f);
  const BandData m = modulated_band(base, 0.5f, 0.2f, -0.25f, 96.0);
  check(m.gain_db == 18.0f && std::fabs(m.freq - 2000.0f) < 0.01f && std::fabs(m.q - 0.5f) < 1e-6, "formula");
  check(modulated_band(base, 10.0f, 10.0f, 10.0f, 30.0).gain_db == 30.0f &&
            modulated_band(base, -10.0f, 10.0f, 10.0f, 96.0).freq == 20000.0f &&
            modulated_band(base, 0, -10.0f, -10.0f, 96.0).q == 0.05f,
        "limits");
  Patch p = fixture_patch(0);
  const int eq = legacy::kUidMainEq;
  for (auto& e : p.env) e.enabled = true;
  p.route_count = 3;
  p.routes[0] = {0, target_key(eq, 0), 0.5f};   // band 1 gain
  p.routes[1] = {2, target_key(eq, 0), 0.25f};  // band 1 gain again
  p.routes[2] = {2, target_key(eq, 1), -1.0f};  // band 1 frequency
  find_module(p.rack, eq)->eq.band[0] = base;
  float env[kModSources] = {0.4f, 0, 0.8f, 0, 0, 0, 0, 0};
  check(std::fabs(mod_amount(p, env, target_key(eq, 0)) - 0.4f) < 1e-6 &&
            std::fabs(mod_amount(p, env, target_key(eq, 1)) + 0.8f) < 1e-6 &&
            mod_amount(p, env, target_key(eq, 2)) == 0.0f,
        "route sums");
  const BandData now = band_under_modulation(p, eq, 0, env);
  check(std::fabs(now.gain_db - (6.0f + 0.4f * 24.0f)) < 1e-4 && std::fabs(now.freq - 62.5f) < 0.01f, "band now");
  check(band_moves(p, eq, 0) && !band_moves(p, eq, 1) && !band_moves(p, legacy::kUidPostEq, 0), "which bands move");
  p.env[0].enabled = p.env[2].enabled = false;
  check(!band_moves(p, eq, 0), "switched-off envelopes move nothing");
  p.env[0].enabled = true;
  find_module(p.rack, eq)->eq.band[0].enabled = false;
  check(!band_moves(p, eq, 0) && !band_under_modulation(p, eq, 0, env).enabled, "a removed band");
}

// A route's floor and curve, a macro's depth and manual position: the maths, the edits and the file.
void test_route_range() {
  Patch p = fixture_patch(0);
  for (auto& e : p.env) e.enabled = true;
  const int t = target_key(legacy::kUidMainEq, 10);
  RouteData r = make_route(1, t, LinkMode::Up, 0.5f);
  check(route_min(r) == 0.0f && route_max(r) == 0.5f, "a plain route runs from nothing to its amount");
  r.lo = -0.25f;
  check(route_min(r) == -0.25f && route_max(r) == 0.25f, "a floor moves both ends");
  check(route_offset(p, r, 0.0f) == -0.25f && route_offset(p, r, 1.0f) == 0.25f && route_live(r), "the ends are met");
  const RouteData mid = make_route(1, t, LinkMode::Center, 0.5f);
  check(route_min(mid) == -0.25f && route_max(mid) == 0.25f, "a centered route is the same range");
  RouteData flat = make_route(1, t, LinkMode::Up, 0.0f);
  check(!route_live(flat), "an empty route does nothing");
  flat.lo = 0.1f;
  check(route_live(flat) && route_offset(p, flat, 0.7f) == 0.1f, "a floor alone still moves the setting");
  RouteData late = make_route(1, t, LinkMode::Up, 1.0f), early = late;
  late.curve = 0.5f;
  early.curve = -0.5f;
  check(route_offset(p, late, 0.5f) < 0.5f && route_offset(p, early, 0.5f) > 0.5f, "the curve bends late and early");
  check(route_offset(p, late, 0.0f) == 0.0f && std::fabs(route_offset(p, late, 1.0f) - 1.0f) < 1e-6f, "but keeps the ends");

  // Edits: set one route, remove it.
  Patch q = fixture_patch(0);
  EnvLinks links;
  links.count = 1;
  links.routes[0] = make_route(1, t, LinkMode::Up, 0.5f);
  write_links(q, 1, links);
  const int before = q.route_count;
  RouteData tuned = read_links(q, 1).routes[0];
  tuned.lo = -0.5f;
  tuned.curve = 0.25f;
  apply_edit(q, Edit::of_route(tuned));
  const RouteData got = read_links(q, 1).routes[0];
  check(got.lo == -0.5f && got.curve == 0.25f && got.amount == 0.5f && q.route_count == before, "RouteSet tunes in place");
  RouteData wild = tuned;
  wild.lo = std::numeric_limits<float>::quiet_NaN();
  wild.curve = 9.0f;
  apply_edit(q, Edit::of_route(wild));
  check(read_links(q, 1).routes[0].lo == 0.0f && read_links(q, 1).routes[0].curve == 1.0f, "wild numbers are brought into range");
  // The file keeps them.
  apply_edit(q, Edit::of_route(tuned));
  const int macro = free_mod_slot(q);
  apply_edit(q, Edit::of(EditKind::ModAdd, macro, 1));
  check(macro >= 0 && has_mod(q, macro) && q.macro[macro], "a macro was added");
  apply_edit(q, Edit::of(EditKind::MacroTune, macro, 0, 0.5f));
  apply_edit(q, Edit::of(EditKind::MacroTune, macro, 1, 0.75f));
  apply_edit(q, Edit::of(EditKind::MacroTune, macro, 2, 1.0f));
  apply_edit(q, Edit::of(EditKind::MacroTune, macro, 0, 9.0f));
  check(q.macro_tune[macro].depth == kMacroMaxDepth, "the depth is bounded");
  apply_edit(q, Edit::of(EditKind::MacroTune, macro, 0, 0.5f));
  const std::vector<uint8_t> bytes = write_patch(q);
  Patch back = fixture_patch(0);
  check(read_patch(back, bytes.data(), bytes.size()), "a patch with a floor and a macro tune loads");
  const RouteData loaded = read_links(back, 1).routes[0];
  check(loaded.lo == -0.5f && loaded.curve == 0.25f, "the floor and curve are kept");
  const MacroTune tune = back.macro_tune[macro];
  check(tune.depth == 0.5f && tune.position == 0.75f && tune.manual, "the macro's depth and position are kept");
  {
    // (A new modulator's unused envelope points are tidied by the first load, so compare the second.)
    const std::vector<uint8_t> second = write_patch(back);
    Patch third = fixture_patch(0);
    check(read_patch(third, second.data(), second.size()) && write_patch(third) == second, "and write back the same");
  }
  Patch plain = fixture_patch(0);
  const std::vector<uint8_t> plain_bytes = write_patch(plain);
  Patch again = fixture_patch(0);
  check(read_patch(again, plain_bytes.data(), plain_bytes.size()) && write_patch(again) == plain_bytes,
        "a patch without any is the same bytes as before");
  // A macro at half depth moves half as far; manual is seen as moving by modulation_now.
  Patch m = q;
  RouteData mr = make_route(macro, t, LinkMode::Up, 1.0f);
  m.route_count = 0;
  m.routes[m.route_count++] = mr;
  m.macro_tune[macro].depth = 0.5f;
  check(route_offset(m, mr, 1.0f) == 0.5f, "depth scales a macro");
  m.macro_tune[macro].depth = -1.0f;
  check(route_offset(m, mr, 1.0f) == -1.0f, "and a negative depth inverts it");
  LiveState live;
  float env[kModSources];
  for (float& v : env) v = kModIdle;
  m.macro_tune[macro].manual = true;
  live.env_value[macro].store(0.4f);
  check(modulation_now(m, &live, env) && env[macro] == 0.4f, "a macro on manual moves with no note");
  m.macro_tune[macro].manual = false;
  check(!modulation_now(m, &live, env), "and not when it is on auto");
  // Removing.
  apply_edit(q, Edit::remove_route(1, t));
  check(read_links(q, 1).count == 0, "RouteSet removes");
}

void test_links() {
  Patch p = fixture_patch(0);
  for (auto& e : p.env) e.enabled = true;
  const int eq = legacy::kUidMainEq;
  // The three ways of modulating.
  const int t = target_key(eq, 10);
  const RouteData up = make_route(1, t, LinkMode::Up, 0.5f), down = make_route(1, t, LinkMode::Down, 0.5f),
                  mid = make_route(1, t, LinkMode::Center, 0.5f);
  check(up.target == t && up.source == 1 && link_mode(up) == LinkMode::Up && link_mode(down) == LinkMode::Down &&
            link_mode(mid) == LinkMode::Center && down.amount == -0.5f && mid.amount == 0.5f,
        "route encoding");
  for (const float v : {0.0f, 0.25f, 0.5f, 1.0f}) {
    check(route_offset(p, up, v) == v * 0.5f && route_offset(p, down, v) == -v * 0.5f, "up and down");
    check(route_offset(p, mid, v) == (v - 0.5f) * 0.5f, "centered");
  }
  p.env[1].enabled = false;
  check(route_offset(p, mid, 0.0f) == 0.0f, "a switched-off envelope does not pull a centered link");

  // An envelope's links are replaced in place; the others stay as they are.
  const Patch f = fixture_patch(2);
  for (int env = 0; env < kModSources; ++env) {
    Patch q = f;
    write_links(q, env, read_links(q, env));
    for (int other = 0; other < kModSources; ++other) {
      const EnvLinks a = read_links(f, other), b = read_links(q, other);
      check(a.count == b.count && std::equal(a.routes, a.routes + a.count, b.routes),
            "rewriting links changes nothing");
    }
    EnvLinks full;
    for (int i = 0; i < kLinksPerEnvelope; ++i)
      full.routes[full.count++] = make_route(7, target_key(eq, i * 3), LinkMode::Up, 1);
    full.count = 99;  // out of range
    write_links(q, env, full);
    const EnvLinks got = read_links(q, env);
    check(got.count == kLinksPerEnvelope && got.routes[0].source == env && q.route_count <= kMaxRoutes, "four links");
    for (int other = 0; other < kModSources; ++other)
      if (other != env) check(read_links(q, other).count == read_links(f, other).count, "other envelopes keep theirs");
    write_links(q, env, EnvLinks{});
    check(read_links(q, env).count == 0, "all removed");
  }
  Patch q = f;
  for (int env = 0; env < kModSources; ++env) {
    EnvLinks four;
    for (int i = 0; i < 4; ++i) four.routes[four.count++] = make_route(env, target_key(eq, i), LinkMode::Up, 1);
    apply_edit(q, Edit::of_links(env, four));
  }
  check(q.route_count == std::min(kModSources * kLinksPerEnvelope, kMaxRoutes), "links up to the route limit");
  const int linked = q.route_count;
  apply_edit(q, Edit::of_links(kModSources, EnvLinks{}));
  check(q.route_count == linked, "no such envelope");

  // Targets that do not exist are not linked.
  Patch bad = f;
  EnvLinks junk;
  junk.routes[junk.count++] = make_route(0, target_key(999, 0), LinkMode::Up, 1);
  junk.routes[junk.count++] = make_route(0, target_key(eq, 3 * 7), LinkMode::Up, 1);  // band 8 cannot be modulated
  junk.routes[junk.count++] = make_route(0, target_key(legacy::kUidClipper, 0), LinkMode::Up, 1);
  write_links(bad, 0, junk);
  check(read_links(bad, 0).count == 0, "impossible links are dropped");

  // Names and units.
  const Patch& r = f;
  check(destination_name(r, target_key(eq, 6)) == "EQ 3 GAIN" &&
            destination_name(r, target_key(legacy::kUidPostEq, 12)) == "POST 5 GAIN" &&
            destination_name(r, target_key(legacy::kUidDistortion, 0)) == "SAT DRIVE" &&
            destination_name(r, target_key(legacy::kUidPreEq, 1)) == "PRE 1 FREQ" &&
            destination_name(r, target_key(legacy::kUidFlanger, 2)) == "FLANGER FEEDBACK",
        "destination names");
  auto text = [&](int target, float s) { return strength_text(destination_of(r, target), s); };
  check(text(target_key(eq, 0), 0.5f) == "12.0 dB" && text(target_key(eq, 1), 0.2f) == "1.00 oct" &&
            text(target_key(eq, 2), 0.25f) == "x2.00" && text(target_key(legacy::kUidTube, 0), 0.25f) == "25 %" &&
            text(target_key(legacy::kUidFlanger, 1), 0.5f) == "3.90 ms",
        "strength units");
}

// A patch as version 5 saved it: eight envelopes, then the oscillators' apart, and routes
// numbered from the first of the eight.
std::vector<uint8_t> version5_bytes(const Patch& p) {
  std::vector<uint8_t> out;
  auto put = [&](const auto& v) { io::put(out, v); };
  for (int i = 0; i < kPresetEnvs; ++i) io::visit_env(p.env[kOscEnvs + i], put);
  for (int o = 0; o < kOscEnvs; ++o) {
    put(p.env[o].enabled);
    put(p.env[o].points);
    for (int k = 0; k < 12; ++k) {
      put(p.env[o].pts[k].x);
      put(p.env[o].pts[k].y);
      put(p.env[o].pts[k].curve);
      put(p.env[o].pts[k].type);
    }
  }
  std::vector<RouteData> routes;
  for (int r = 0; r < p.route_count; ++r)
    if (target_osc(p.routes[r].target) < 0) {
      RouteData old = p.routes[r];
      old.source -= kOscEnvs;
      routes.push_back(old);
    }
  put(static_cast<int>(routes.size()));
  routes.resize(kPresetRoutes, RouteData{0, 0, 0.0f});
  for (const RouteData& r : routes) io::visit_route(r, put);
  // The rack is saved as it still is.
  std::vector<uint8_t> now = write_patch(p);
  std::vector<uint8_t> body;
  io::visit_body(p, [&](const auto& v) { io::put(body, v); });
  io::write_oscillators(p, body);  // version 5 had none, nor the settings they share
  io::Reader rack{now.data(), now.size(), body.size() + 1 + 4};
  int count = 0;
  rack.get(count);
  for (int i = 0; i < count; ++i) {
    int type = 0, uid = 0, length = 0;
    rack.get(type); rack.get(uid); rack.get(length);
    rack.at += static_cast<std::size_t>(length);
  }
  out.insert(out.end(), now.begin() + static_cast<std::ptrdiff_t>(body.size() + 1 + 4),
             now.begin() + static_cast<std::ptrdiff_t>(rack.at));
  return out;
}

void test_version5() {
  for (int i = 0; i < kPresetCount; ++i) {
    Patch factory = fixture_patch(i);
    factory.ideal_note = -1;  // versions before 9 did not save an ideal note
    const auto old = version5_bytes(factory);
    Patch loaded = factory;
    check(read_patch(loaded, old.data(), old.size(), 5) && bytes_of(loaded) == bytes_of(factory),
          "a version 5 patch loads as the same patch" + preset_name(i));
  }
  // Edits made to an oscillator's envelope and to the links come through.
  Patch edited = fixture_patch(5);
  edited.env[1].pts[1].y = 0.123f;
  edited.env[2].enabled = false;
  edited.env[kOscEnvs].pts[1].y = 0.456f;
  const auto old = version5_bytes(edited);
  Patch loaded = fixture_patch(5);
  check(read_patch(loaded, old.data(), old.size(), 5) && loaded.env[1].pts[1].y == 0.123f && !loaded.env[2].enabled &&
            loaded.env[kOscEnvs].pts[1].y == 0.456f && loaded.route_count == edited.route_count,
        "version 5 edits");
  check(!read_patch(loaded, old.data(), old.size() - 1, 5), "a cut off version 5 patch is refused");
}

}  // namespace

int main() {
  test_conversion();
  test_version5();
  test_saving();
  test_legacy_states();
  test_edits();
  test_chain();
  test_segments();
  test_modulation();
  test_links();
  test_route_range();
  std::printf(failures == 0 ? "state ALL OK\n" : "%d state FAILURE(S)\n", failures);
  return failures == 0 ? 0 : 1;
}
