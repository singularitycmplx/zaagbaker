// ZAAGBAKER engine.
//
// A native VST3 instrument: oscillators with tempo-synced shape envelopes (three in a factory
// preset), samplers, eight modulation envelopes, and a signal path of effect modules
// (rack/chain.h). Guesses are marked "ASSUMPTION" and listed in the README.
//
// Signal flow:
//   oscillators (mono) -> the preset's rack, first to last -> master
//   samplers -> the same, or around the rack straight to the master output

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>
#include <string>
#include <thread>

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

#include "dsp.h"
#include "dsp/bake_player.h"
#include "dsp/beat_clock.h"
#include "dsp/sample_player.h"
#include "factory.h"
#include "version.h"
#include "rack/chain.h"
#include "rack/envelope_freeze.h"
#include "rack/key_pitch.h"
#include "rack/legacy.h"
#include "rack/fxp.h"
#include "rack/patch_io.h"
#ifndef ZAAGBAKER_HEADLESS
#include "community/curl_transport.h"
#include "ui/factory_install.h"
#include "ui/preset_library.h"
#include "ui/storage.h"
#include "ui/zaagbaker_view.h"
#endif
#include "ui/editor_state.h"
#include "ui/pitch_baker.h"
#include "ui/sample_bank.h"
#ifndef ZAAGBAKER_HEADLESS
#include "ui/local_preview.h"
#endif

namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;
using zaagbaker::kFactoryCount;
using zaagbaker::dsp::db_to_lin;
using zaagbaker::dsp::kTwoPi;
using zaagbaker::dsp::shape_eval;
using zaagbaker::ui::OscKind;
using zaagbaker::ui::Patch;

constexpr ParamID kPresetId = 0;
constexpr ParamID kMasterId = 1;
constexpr ParamID kTempoId = 2;  // fallback tempo when the host does not provide one
// Editor controls that are host parameters (see ui/editor_state.h for the ranges). Id 3 was the
// stage order switch of earlier versions.
constexpr ParamID kClipColourId = zaagbaker::ui::kParamClipColour;
// The master pitch: after every preset's path, so it is a plugin setting and not a module.
constexpr ParamID kMasterPitchId = zaagbaker::ui::kParamMasterPitch;
constexpr ParamID kPitchBendId = zaagbaker::ui::kParamPitchBend;
constexpr double kMasterPitchRange = 24.0;  // semitones either way
// MIDI pitch bend's standard range: a full deflection is two semitones. Pitch bend is speed
// performance data, not a patch setting, so it is not in the editor and is never saved.
constexpr double kPitchBendRange = 2.0;
constexpr int kVoices = 16;
constexpr int kOscs = zaagbaker::ui::kMaxOscs;  // oscillator slots

#if !defined(ZAAGBAKER_HEADLESS) && !defined(ZAAGBAKER_EFFECTS)
// Keeps the saved sign-in refreshed even when the editor window is closed. Networking and file
// access stay off the audio thread; each instance has its own short-lived access credential.
class SessionKeeper {
 public:
  SessionKeeper() : thread_([this] { run(); }) {}
  ~SessionKeeper() {
    { std::lock_guard<std::mutex> lock(mutex_); stopped_ = true; }
    wake_.notify_one();
    if (thread_.joinable()) thread_.join();
  }
 private:
  void run() {
    auto transport = std::make_shared<zaagbaker::community::CurlTransport>();
    const auto session = zaagbaker::ui::user_paths().path(zaagbaker::ui::UserLocation::CommunitySession);
    zaagbaker::community::Community client(transport, zaagbaker::community::kServiceUrl,
                                           session);
    for (;;) {
      client.reload_session();
      const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
      client.poll(now);
      std::unique_lock<std::mutex> lock(mutex_);
      if (wake_.wait_for(lock, std::chrono::seconds(5), [this] { return stopped_; })) break;
    }
  }
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stopped_ = false;
  std::thread thread_;
};
#endif

// Legacy ADSR, kept for presets with legacyAdsr = 1 and for the pitch envelope's
// ADSR mode. Times are in milliseconds. Includes the hold stage the presets store.
struct Adsr {
  enum class Stage { Idle, Attack, Hold, Decay, Sustain, Release };
  Stage stage = Stage::Idle;
  double level = 0.0;
  double rate_per_sample = 0.0;  // used by release
  double elapsed = 0.0;          // samples in the current stage

  void gate_on() { stage = Stage::Attack; elapsed = 0.0; }
  void gate_off(double release_ms, double sr) {
    if (stage == Stage::Idle) return;
    const double samples = std::max(1.0, release_ms * 0.001 * sr);
    rate_per_sample = level / samples;
    stage = Stage::Release;
    elapsed = 0.0;
  }
  bool finished() const { return stage == Stage::Idle; }

  double next(double attack_ms, double hold_ms, double decay_ms, double sustain, double sr) {
    switch (stage) {
      case Stage::Idle:
        return 0.0;
      case Stage::Attack: {
        const double samples = std::max(1.0, attack_ms * 0.001 * sr);
        level = std::min(1.0, level + 1.0 / samples);
        if (level >= 1.0) { stage = Stage::Hold; elapsed = 0.0; }
        break;
      }
      case Stage::Hold:
        if (elapsed >= hold_ms * 0.001 * sr) { stage = Stage::Decay; elapsed = 0.0; }
        break;
      case Stage::Decay: {
        const double samples = std::max(1.0, decay_ms * 0.001 * sr);
        level -= (1.0 - sustain) / samples;
        if (level <= sustain) { level = sustain; stage = Stage::Sustain; }
        break;
      }
      case Stage::Sustain:
        level = sustain;
        break;
      case Stage::Release:
        level -= rate_per_sample;
        if (level <= 0.0) { level = 0.0; stage = Stage::Idle; }
        break;
    }
    elapsed += 1.0;
    return level;
  }
};

// How far the envelope override's fader may move in one block and still count as a smooth move.
constexpr double kOverrideSmoothBeats = 0.1;

// Where a held ADSR is `ms` after its note-on, for the envelope override.
double adsr_at(double ms, double attack_ms, double hold_ms, double decay_ms, double sustain) {
  if (ms < attack_ms) return ms / attack_ms;
  ms -= attack_ms + hold_ms;
  if (ms < 0.0) return 1.0;
  return ms < decay_ms ? 1.0 - (1.0 - sustain) * ms / decay_ms : sustain;
}

// ---------------------------------------------------------------------------
// Oscillators
// ---------------------------------------------------------------------------

// Each kind of synth oscillator has its own waveform routine:
//   SUB        osc_a_wave (types 0..7, blend ignored)
//   BLEND      general_wave, with the blend
//   WAVETABLE  wavetable_wave, the additive wavetable
double wave_sample(OscKind kind, int wave, double phase, double dt, double position, double blend) {
  const double p = phase - std::floor(phase);  // 0..1
  dt = std::min(dt, 0.49);                     // the step is clamped at 0.49
  if (kind == OscKind::Wavetable) return zaagbaker::dsp::wavetable_wave(wave, position, p, dt);
  if (kind == OscKind::Blend) return zaagbaker::dsp::general_wave(wave, p, dt, blend);
  return zaagbaker::dsp::osc_a_wave(wave, p, dt, blend);
}

struct Voice {
  bool active = false;
  bool gate = false;
  int pitch = 60;
  int note_id = -1;
  double velocity = 0.0;
  double tuning_semis = 0.0;  // the note's own detune (VST3 note-on tuning), in semitones
  double age = 0.0;            // samples since note-on
  double release_gain = 1.0;   // fade applied after note-off
  double phase[kOscs] = {};
  double env_cycle[kOscs] = {};  // loop cycle index of each shape envelope
  double lp_state[kOscs] = {};
  Adsr osc_adsr[kOscs];
  Adsr pitch_adsr;
  // Samples from the envelope override's restart of the beat-synced phases: negative while fading out to it.
  int restart_age = 1 << 20;
  Voice() { std::fill(std::begin(env_cycle), std::end(env_cycle), -1.0); }
};

class ZaagBakerSynth final : public SingleComponentEffect, public IMidiMapping {
 public:
  // IMidiMapping brings its own FUnknown base: keep one reference count for the whole component.
  uint32 PLUGIN_API addRef() override { return SingleComponentEffect::addRef(); }
  uint32 PLUGIN_API release() override { return SingleComponentEffect::release(); }
  // The host maps MIDI pitch bend to the plugin's own parameter (VST3 has no pitch bend event).
  // Every channel uses the same parameter: the synth is monophonic, so there is one bend at a time.
  tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
    QUERY_INTERFACE(iid, obj, IMidiMapping::iid, IMidiMapping)
    return SingleComponentEffect::queryInterface(iid, obj);
  }
  tresult PLUGIN_API getMidiControllerAssignment(int32 busIndex, int16 /*channel*/,
                                                 CtrlNumber midiControllerNumber,
                                                 ParamID& id) override {
#ifndef ZAAGBAKER_EFFECTS
    if (busIndex == 0 && midiControllerNumber == ControllerNumbers::kPitchBend) {
      id = kPitchBendId;
      return kResultTrue;
    }
#endif
    return kResultFalse;
  }
#ifdef ZAAGBAKER_TESTING
  zaagbaker::ui::LiveState& test_live() { return live_; }
  void test_patch(const Patch& patch) {
    *current_ = patch;
    chain_.load(*current_);
    rack_pitch_modules_.store(zaagbaker::ui::count_of(current_->rack, zaagbaker::ui::ModuleType::PitchShift));
    control_counter_ = 0;
    ++bake_epoch_;
    bake_dirty_ = true;
  }
  int test_voice_pitch() const { return voices_[0].pitch; }
  zaagbaker::ui::NoteQueue& test_notes() { return notes_; }
  void test_edit(const zaagbaker::ui::Edit& e) { edits_.push(e); }
  void test_set_alternate(const Patch& patch) {
    std::lock_guard<std::mutex> lock(load_mutex_);
    alternate_ = std::make_unique<Patch>(patch);
  }
#endif
  static FUnknown* createInstance(void*) {
    return static_cast<IAudioProcessor*>(new ZaagBakerSynth());
  }

  tresult PLUGIN_API initialize(FUnknown* context) override {
#ifndef ZAAGBAKER_HEADLESS
    if (!render_only_) diagnostics_ = std::make_shared<zaagbaker::ui::DiagnosticLog>();
    char log_message[128];
    std::snprintf(log_message, sizeof log_message, "initialize begin version=%s build=%s variant=%s", zaagbaker::kVersion, zaagbaker::kBuildId,
                  zaagbaker::kEffectsBuild ? "effects" : "instrument");
    zaagbaker::ui::diagnostic_log(diagnostics_, log_message);
#endif
    const auto result = SingleComponentEffect::initialize(context);
    if (result != kResultOk) return result;
#ifdef ZAAGBAKER_EFFECTS
    addAudioInput(STR16("Stereo In"), SpeakerArr::kStereo);
#else
    addEventInput(STR16("Note In"), 16);
#endif
    addAudioOutput(STR16("Stereo Out"), SpeakerArr::kStereo);
    // A list parameter, so a plain value of N selects preset N and hosts show names.
    auto* presets = new StringListParameter(
        STR16("Preset"), kPresetId, nullptr,
        ParameterInfo::kCanAutomate | ParameterInfo::kIsList);
    for (int i = 0; i < kFactoryCount; ++i) {
      std::u16string name;
      for (const char* c = zaagbaker::legacy::factory_patch(i).name; *c; ++c)
        name.push_back(static_cast<char16_t>(*c));
      presets->appendString(reinterpret_cast<const TChar*>(name.c_str()));
    }
    parameters.addParameter(presets);
    // Normalized 0.8 maps to 0 dB (range -24..+6 dB).
    parameters.addParameter(STR16("Master"), STR16("dB"), 0, 0.8,
                            ParameterInfo::kCanAutomate, kMasterId);
    // Used only when the host provides no tempo. Shape envelopes are tempo-synced.
    parameters.addParameter(new RangeParameter(STR16("Tempo"), kTempoId, STR16("BPM"), 40.0, 300.0,
                                               120.0, 0, ParameterInfo::kCanAutomate));
    // The envelope override: a performance control over every envelope's beat position.
    parameters.addParameter(STR16("Envelope Override On"), nullptr, 1, 0.0, ParameterInfo::kCanAutomate,
                            zaagbaker::ui::kParamEnvelopeOverrideOn);
    parameters.addParameter(STR16("Envelope Override Restart"), nullptr, 1, 0.0, ParameterInfo::kCanAutomate,
                            zaagbaker::ui::kParamEnvelopeOverrideRestart);
    parameters.addParameter(new RangeParameter(STR16("Envelope Override"), zaagbaker::ui::kParamEnvelopeOverride,
                                               STR16("bt"), 0.0, zaagbaker::ui::kEnvelopeOverrideBeats, 0.0,
                                               0, ParameterInfo::kCanAutomate));
    // Module settings: each moves the first module of its type in the signal path.
    const TChar* names[] = {STR16("Space Amount"), STR16("Side Low Cut"), STR16("Dry/Wet")};
    const TChar* units[] = {STR16("%"), STR16("Hz"), STR16("%")};
    const double defaults[] = {35.0, 300.0, 1.0};
    for (int i = 0; i < zaagbaker::ui::kHostBindings; ++i) {
      const auto& b = zaagbaker::ui::kHostBinding[i];
      parameters.addParameter(new RangeParameter(names[i], static_cast<ParamID>(b.id), units[i], 0.0, b.max,
                                                 defaults[i], 0, ParameterInfo::kCanAutomate));
    }
#ifndef ZAAGBAKER_EFFECTS
    // Retired with the switchable distortion stage; it does nothing.
    parameters.addParameter(new RangeParameter(STR16("Clip Colour (unused)"), kClipColourId, nullptr, 0.0, 3.0,
                                               0.0, 0, ParameterInfo::kCanAutomate));
    // The master pitch, after the path of every preset. Always on; 0 semitones is transparent.
    // The effects build has no keyboard, so it has no master pitch and no key tracking.
    parameters.addParameter(new RangeParameter(STR16("Master Pitch"), kMasterPitchId, STR16("st"),
                                               -kMasterPitchRange, kMasterPitchRange, 0.0, 0,
                                               ParameterInfo::kCanAutomate));
    // MIDI pitch bend, from the host's MIDI mapping. The editor does not show it: the host's
    // bend lane drives it directly.
    parameters.addParameter(new RangeParameter(STR16("Pitch Bend"), kPitchBendId, STR16("st"),
                                               -kPitchBendRange, kPitchBendRange, 0.0, 0,
                                               ParameterInfo::kCanAutomate));
    parameters.addParameter(STR16("Key Mapped Pitch"), nullptr, 1, 1.0, ParameterInfo::kCanAutomate,
                            zaagbaker::ui::kParamKeyMappedPitch);
    parameters.addParameter(new RangeParameter(STR16("Key Tracking Glide"), zaagbaker::ui::kParamKeyGlide, STR16("ms"),
                                               0.0, zaagbaker::ui::kMaxKeyGlideMs, 0.0, 0, ParameterInfo::kCanAutomate));
    parameters.addParameter(STR16("Key Tracking Legato"), nullptr, 1, 0.0, ParameterInfo::kCanAutomate,
                            zaagbaker::ui::kParamKeyLegato);
    auto* legacy_algorithm = new StringListParameter(STR16("Pitch Algorithm (legacy)"), zaagbaker::ui::kParamPitchAlgorithmLegacy,
                                                     nullptr, ParameterInfo::kCanAutomate | ParameterInfo::kIsList);
    legacy_algorithm->appendString(STR16("Granular"));
    legacy_algorithm->appendString(STR16("Phase vocoder"));
    parameters.addParameter(legacy_algorithm);
    auto* pitch_algorithm = new StringListParameter(STR16("Pitch Algorithm"), zaagbaker::ui::kParamPitchAlgorithm,
                                                     nullptr, ParameterInfo::kCanAutomate | ParameterInfo::kIsList);
    pitch_algorithm->appendString(STR16("Granular"));
    pitch_algorithm->appendString(STR16("Phase vocoder"));
    pitch_algorithm->appendString(STR16("Signalsmith"));
    parameters.addParameter(pitch_algorithm);
    parameters.addParameter(new RangeParameter(STR16("Master Pitch Grain"), zaagbaker::ui::kParamMasterGrain,
                                               STR16("ms"), 10, 40, 40, 0, ParameterInfo::kCanAutomate));
    parameters.addParameter(STR16("Master Pitch Phase Lock"), nullptr, 1, 1.0, ParameterInfo::kCanAutomate,
                            zaagbaker::ui::kParamMasterPhaseLock);
    parameters.addParameter(new RangeParameter(STR16("Master Pitch Tonality"), zaagbaker::ui::kParamMasterTonality,
                                               STR16("Hz"), 0, 20000, 0, 0, ParameterInfo::kCanAutomate));
    parameters.addParameter(new RangeParameter(STR16("Master Pitch Formants"), zaagbaker::ui::kParamMasterFormants,
                                               STR16("st"), -12, 12, 0, 0, ParameterInfo::kCanAutomate));
#endif
    // What the samplers' beat triggers follow, besides the envelopes.
    processContextRequirements.needTransportState().needProjectTimeMusic().needBarPositionMusic().needTempo()
        .needTimeSignature();
    chain_.set_gate_traces(live_.gate_trace);
    chain_.set_eq_taps(live_.eq_taps.get());
    size_direct_delay();
#if !defined(ZAAGBAKER_HEADLESS) && !defined(ZAAGBAKER_EFFECTS)
    // Before anything can read them: extract once, then play from the installed file.
    if (!render_only_ && !zaagbaker::ui::install_wavetables(zaagbaker::ui::config_dir()))
      zaagbaker::ui::diagnostic_log(diagnostics_, "installed wavetables unavailable; using built-in");
#endif
#ifndef ZAAGBAKER_EFFECTS
    zaagbaker::wavetables();  // the first call allocates: not on the audio thread
#endif
    select_preset(0);
#if !defined(ZAAGBAKER_HEADLESS) && !defined(ZAAGBAKER_EFFECTS)
    if (render_only_) return kResultOk;  // it is given its patch; nothing else is needed
    // Extract once on the non-audio initialization thread. Playback always reads the local file.
    if (!zaagbaker::ui::install_factory_library(zaagbaker::ui::config_dir()))
      zaagbaker::ui::diagnostic_log(diagnostics_, "factory library setup unavailable; will retry");
    // The default is an installed file, never an embedded preset.
    const auto root = zaagbaker::ui::presets_dir();
    std::optional<Patch> patch;
    if (!root.empty())
      patch = zaagbaker::ui::read_preset(root / "Factory Presets" / "KICKS A" / "Narwhal on Adderall.zgbkr");
    if (!patch) zaagbaker::ui::diagnostic_log(diagnostics_, "default preset unavailable; using fallback");
    *current_ = patch ? *patch : zaagbaker::ui::fallback_patch();
    samples_.load(*current_);
    select_preset(0);
#endif
    baseline_ = std::make_unique<Patch>(*current_);
    // A starts active; B starts as a copy of it.
    alternate_ = std::make_unique<Patch>(*current_);
    alternate_baseline_ = std::make_unique<Patch>(*baseline_);
    alternate_index_ = preset_index_;
    ab_active_ = 0;
#if !defined(ZAAGBAKER_HEADLESS) && !defined(ZAAGBAKER_EFFECTS)
    try { session_keeper_ = std::make_unique<SessionKeeper>(); }
    catch (...) { zaagbaker::ui::diagnostic_log(diagnostics_, "community session worker unavailable"); }
#endif
#ifndef ZAAGBAKER_HEADLESS
    zaagbaker::ui::diagnostic_log(diagnostics_, "initialize complete");
#endif
    return kResultOk;
  }

  tresult PLUGIN_API terminate() override {
    baker_.stop();
#if !defined(ZAAGBAKER_HEADLESS) && !defined(ZAAGBAKER_EFFECTS)
    session_keeper_.reset();
#endif
#ifndef ZAAGBAKER_HEADLESS
    zaagbaker::ui::diagnostic_log(diagnostics_, "terminate begin");
#endif
    const auto result = SingleComponentEffect::terminate();
#ifndef ZAAGBAKER_HEADLESS
    zaagbaker::ui::diagnostic_log(diagnostics_, "terminate complete");
#endif
    return result;
  }

  tresult PLUGIN_API setActive(TBool state) override {
    if (state) {
      take_loaded_state();
      edits_.drain([this](const zaagbaker::ui::Edit& e) { apply_edit_live(e); });
      env_clock_ = 0.0;
      for (double& t : env_start_) t = 0.0;
      for (auto& v : voices_) v = Voice{};
      chain_.reset();
      chain_.clear_master_pitch();
      key_pitch_.reset();
      last_mapped_note_ = -1;
      pitch_glide_.reset();
      std::fill(std::begin(freeze_setup_consumed_), std::end(freeze_setup_consumed_), false);
      std::fill(std::begin(freeze_runtime_consumed_), std::end(freeze_runtime_consumed_), false);
      freeze_press_order_.fill(0);
      freeze_press_serial_ = 0;
      freeze_held_note_ = -1;
      freeze_frozen_audition_ = false;
      freeze_setup_mode_ = 0;
      freeze_audition_mode_ = -1;
      live_.freeze_preview_held.store(false, std::memory_order_relaxed);
      reset_samplers();
      samples_.load(*current_);  // a file that was missing may be back
      bake_player_.kill();
      std::fill(std::begin(bake_consumed_), std::end(bake_consumed_), false);
      bake_dirty_ = true;
#ifndef ZAAGBAKER_EFFECTS
      if (!render_only_) baker_.start(&ZaagBakerSynth::render_bake);
#endif
    } else {
      baker_.stop();
    }
    return SingleComponentEffect::setActive(state);
  }

  tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
#ifndef ZAAGBAKER_HEADLESS
    char log_message[160];
    std::snprintf(log_message, sizeof log_message, "setupProcessing begin rate=%.1f block=%d mode=%d sampleSize=%d",
                  setup.sampleRate, setup.maxSamplesPerBlock, setup.processMode, setup.symbolicSampleSize);
    zaagbaker::ui::diagnostic_log(diagnostics_, log_message);
#endif
    const auto result = SingleComponentEffect::setupProcessing(setup);
    if (result != kResultOk) return result;
    if (setup.sampleRate > 0 && setup.sampleRate != sample_rate_) {
      sample_rate_ = setup.sampleRate;
      chain_.set_rate(sample_rate_);
      unit_latency_.store(chain_.master_latency(), std::memory_order_relaxed);
      rack_unit_latency_.store(zaagbaker::rack::MasterPitch::latency_for(sample_rate_, 100.0), std::memory_order_relaxed);
      size_direct_delay();
      take_loaded_state();
      select_preset(preset_index_);
    }
#ifndef ZAAGBAKER_HEADLESS
    zaagbaker::ui::diagnostic_log(diagnostics_, "setupProcessing complete");
#endif
    return kResultOk;
  }

  tresult PLUGIN_API setProcessing(TBool) override { return kResultOk; }

  // State: a magic number, the preset, master, tempo, then the saved part of the patch
  // (rack/patch_io.h) with its length in bytes. "0GZ5" to "0GZ7" hold earlier patch versions; the
  // earlier formats, which describe the fixed signal path (rack/legacy.h), load into the factory
  // rack.
  static constexpr int32 kStateMagic = 0x435A4730;     // "0GZC": per-oscillator settings and baseline
  static constexpr int32 kStateMagicGzB = 0x425A4730;  // patch with author
  static constexpr int32 kStateMagicGzA = 0x415A4730;  // independent patch without author
  static constexpr int32 kStateMagicGz9 = 0x395A4730;
  static constexpr int32 kStateMagicGz8 = 0x385A4730;
  static constexpr int32 kStateMagicGz7 = 0x375A4730;
  static constexpr int32 kStateMagicGz6 = 0x365A4730;
  static constexpr int32 kStateMagicGz5 = 0x355A4730;  // "0GZ5"
  static constexpr int32 kStateMagicGz4 = 0x345A4730;  // "0GZ4"
  static constexpr int32 kStateMagicGz3 = 0x335A4730;  // "0GZ3"
  static constexpr int32 kStateMagicGz2 = 0x325A4730;  // "0GZ2"
  static constexpr int32 kMasterPitchTag = 0x43544950;  // "PITC": the master pitch tail
  static constexpr int32 kPitchSettingsTag = 0x5347504d;  // optional settings after the pitch tail
  static constexpr int32 kABTag = 0x41425331;  // "ABS1": the other of the two presets (A or B), after the settings
  static constexpr int32 kKeyGlideTag = 0x31444c47;  // "GLD1": the key tracking glide time, after the two presets
  static constexpr int32 kKeyLegatoTag = 0x3147454c;  // "LEG1": the key tracking legato switch, after the glide

  tresult PLUGIN_API getState(IBStream* state) override {
    if (!state) return kInvalidArgument;
    int32 magic = kStateMagic;
    int32 preset = preset_index_;
    float master = master_db_;
    float tempo = static_cast<float>(fallback_bpm_);
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> baseline_bytes;
    char patch_name[128] = {};
    char patch_author[129] = {};
    char baseline_name[128] = {};
    {
      // A state that was loaded and not yet picked up by the audio side is the current one.
      std::lock_guard<std::mutex> lock(load_mutex_);
      const Patch& patch = load_pending_ ? *loaded_ : *current_;
      bytes = zaagbaker::ui::write_patch(patch);
      std::strncpy(patch_name, patch.name ? patch.name : "", sizeof(patch_name) - 1);
      std::strncpy(patch_author, patch.author ? patch.author : "", sizeof(patch_author) - 1);
      if (baseline_) {
        baseline_bytes = zaagbaker::fxp::encode(*baseline_, 0);
        std::strncpy(baseline_name, baseline_->name ? baseline_->name : "", sizeof(baseline_name) - 1);
      }
    }
    int32 size = static_cast<int32>(bytes.size());
    state->write(&magic, sizeof(magic), nullptr);
    state->write(&preset, sizeof(preset), nullptr);
    state->write(&master, sizeof(master), nullptr);
    state->write(&tempo, sizeof(tempo), nullptr);
    state->write(&size, sizeof(size), nullptr);
    state->write(bytes.data(), size, nullptr);
    state->write(patch_name, sizeof(patch_name), nullptr);
    state->write(patch_author, sizeof(patch_author), nullptr);
    int32 baseline_size = static_cast<int32>(baseline_bytes.size());
    if (state->write(&baseline_size, sizeof(baseline_size), nullptr) != kResultOk) return kResultFalse;
    if (baseline_size && (state->write(baseline_bytes.data(), baseline_size, nullptr) != kResultOk ||
                          state->write(baseline_name, sizeof(baseline_name), nullptr) != kResultOk)) return kResultFalse;
    // A tail after the patch: the master pitch's semitones. States without it load at 0.
    int32 tag = kMasterPitchTag;
    float st = master_pitch_st_.load(std::memory_order_relaxed);
    state->write(&tag, sizeof(tag), nullptr);
    state->write(&st, sizeof(st), nullptr);
    int32 mapped = key_pitch_enabled_.load(std::memory_order_relaxed) ? 1 : 0;
    state->write(&mapped, sizeof(mapped), nullptr);
    int32 algorithm = pitch_algorithm_.load(std::memory_order_relaxed);
    state->write(&algorithm, sizeof(algorithm), nullptr);
    int32 settings_tag = kPitchSettingsTag;
    state->write(&settings_tag, sizeof(settings_tag), nullptr);
    for (auto& setting : master_pitch_settings_) {
      float value = setting.load(std::memory_order_relaxed);
      if (state->write(&value, sizeof(value), nullptr) != kResultOk) return kResultFalse;
    }
    // The two presets are both kept: this is the one that is not active, with its baseline, and
    // which of A (0) and B (1) is active. The active one is the patch above.
    std::vector<uint8_t> other_bytes, other_baseline_bytes;
    int32 active = 0;
    {
      std::lock_guard<std::mutex> lock(load_mutex_);
      if (alternate_) other_bytes = zaagbaker::fxp::encode(*alternate_, alternate_index_);
      if (alternate_baseline_) other_baseline_bytes = zaagbaker::fxp::encode(*alternate_baseline_, 0);
      active = ab_active_;
    }
    int32 ab_tag = kABTag;
    state->write(&ab_tag, sizeof(ab_tag), nullptr);
    state->write(&active, sizeof(active), nullptr);
    for (const auto* block : {&other_bytes, &other_baseline_bytes}) {
      int32 n = static_cast<int32>(block->size());
      state->write(&n, sizeof(n), nullptr);
      if (n && state->write(const_cast<uint8_t*>(block->data()), n, nullptr) != kResultOk) return kResultFalse;
    }
    int32 glide_tag = kKeyGlideTag;
    float glide = key_glide_ms_.load(std::memory_order_relaxed);
    if (state->write(&glide_tag, sizeof(glide_tag), nullptr) != kResultOk ||
        state->write(&glide, sizeof(glide), nullptr) != kResultOk) return kResultFalse;
    // The legato switch, last. States without it load with legato off.
    int32 legato_tag = kKeyLegatoTag;
    int32 legato = key_legato_.load(std::memory_order_relaxed) ? 1 : 0;
    if (state->write(&legato_tag, sizeof(legato_tag), nullptr) != kResultOk ||
        state->write(&legato, sizeof(legato), nullptr) != kResultOk) return kResultFalse;
    return kResultOk;
  }

  tresult PLUGIN_API setState(IBStream* state) override {
    if (!state) return kInvalidArgument;
    int32 magic = 0, preset = 0, count = 0;
    float master = 0.0f, tempo = 120.0f;
    int32 read = 0;
    if (state->read(&magic, sizeof(magic), &read) != kResultOk || read != sizeof(magic)) return kResultFalse;
#ifdef ZAAGBAKER_EFFECTS
    if (magic != kStateMagic && magic != kStateMagicGzB && magic != kStateMagicGzA && magic != kStateMagicGz9 && magic != kStateMagicGz8 &&
        magic != kStateMagicGz7 && magic != kStateMagicGz6 && magic != kStateMagicGz5) return kResultFalse;
#else
    // Older instrument states omit settings that depended on the removed bank.
    if (magic != kStateMagic && magic != kStateMagicGzB && magic != kStateMagicGzA) return kResultFalse;
#endif
    if (state->read(&preset, sizeof(preset), &read) != kResultOk) return kResultFalse;
    if (state->read(&master, sizeof(master), &read) != kResultOk) return kResultFalse;
    if (state->read(&tempo, sizeof(tempo), &read) != kResultOk) return kResultFalse;
    if (state->read(&count, sizeof(count), &read) != kResultOk || count < 0) return kResultFalse;
    preset = std::clamp<int32>(preset, 0, kFactoryCount - 1);
    auto patch = std::make_unique<Patch>();
    if (count > 1 << 16) return kResultFalse;
    std::vector<uint8_t> bytes(static_cast<std::size_t>(count));
    if (state->read(bytes.data(), count, &read) != kResultOk || read != count) return kResultFalse;
    *patch = zaagbaker::legacy::factory_patch(0);
    const int version = magic == kStateMagic ? 11 : (magic == kStateMagicGzB || magic == kStateMagicGzA) ? 10 : magic == kStateMagicGz9 ? 9 : magic == kStateMagicGz8 ? 8
                        : magic == kStateMagicGz7 ? 7 : magic == kStateMagicGz6 ? 6 : 5;
    if (!zaagbaker::ui::read_patch(*patch, bytes.data(), bytes.size(), version)) return kResultFalse;
    if (magic == kStateMagic || magic == kStateMagicGzB || magic == kStateMagicGzA) {
      char patch_name[128] = {};
      if (state->read(patch_name, sizeof(patch_name), &read) != kResultOk || read != sizeof(patch_name))
        return kResultFalse;
      patch_name[sizeof(patch_name) - 1] = 0;
      patch->name = zaagbaker::fxp::detail::stable_name(patch_name);
      if (magic == kStateMagic || magic == kStateMagicGzB) {
        char author[129] = {};
        if (state->read(author, sizeof(author), &read) != kResultOk || read != sizeof(author)) return kResultFalse;
        author[sizeof(author) - 1] = 0;
        patch->author = zaagbaker::fxp::detail::stable_name(author);
      }
    }
    auto baseline = std::make_unique<Patch>(*patch);  // old states have no separate snapshot
    if (magic == kStateMagic) {
      int32 length = 0;
      if (state->read(&length, sizeof(length), &read) != kResultOk || read != sizeof(length) || length < 0 || length > (1 << 20))
        return kResultFalse;
      if (length) {
        std::vector<uint8_t> saved(static_cast<std::size_t>(length));
        char name[128] = {};
        if (state->read(saved.data(), length, &read) != kResultOk || read != length ||
            state->read(name, sizeof(name), &read) != kResultOk || read != sizeof(name)) return kResultFalse;
        const auto decoded = zaagbaker::fxp::decode(saved);
        if (!decoded) return kResultFalse;
        *baseline = decoded->patch;
        name[sizeof(name) - 1] = 0;
        baseline->name = zaagbaker::fxp::detail::stable_name(name);
      } else baseline.reset();
    }

    // The master pitch tail. States that end at the patch (the earlier formats) load at 0.
    float pitch_st = 0.0f;
    int32 pitch_tag = 0;
    if (!(state->read(&pitch_tag, sizeof(pitch_tag), &read) == kResultOk && read == sizeof(pitch_tag) &&
          pitch_tag == kMasterPitchTag && state->read(&pitch_st, sizeof(pitch_st), &read) == kResultOk)) {
      pitch_st = 0.0f;
    }
    if (!std::isfinite(pitch_st)) pitch_st = 0.0f;
    pitch_st = std::clamp(pitch_st, static_cast<float>(-kMasterPitchRange), static_cast<float>(kMasterPitchRange));
    master_pitch_st_.store(pitch_st, std::memory_order_relaxed);
    setParamNormalized(kMasterPitchId, (pitch_st + kMasterPitchRange) / (2.0 * kMasterPitchRange));
    int32 mapped = 1;
    if (state->read(&mapped, sizeof(mapped), &read) != kResultOk || read != sizeof(mapped)) mapped = 1;
    key_pitch_enabled_.store(mapped != 0, std::memory_order_relaxed);
    live_.key_mapped_pitch.store(mapped != 0, std::memory_order_relaxed);
    setParamNormalized(zaagbaker::ui::kParamKeyMappedPitch, mapped != 0 ? 1.0 : 0.0);
    int32 algorithm = 0;
    if (state->read(&algorithm, sizeof(algorithm), &read) != kResultOk || read != sizeof(algorithm)) algorithm = 0;
    algorithm = std::clamp<int32>(algorithm, 0, 2);
    pitch_algorithm_.store(algorithm, std::memory_order_relaxed);
    live_.pitch_algorithm.store(algorithm, std::memory_order_relaxed);
    setParamNormalized(zaagbaker::ui::kParamPitchAlgorithm, algorithm / 2.0);
    setParamNormalized(zaagbaker::ui::kParamPitchAlgorithmLegacy, algorithm == 1 ? 1.0 : 0.0);
    float settings[zaagbaker::ui::kMasterPitchSettings] = {40, 1, 0, 0};
    int32 settings_tag = 0;
    if (state->read(&settings_tag, sizeof(settings_tag), &read) == kResultOk && read == sizeof(settings_tag) &&
        settings_tag == kPitchSettingsTag) {
      bool complete = true;
      for (float& value : settings) {
        if (state->read(&value, sizeof(value), &read) != kResultOk || read != sizeof(value)) { complete = false; break; }
      }
      if (!complete) std::copy(std::begin(zaagbaker::ui::kMasterSettingDefaults),
                               std::end(zaagbaker::ui::kMasterSettingDefaults), settings);
    }
    // The other preset (A or B) and which of the two is active. A state without it holds A only.
    std::unique_ptr<Patch> other, other_baseline;
    int other_index = preset;
    int32 active_saved = 0;
    const bool has_ab = [&] {
      int32 ab_tag = 0;
      if (state->read(&ab_tag, sizeof(ab_tag), &read) != kResultOk || read != sizeof(ab_tag) || ab_tag != kABTag)
        return false;
      if (state->read(&active_saved, sizeof(active_saved), &read) != kResultOk || read != sizeof(active_saved))
        return false;
      auto read_block = [&](std::vector<uint8_t>& out) {
        int32 n = 0;
        if (state->read(&n, sizeof(n), &read) != kResultOk || read != sizeof(n) || n < 0 || n > (1 << 20))
          return false;
        out.resize(static_cast<std::size_t>(n));
        return n == 0 || (state->read(out.data(), n, &read) == kResultOk && read == n);
      };
      std::vector<uint8_t> other_bytes, other_baseline_bytes;
      if (!read_block(other_bytes) || !read_block(other_baseline_bytes)) return false;
      if (const auto decoded = zaagbaker::fxp::decode(other_bytes)) {
        other = std::make_unique<Patch>(decoded->patch);
        other_index = decoded->base;
      }
      if (const auto decoded = zaagbaker::fxp::decode(other_baseline_bytes))
        other_baseline = std::make_unique<Patch>(decoded->patch);
      return static_cast<bool>(other);
    }();
    const int active_now = has_ab ? std::clamp(static_cast<int>(active_saved), 0, 1) : 0;

    // States without the glide tail load with no glide.
    float glide = 0.0f;
    int32 glide_tag = 0;
    if (!(state->read(&glide_tag, sizeof(glide_tag), &read) == kResultOk && read == sizeof(glide_tag) &&
          glide_tag == kKeyGlideTag && state->read(&glide, sizeof(glide), &read) == kResultOk &&
          read == sizeof(glide) && std::isfinite(glide))) {
      glide = 0.0f;
    }
    glide = std::clamp(glide, 0.0f, static_cast<float>(zaagbaker::ui::kMaxKeyGlideMs));
    key_glide_ms_.store(glide, std::memory_order_relaxed);
    live_.key_glide_norm.store(static_cast<float>(glide / zaagbaker::ui::kMaxKeyGlideMs), std::memory_order_relaxed);
    setParamNormalized(zaagbaker::ui::kParamKeyGlide, glide / zaagbaker::ui::kMaxKeyGlideMs);

    // The legato switch: a state without it (or without the tag) has it off.
    int32 legato = 0, legato_tag = 0;
    if (!(state->read(&legato_tag, sizeof(legato_tag), &read) == kResultOk && read == sizeof(legato_tag) &&
          legato_tag == kKeyLegatoTag && state->read(&legato, sizeof(legato), &read) == kResultOk && read == sizeof(legato))) {
      legato = 0;
    }
    key_legato_.store(legato != 0, std::memory_order_relaxed);
    live_.key_legato.store(legato != 0, std::memory_order_relaxed);
    setParamNormalized(zaagbaker::ui::kParamKeyLegato, legato != 0 ? 1.0 : 0.0);

    static constexpr float lo[] = {10, 0, 0, -12}, hi[] = {40, 1, 20000, 12};
    for (int i = 0; i < zaagbaker::ui::kMasterPitchSettings; ++i) {
      if (!std::isfinite(settings[i])) settings[i] = zaagbaker::ui::kMasterSettingDefaults[i];
      settings[i] = std::clamp(settings[i], lo[i], hi[i]);
      master_pitch_settings_[i].store(settings[i], std::memory_order_relaxed);
      live_.pitch_settings[i].store(settings[i], std::memory_order_relaxed);
      setParamNormalized(zaagbaker::ui::kMasterSettingIds[i], (settings[i] - lo[i]) / (hi[i] - lo[i]));
    }

    fallback_bpm_ = tempo;
    master_db_ = master;
    live_.master_norm.store(static_cast<float>((master + 24.0) / 30.0), std::memory_order_relaxed);
    // Keep the host's parameter values in line with the restored state.
    setParamNormalized(kPresetId, kFactoryCount > 1 ? preset / static_cast<double>(kFactoryCount - 1) : 0.0);
    setParamNormalized(kMasterId, (master + 24.0) / 30.0);
    for (int i = 0; i < zaagbaker::ui::kHostBindings; ++i) {
      const auto& b = zaagbaker::ui::kHostBinding[i];
      if (const auto* m = zaagbaker::ui::first_of(patch->rack, b.type))
        setParamNormalized(static_cast<ParamID>(b.id), zaagbaker::ui::host_normalise(i, m->p[b.index]));
    }

    const int saved_pitch_modules = zaagbaker::ui::count_of(patch->rack, zaagbaker::ui::ModuleType::PitchShift);
    // A state without the other preset gives B a copy of the active one, as a new instance does.
    if (!has_ab) {
      other = std::make_unique<Patch>(*patch);
      other_index = preset;
      if (baseline) other_baseline = std::make_unique<Patch>(*baseline);
    }
    samples_.load(*patch);  // ready before the audio side takes the patch
    // Tell the editor: the blob replaces its copy of the patch.
    {
      std::lock_guard<std::mutex> lock(live_.blob.mu);
      live_.blob.preset = *patch;
      live_.blob.has_baseline = baseline != nullptr;
      if (baseline) live_.blob.baseline = *baseline;
    }
    // The audio side takes the patch at its next block.
    {
      std::lock_guard<std::mutex> lock(load_mutex_);
      loaded_ = std::move(patch);
      baseline_ = std::move(baseline);
      alternate_ = std::move(other);
      alternate_baseline_ = std::move(other_baseline);
      alternate_index_ = other_index;
      ab_active_ = active_now;
      live_.ab_active.store(active_now, std::memory_order_relaxed);
      loaded_preset_ = preset;
      load_pending_ = true;
      preset_index_ = preset;
    }
    live_.preset_index.store(preset, std::memory_order_relaxed);
    live_.blob.generation.fetch_add(1, std::memory_order_release);
    const int old_count = rack_pitch_modules_.exchange(saved_pitch_modules, std::memory_order_relaxed);
    if (old_count != saved_pitch_modules && component_handler_) component_handler_->restartComponent(kLatencyChanged);
    return kResultOk;
  }

  // Rack pitch modules retain their latency when bypassed. The instrument also has master pitch.
  uint32 PLUGIN_API getLatencySamples() override {
    const uint32 unit = static_cast<uint32>(unit_latency_.load(std::memory_order_relaxed));
    const uint32 rack = static_cast<uint32>(rack_unit_latency_.load(std::memory_order_relaxed)) *
                        static_cast<uint32>(rack_pitch_modules_.load(std::memory_order_relaxed));
#ifdef ZAAGBAKER_EFFECTS
    return rack;
#else
    return rack + unit;
#endif
  }

  tresult PLUGIN_API process(ProcessData& data) override {
    if (data.numSamples <= 0) return kResultOk;
    if (data.symbolicSampleSize != kSample32) return kResultFalse;

    // A loaded state first: an edit made after loading it must land on top of it.
    take_loaded_state();
    // Edits from the editor. They come before the parameter changes, so an edit sent for the
    // old preset lands before a preset change in the same block.
    edits_.drain([this](const zaagbaker::ui::Edit& e) { apply_edit_live(e); });
    // A/B: after the edits the editor sent before the switch, so they land on the preset they were made on.
    take_ab_request();
    take_ab_clone();

    // Pitch bend arrives as parameter changes (the host's MIDI mapping): keep every point, with
    // its sample offset, so a bend glides as it was played rather than stepping once a block.
    struct BendPoint { int offset; double value; };
    BendPoint bend_points[256];
    int bend_count = 0;
    bool preset_changed = false;
    if (data.inputParameterChanges) {
      for (int32 i = 0; i < data.inputParameterChanges->getParameterCount(); ++i) {
        auto* queue = data.inputParameterChanges->getParameterData(i);
        if (!queue) continue;
        int32 offset = 0;
        ParamValue value = 0.0;
        if (queue->getPoint(queue->getPointCount() - 1, offset, value) != kResultOk) continue;
        const ParamID id = queue->getParameterId();
        if (id == kPitchBendId) {
#ifndef ZAAGBAKER_EFFECTS
          for (int32 p = 0; p < queue->getPointCount() && bend_count < 256; ++p) {
            int32 at = 0;
            ParamValue bend = 0.5;
            if (queue->getPoint(p, at, bend) != kResultOk) continue;
            bend_points[bend_count++] = {std::clamp(at, 0, data.numSamples - 1),
                                         std::clamp(static_cast<double>(bend), 0.0, 1.0)};
          }
#endif
        } else if (apply_host_value(id, value)) {
          // done
        } else if (id == kPresetId) {
          select_preset(static_cast<int>(std::round(value * (kFactoryCount - 1))));
          preset_changed = true;
        } else if (queue->getParameterId() == kMasterId) {
          master_db_ = static_cast<float>(-24.0 + value * 30.0);
          live_.master_norm.store(static_cast<float>(value), std::memory_order_relaxed);
        } else if (queue->getParameterId() == kTempoId) {
          fallback_bpm_ = 40.0 + value * 260.0;
        } else if (id == kMasterPitchId) {
          master_pitch_st_.store(static_cast<float>(-kMasterPitchRange + value * 2.0 * kMasterPitchRange),
                                 std::memory_order_relaxed);
        } else if (id == zaagbaker::ui::kParamKeyMappedPitch) {
          key_pitch_enabled_.store(value >= 0.5, std::memory_order_relaxed);
        } else if (id == zaagbaker::ui::kParamKeyGlide) {
          key_glide_ms_.store(static_cast<float>(std::clamp(value, 0.0, 1.0) * zaagbaker::ui::kMaxKeyGlideMs),
                              std::memory_order_relaxed);
        } else if (id == zaagbaker::ui::kParamKeyLegato) {
          key_legato_.store(value >= 0.5, std::memory_order_relaxed);
          live_.key_legato.store(value >= 0.5, std::memory_order_relaxed);
        } else if (id == zaagbaker::ui::kParamEnvelopeOverrideOn) {
          live_.envelope_override_on.store(value >= 0.5, std::memory_order_relaxed);
        } else if (id == zaagbaker::ui::kParamEnvelopeOverrideRestart) {
          live_.envelope_override_restart.store(value >= 0.5, std::memory_order_relaxed);
        } else if (id == zaagbaker::ui::kParamEnvelopeOverride) {
          live_.envelope_override_beats.store(
              static_cast<float>(std::clamp(value, 0.0, 1.0) * zaagbaker::ui::kEnvelopeOverrideBeats),
              std::memory_order_relaxed);
        } else if (id == zaagbaker::ui::kParamPitchAlgorithm) {
          pitch_algorithm_.store(std::clamp(static_cast<int>(std::round(value * 2.0)), 0, 2), std::memory_order_relaxed);
        } else if (id == zaagbaker::ui::kParamPitchAlgorithmLegacy) {
          pitch_algorithm_.store(value >= 0.5 ? 1 : 0, std::memory_order_relaxed);
        } else if (id >= zaagbaker::ui::kParamMasterGrain && id <= zaagbaker::ui::kParamMasterFormants) {
          static constexpr float lo[] = {10, 0, 0, -12}, hi[] = {40, 1, 20000, 12};
          const int setting = static_cast<int>(id - zaagbaker::ui::kParamMasterGrain);
          const float plain = lo[setting] + static_cast<float>(std::clamp(value, 0.0, 1.0)) * (hi[setting] - lo[setting]);
          master_pitch_settings_[setting].store(plain, std::memory_order_relaxed);
          live_.pitch_settings[setting].store(plain, std::memory_order_relaxed);
        }
      }
    }
    // A preview plays with key tracking off, as the library's previews are made.
    take_preview_request();
    key_pitch_.enable(key_pitch_enabled_.load(std::memory_order_relaxed) && preview_pos_ < 0);
    chain_.set_master_pitch_algorithm(pitch_algorithm_.load(std::memory_order_relaxed));
    chain_.set_master_pitch_settings(master_pitch_settings_[0].load(std::memory_order_relaxed),
                                     master_pitch_settings_[1].load(std::memory_order_relaxed) >= 0.5f,
                                     master_pitch_settings_[2].load(std::memory_order_relaxed),
                                     master_pitch_settings_[3].load(std::memory_order_relaxed));
    live_.pitch_algorithm.store(pitch_algorithm_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    live_.key_mapped_pitch.store(key_pitch_enabled_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    live_.key_legato.store(key_legato_.load(std::memory_order_relaxed), std::memory_order_relaxed);
    live_.key_glide_norm.store(
        static_cast<float>(key_glide_ms_.load(std::memory_order_relaxed) / zaagbaker::ui::kMaxKeyGlideMs),
        std::memory_order_relaxed);
    override_active_ = live_.envelope_override_on.load(std::memory_order_relaxed);
    override_beat_ = live_.envelope_override_beats.load(std::memory_order_relaxed);
    // A smooth move of the fader across a beat line restarts the oscillators, if that is switched on.
    // A jump across one is not a beat being reached, so it does not.
    override_restart_on_ = live_.envelope_override_restart.load(std::memory_order_relaxed);
    const bool crossed = override_active_ && override_was_ &&
                         std::floor(override_prev_beat_) != std::floor(override_beat_);
    override_restart_ = crossed && override_restart_on_ &&
                        std::fabs(override_beat_ - override_prev_beat_) <= kOverrideSmoothBeats;
    override_was_ = override_active_;
    override_prev_beat_ = override_beat_;
    live_.master_pitch_norm.store(
        static_cast<float>((master_pitch_st_.load(std::memory_order_relaxed) + kMasterPitchRange) / (2.0 * kMasterPitchRange)),
        std::memory_order_relaxed);

    // A preset change (or a change of the path) sets the host controls to that patch's values.
    // Tell the host, so its parameter list and automation show the new values.
    if (preset_changed || publish_wanted_) publish_host_values(data);
    publish_wanted_ = false;

    const double sr = data.processContext && data.processContext->sampleRate > 0
                          ? data.processContext->sampleRate
                          : 48000.0;
    if (sr != sample_rate_) {
      sample_rate_ = sr;
      chain_.set_rate(sr);
      // About 1 ms: quick enough for a played bend, smooth enough for block-rate automation.
      pitch_bend_smooth_ = 1.0 - std::exp(-1.0 / (0.001 * sr));
      const int new_unit = chain_.master_latency();
      const int new_rack_unit = zaagbaker::rack::MasterPitch::latency_for(sr, 100.0);
      const bool changed_unit = unit_latency_.exchange(new_unit, std::memory_order_relaxed) != new_unit;
      const bool changed_rack_unit = rack_unit_latency_.exchange(new_rack_unit, std::memory_order_relaxed) != new_rack_unit;
      if (changed_unit || (changed_rack_unit && rack_pitch_modules_.load(std::memory_order_relaxed) > 0))
        live_.latency_generation.fetch_add(1, std::memory_order_release);
      size_direct_delay();  // like the chain's, resized only when the rate changes
      select_preset(preset_index_);  // refresh filter coefficients
    }
    bpm_ = fallback_bpm_;
    if (data.processContext && (data.processContext->state & ProcessContext::kTempoValid) &&
        data.processContext->tempo > 1.0) {
      bpm_ = data.processContext->tempo;
      live_.host_bpm.store(static_cast<float>(bpm_), std::memory_order_relaxed);
    } else {
      live_.host_bpm.store(0.0f, std::memory_order_relaxed);
    }
    const double song_bpm = bpm_;  // what the baked samples are made for
    // A preview runs at its own tempo, whatever the host says.
    if (preview_pos_ >= 0) bpm_ = preview_bpm_;

    // Note-triggered modulation must run while auditioning with a stopped transport too.
    // The effects build has no notes, so its modulation follows the transport instead.
    env_clock_running_ = true;
    if (data.processContext) {
      const auto& pc = *data.processContext;
      env_clock_running_ = !zaagbaker::kEffectsBuild || (pc.state & ProcessContext::kPlaying) != 0;
      // The clock counts beats since the last note-on. With a playing host it follows the host's
      // position relative to that note, and only a jump (seek, loop) resynchronises it.
      if ((pc.state & ProcessContext::kPlaying) && env_ppq_valid_ && (pc.state & ProcessContext::kProjectTimeMusicValid)) {
        const double since_note = pc.projectTimeMusic - env_ppq_at_note_;
        if (std::fabs(since_note - env_clock_) > 0.01) {
          env_clock_ = since_note;
          for (double& t : env_start_) t = since_note;
        }
      }
    }

    const bool was_host_ppq_valid = host_ppq_valid_;
    host_ppq_valid_ = data.processContext && (data.processContext->state & ProcessContext::kPlaying) &&
                      (data.processContext->state & ProcessContext::kProjectTimeMusicValid) && preview_pos_ < 0;
    host_ppq_ = host_ppq_valid_ ? data.processContext->projectTimeMusic : 0.0;
    if (was_host_ppq_valid && !host_ppq_valid_) {
      note_beat_clock_.reset();
      since_beat_ = kNoBeat;
    }
    // The samplers' beats: only while the transport plays and says where it is.
    double beat_length = 1.0, beat_origin = 0.0;
    if (data.processContext) {
      const auto& pc = *data.processContext;
      if ((pc.state & ProcessContext::kTimeSigValid) && pc.timeSigDenominator > 0)
        beat_length = 4.0 / pc.timeSigDenominator;
      if (pc.state & ProcessContext::kBarPositionValid) beat_origin = pc.barPositionMusic;
    }
    beat_clock_.begin_block(host_ppq_valid_, host_ppq_, bpm_ / (60.0 * sr), beat_length, beat_origin);
    // Note and pitch bend events are applied at their sample offsets (the block is split at each
    // event), not at the start of the block.
    struct Ev {
      enum Kind : std::uint8_t { Note, Bend } kind;
      int offset;
      bool on;
      int pitch;
      float vel;
      float tuning;  // note-on tuning, in cents
      float bend;    // normalized pitch bend, 0.5 at the centre
    };
    Ev evs[256];
    int ev_count = 0, ev_next = 0;
    if (data.inputEvents) {
      for (int32 i = 0; i < data.inputEvents->getEventCount() && ev_count < 256; ++i) {
        Event event{};
        if (data.inputEvents->getEvent(i, event) != kResultOk) continue;
        if (event.type == Event::kNoteOnEvent) {
          if (event.noteOn.pitch >= 0 && event.noteOn.pitch <= 127 && event.noteOn.velocity > 0) {
            int armed = -1;
            live_.ideal_note_capture.compare_exchange_strong(armed, event.noteOn.pitch, std::memory_order_relaxed);
          }
          evs[ev_count++] = {Ev::Note, event.sampleOffset, true, event.noteOn.pitch,
                             event.noteOn.velocity, event.noteOn.tuning, 0.0f};
        } else if (event.type == Event::kNoteOffEvent)
          evs[ev_count++] = {Ev::Note, event.sampleOffset, false, event.noteOff.pitch, 0.0f, 0.0f, 0.0f};
      }
    }
    // The editor's piano: its notes start the block, after the host's events at the same offset.
    notes_.drain([&](const zaagbaker::ui::NoteEvent& n) {
      if (ev_count < 256) evs[ev_count++] = {Ev::Note, 0, n.on, n.pitch, n.velocity, 0.0f, 0.0f};
    });
    // A preview: 3 beats held, two eighth notes, 4 beats held, at its tempo (the library's preview
    // sequence). A preview that is replaced is let go first.
    if (cut_note_ >= 0 && ev_count < 256) {
      evs[ev_count++] = {Ev::Note, 0, false, cut_note_, 0.0f, 0.0f, 0.0f};
      cut_note_ = -1;
    }
    if (preview_pos_ >= 0) {
      const double beat = sr * 60.0 / preview_bpm_;
      struct PreviewStep {
        double beats;
        bool on;
      };
      static constexpr PreviewStep kSteps[] = {{0, true}, {3, false}, {3, true}, {3.5, false},
                                               {3.5, true}, {4, false}, {4, true}, {8, false}};
      for (const PreviewStep& step : kSteps) {
        const double at = step.beats * beat - preview_pos_;
        if (at < 0 || at >= data.numSamples || ev_count >= 256) continue;
        evs[ev_count++] = {Ev::Note, static_cast<int>(at), step.on, preview_note_, 0.9f, 0.0f, 0.0f};
      }
      preview_pos_ += data.numSamples;
      if (preview_pos_ > 8.0 * beat) preview_pos_ = -1;
    }
    for (int i = 0; i < bend_count && ev_count < 256; ++i)
      evs[ev_count++] = {Ev::Bend, bend_points[i].offset, false, 0, 0.0f, 0.0f,
                         static_cast<float>(bend_points[i].value)};
    std::stable_sort(evs, evs + ev_count, [](const Ev& a, const Ev& b) { return a.offset < b.offset; });

    if (data.numOutputs == 0 || data.outputs[0].numChannels < 1) return kResultOk;
    float* left = data.outputs[0].channelBuffers32[0];
    float* right = data.outputs[0].numChannels > 1 ? data.outputs[0].channelBuffers32[1] : left;
    if (!left) return kResultOk;

    const Patch& preset = *current_;
    const double master = db_to_lin(master_db_);

#ifdef ZAAGBAKER_EFFECTS
    // The effects build: the stereo input, through the envelopes and the signal path, to the
    // output. There are no notes, voices or oscillators, and no master pitch.
    const float* in_left = nullptr;
    const float* in_right = nullptr;
    if (data.numInputs > 0 && data.inputs[0].numChannels > 0) {
      in_left = data.inputs[0].channelBuffers32[0];
      in_right = data.inputs[0].numChannels > 1 ? data.inputs[0].channelBuffers32[1] : in_left;
    }
    for (int32 s = 0; s < data.numSamples; ++s) {
      if (beat_clock_.next()) macro_beat_start_ = env_clock_;
      mod_age_ += 1.0;
      macro_preview_clock_ += bpm_ / (60.0 * sr);
      if (env_clock_running_) env_clock_ += bpm_ / (60.0 * sr);
      if (chain_.take_control_request()) control_counter_ = 0;
      if (control_counter_-- <= 0) {
        control_counter_ = kControlPeriod - 1;
        update_modulation(preset, sr);
      }
      const double il = in_left ? in_left[s] : 0.0;
      const double ir = in_right ? in_right[s] : 0.0;
      double xl = 0.0, xr = 0.0;
      chain_.process_stereo(il, ir, xl, xr);
      left[s] = static_cast<float>(xl * master);
      right[s] = static_cast<float>(xr * master);
      live_.output_tap.push(0.5f * (left[s] + right[s]));
    }
    return kResultOk;
#else
    // The preset's outputDb is the oscillator output gain; it scales the oscillator mix before
    // the EQ and waveshaper. After the final clipper the signal is only multiplied by the tail
    // gate's gain and written out: there is no master stage and no headroom. The Master control
    // here is a plain trim; at 0 dB the output level is the clipper's.
    // Target: 0.3 * 10^(clamp(outputDb, -12, 18) / 20), followed per sample by a one-pole with
    // coefficient 1 - exp(-1 / (0.005 sr)).
    const double osc_gain_target = 0.3 * db_to_lin(std::clamp(static_cast<double>(preset.output_db), -12.0, 18.0));
    smooth_k_ = 1.0 - std::exp(-1.0 / (0.005 * sr));
    if (osc_gain_s_ < 0.0) osc_gain_s_ = osc_gain_target;
    find_level_links(preset);
    take_samples(preset);
    const zaagbaker::ui::BakeBlock bake_keys = take_bake(preset, sr, song_bpm, data.processMode == kOffline);
    const std::size_t direct_latency = std::min(
        static_cast<std::size_t>(getLatencySamples()), direct_delay_[0].size() - 1);
    const std::size_t rack_latency =
        direct_latency - std::min(direct_latency, static_cast<std::size_t>(chain_.master_latency()));

    for (int32 s = 0; s < data.numSamples; ++s) {
      const int setup = live_.freeze_setup.load(std::memory_order_relaxed);
      if (setup != freeze_setup_mode_) {
        if (freeze_setup_mode_ == 2 && freeze_audition_mode_ != zaagbaker::ui::kFreezeAuditionOff) note_off(freeze_audition_note_);
        freeze_setup_mode_ = setup;
        freeze_held_note_ = -1;
        freeze_press_order_.fill(0);
        freeze_frozen_audition_ = false;
        live_.freeze_preview_held.store(false, std::memory_order_relaxed);
        freeze_audition_beats_ = 0;
        freeze_audition_mode_ = -1;
        if (setup == 2) {
          freeze_audition_note_ = preset.ideal_note >= 0 ? preset.ideal_note : 53;
        }
        control_counter_ = 0;
      }
      if (setup == 2) {
        const int mode =
            std::clamp(live_.freeze_audition_mode.load(std::memory_order_relaxed), 0, zaagbaker::ui::kFreezeAuditionModes - 1);
        if (mode != freeze_audition_mode_) {
          if (freeze_audition_mode_ >= 0 && freeze_audition_mode_ != zaagbaker::ui::kFreezeAuditionOff)
            note_off(freeze_audition_note_);
          freeze_audition_mode_ = mode;
          freeze_frozen_audition_ = mode == zaagbaker::ui::kFreezeAuditionFrozen;
          freeze_audition_beats_ = 0;
          freeze_held_note_ = -1;
          live_.freeze_preview_held.store(false, std::memory_order_relaxed);
          if (mode != zaagbaker::ui::kFreezeAuditionOff) note_on(freeze_audition_note_, 0.8f, s);
          control_counter_ = 0;
        }
        if (mode != zaagbaker::ui::kFreezeAuditionOff) {
          const double previous = freeze_audition_beats_;
          freeze_audition_beats_ += bpm_ / (60.0 * sr);
          if (mode == zaagbaker::ui::kFreezeAuditionEachBeat && std::floor(freeze_audition_beats_) > std::floor(previous)) {
            note_off(freeze_audition_note_);
            note_on(freeze_audition_note_, 0.8f, s);
          }
        }
      }
      if (setup == 0 && freeze_held_note_ >= 0 && zaagbaker::ui::freeze_index(preset, freeze_held_note_) < 0) {
        freeze_press_order_[freeze_held_note_] = 0;
        select_held_freezer(preset);
      }
      // In the wizard, the held key follows the duty cycle slider, and its capture with it. The
      // frozen audition follows it too, so the duty cycle is heard before any key is assigned.
      if (setup == 2 && (freeze_held_note_ >= 0 || freeze_frozen_audition_)) {
        freeze_active_beat_ = live_.freeze_slider_beat.load(std::memory_order_relaxed);
        if (freeze_held_note_ >= 0)
          live_.freeze_capture.store(zaagbaker::ui::pack_freeze_capture(freeze_held_note_, freeze_active_beat_),
                                     std::memory_order_release);
      }
      while (ev_next < ev_count && evs[ev_next].offset <= s) {
        const Ev& e = evs[ev_next++];
        if (e.kind == Ev::Bend) {
          // Normalized to the bend parameter's range: 0.5 at the centre, 1 at +2 semitones.
          pitch_bend_target_ = 2.0 * e.bend - 1.0;
          continue;
        }
        if (e.pitch >= 0 && e.pitch <= 127 && !e.on && freeze_setup_consumed_[e.pitch]) {
          freeze_setup_consumed_[e.pitch] = false;
          if (freeze_held_note_ == e.pitch) {
            freeze_held_note_ = -1;
            live_.freeze_preview_held.store(false, std::memory_order_relaxed);
            control_counter_ = 0;
          }
          live_.key_down[e.pitch].store(false, std::memory_order_relaxed);
          continue;
        }
        if (e.pitch >= 0 && e.pitch <= 127 && !e.on && freeze_runtime_consumed_[e.pitch]) {
          freeze_runtime_consumed_[e.pitch] = false;
          freeze_press_order_[e.pitch] = 0;
          if (setup == 0 && freeze_held_note_ == e.pitch) select_held_freezer(preset);
          live_.key_down[e.pitch].store(false, std::memory_order_relaxed);
          control_counter_ = 0;
          continue;
        }
        if (setup == 2 && e.on && e.pitch >= 0 && e.pitch <= 127) {
          freeze_setup_consumed_[e.pitch] = true;
          live_.key_down[e.pitch].store(true, std::memory_order_relaxed);
          if (freeze_audition_mode_ == zaagbaker::ui::kFreezeAuditionOff || !zaagbaker::ui::freeze_can_assign(preset, e.pitch)) {
            live_.freeze_rejected_note.store(e.pitch, std::memory_order_relaxed);
          } else {
            freeze_held_note_ = e.pitch;
            freeze_active_beat_ = live_.freeze_slider_beat.load(std::memory_order_relaxed);
            live_.freeze_capture.store(zaagbaker::ui::pack_freeze_capture(e.pitch, freeze_active_beat_), std::memory_order_release);
            live_.freeze_rejected_note.store(-1, std::memory_order_relaxed);
            live_.freeze_preview_held.store(true, std::memory_order_relaxed);
          }
          control_counter_ = 0;
          continue;
        }
        const zaagbaker::ui::FreezeKey* freezer =
            setup == 0 && e.on && e.pitch >= 0 && e.pitch <= 127 ? zaagbaker::ui::freeze_of(preset, e.pitch) : nullptr;
        if (freezer && zaagbaker::ui::freeze_note_assignable(preset, e.pitch)) {
          freeze_runtime_consumed_[e.pitch] = true;
          freeze_press_order_[e.pitch] = ++freeze_press_serial_;
          freeze_held_note_ = e.pitch;
          freeze_active_beat_ = freezer->beat;
          live_.key_down[e.pitch].store(e.on, std::memory_order_relaxed);
          control_counter_ = 0;
          continue;
        }
        if (e.pitch >= 0 && e.pitch <= 127 && !e.on && bake_consumed_[e.pitch]) {
          bake_consumed_[e.pitch] = false;
          if (bake_key_ == e.pitch) bake_player_.stop();
          live_.key_down[e.pitch].store(false, std::memory_order_relaxed);
          continue;
        }
        if (e.on && e.pitch >= 0 && e.pitch <= 127 && bake_keys.has(e.pitch)) {
          start_bake_key(e.pitch, e.pitch - bake_keys.anchor + zaagbaker::dsp::kBakeMaxReach);
          continue;
        }
        if (key_pitch_.event(e.pitch, e.on)) {
          live_.key_down[e.pitch].store(e.on, std::memory_order_relaxed);
        } else if (e.on) {
          bake_player_.stop();  // one note at a time
          note_on(e.pitch, e.vel, s, e.tuning);
        } else {
          note_off(e.pitch);
        }
      }
      const bool held = voices_[0].active && voices_[0].gate;
      const bool beat = host_ppq_valid_ ? beat_clock_.next()
                                        : held && note_beat_clock_.next(bpm_ / (60.0 * sr), beat_length);
      if (beat) {
        macro_beat_start_ = env_clock_;
        since_beat_ = 0.0;
        if (voices_[0].active && voices_[0].gate && !override_active_)
          trigger_samplers(preset, voices_[0].velocity, true, sr);
      } else {
        since_beat_ = (host_ppq_valid_ || held) ? since_beat_ + 1.0 : kNoBeat;
      }
      // A restart: the oscillators start over on this sample (and any sampler with a beat trigger).
      if (override_restart_) {
        override_restart_ = false;
        voices_[0].restart_age = 0;
        if (voices_[0].active && voices_[0].gate) trigger_samplers(preset, voices_[0].velocity, true, sr);
      }
      const int mapped_note = key_pitch_.current();
      const double pitch_target = mapped_note >= 0 ? mapped_note - zaagbaker::rack::KeyPitch::center
                                                    : master_pitch_st_.load(std::memory_order_relaxed);
      const double glide_ms = key_glide_ms_.load(std::memory_order_relaxed);
      const double pitch_st = pitch_glide_.next(pitch_target, mapped_note, glide_ms * 0.001 * sr,
                                                key_legato_.load(std::memory_order_relaxed));
      chain_.set_master_pitch(pitch_st);
      // A key-tracked note with no glide is an instant change, not a portamento: snap the
      // pitch shifter too, whose own 20 ms smoothing would otherwise sound like glide.
      if (mapped_note != last_mapped_note_ && glide_ms <= 0.0) chain_.snap_master_pitch(pitch_st);
      last_mapped_note_ = mapped_note;
      live_.effective_pitch_norm.store(static_cast<float>((pitch_st + kMasterPitchRange) / (2.0 * kMasterPitchRange)),
                                       std::memory_order_relaxed);
      mod_age_ += 1.0;
      macro_preview_clock_ += bpm_ / (60.0 * sr);
      if (env_clock_running_) env_clock_ += bpm_ / (60.0 * sr);
      if (chain_.take_control_request()) control_counter_ = 0;
      if (control_counter_-- <= 0) {
        control_counter_ = kControlPeriod - 1;
        update_modulation(preset, sr);
      }
      // One short glide so a stepped host bend still moves smoothly from sample to sample.
      pitch_bend_semis_ += pitch_bend_smooth_ * (pitch_bend_target_ * kPitchBendRange - pitch_bend_semis_);
      double mix = 0.0;
      bool any_active = false;
      for (auto& v : voices_) {
        if (!v.active) continue;
        any_active = true;
        mix += render_voice(v, preset, sr);
      }
      const SamplerOut sampled = render_samplers(preset, sr);
      // A sample outlives its note. The path stays awake until it has come out of the end,
      // past any delay the pitch modules add.
      if (sampled.feeds_path)
        path_hold_ = static_cast<std::size_t>(rack_unit_latency_.load(std::memory_order_relaxed)) *
                     static_cast<std::size_t>(rack_pitch_modules_.load(std::memory_order_relaxed)) + 1;
      else if (path_hold_ > 0)
        --path_hold_;
      if (path_hold_ > 0) {
        any_active = true;
      }
      if (!any_active) {
        // Flush filter and effect state once, so nothing rings after the last note.
        if (!idle_flushed_) {
          chain_.reset();
          idle_flushed_ = true;
        }
      } else {
        idle_flushed_ = false;
      }

      osc_gain_s_ += smooth_k_ * (osc_gain_target - osc_gain_s_);
      double xl = 0.0, xr = 0.0;
      const int played = voice_started_ ? voices_[0].pitch : -1;
      chain_.set_note(played);
      if (played != shown_note_) {
        shown_note_ = played;
        live_.played_note.store(played, std::memory_order_relaxed);
      }
      chain_.process_stereo((mix + sampled.path_left) * osc_gain_s_, (mix + sampled.path_right) * osc_gain_s_, xl, xr);

      double yl = xl * master, yr = xr * master;
      // Baked keys are already through the path: they wait out the rack's delay and join ahead of
      // the master pitch, so it moves them as it moves the live sound.
      const std::size_t size = direct_delay_[0].size();
      double baked_left = 0.0, baked_right = 0.0;
      bake_player_.render(bake_audio_, sr, baked_left, baked_right);
      if (right == left) baked_left = baked_right = 0.5 * (baked_left + baked_right);
      baked_delay_[0][direct_at_] = baked_left;
      baked_delay_[1][direct_at_] = baked_right;
      const std::size_t baked_from = (direct_at_ + size - rack_latency) % size;
      yl += baked_delay_[0][baked_from] * master;
      yr += baked_delay_[1][baked_from] * master;
      chain_.process_master(yl, yr);
      // Samples routed around the path join here, delayed by as much as the path delays.
      direct_delay_[0][direct_at_] = sampled.left;
      direct_delay_[1][direct_at_] = sampled.right;
      const std::size_t from = (direct_at_ + size - direct_latency) % size;
      const double dl = direct_delay_[0][from], dr = direct_delay_[1][from];
      direct_at_ = (direct_at_ + 1) % size;
      if (dl != 0.0 || dr != 0.0) {
        // A mono output takes both channels' average.
        if (right == left) {
          yl += 0.5 * (dl + dr) * master;
          yr = yl;
        } else {
          yl += dl * master;
          yr += dr * master;
        }
      }
      left[s] = static_cast<float>(yl);
      right[s] = static_cast<float>(yr);
      live_.output_tap.push(0.5f * (left[s] + right[s]));
    }
    // A community preset's preview plays on top, never into an offline bounce.
    if (data.processMode != kOffline) live_.audio_preview.mix(left, right, data.numSamples, sr, static_cast<float>(0.8 * master));
    // Where the oscillators' level envelopes are, for the editor's LEVEL knobs.
    for (int o = 0; o < kOscs; ++o) {
      live_.osc_env_gain[o].store(osc_env_gain_[o], std::memory_order_relaxed);
      live_.sample_pos[o].store(players_[o].position(), std::memory_order_relaxed);
    }
    return kResultOk;
#endif
  }

  // The editor. Read-only view of the preset; it follows preset changes on repaint.
  IPlugView* PLUGIN_API createView(FIDString name) override {
    if (name && std::strcmp(name, ViewType::kEditor) == 0) {
#ifndef ZAAGBAKER_HEADLESS
      zaagbaker::ui::diagnostic_log(diagnostics_, "create editor begin");
#endif
      publish_current_patch();  // a new editor starts from the patch as it is now
      zaagbaker::ui::EditorContext ctx;
#ifndef ZAAGBAKER_HEADLESS
      ctx.diagnostics = diagnostics_;
      ctx.render_local_preview = zaagbaker::ui::render_local_preview;
#endif
      ctx.load_samples = [this](const Patch& patch) { samples_.load(patch); };
      ctx.bake_snapshot = [this](const Patch& patch, const zaagbaker::ui::BakeBlock& block) {
        return baker_.snapshot(patch, block);
      };
      ctx.edits = &edits_;
      ctx.notes = &notes_;
      ctx.live = &live_;
      ctx.set_param = [this](int id, double normalised) { host_edit(id, normalised); };
      ctx.set_rack_latency = [this](int count) {
        if (rack_pitch_modules_.exchange(count, std::memory_order_relaxed) != count && component_handler_)
          component_handler_->restartComponent(kLatencyChanged);
      };
      ctx.notify_latency_change = [this] {
        if (component_handler_) component_handler_->restartComponent(kLatencyChanged);
      };
      ctx.load_patch = [this](const Patch& patch, int base) { load_patch_from_editor(patch, base); };
      ctx.set_baseline = [this](const Patch& patch) {
        std::lock_guard<std::mutex> lock(load_mutex_);
        baseline_ = std::make_unique<Patch>(patch);
        std::lock_guard<std::mutex> blob(live_.blob.mu);
        live_.blob.baseline = patch;
        live_.blob.has_baseline = true;
      };
#ifndef ZAAGBAKER_HEADLESS
#ifndef ZAAGBAKER_EFFECTS
      ctx.community = std::make_shared<zaagbaker::community::CurlTransport>();
#endif
      return new zaagbaker::ui::ZaagBakerView(std::move(ctx));
#endif
    }
    return nullptr;
  }

  // The host's parameter handler, so edits from the editor are recorded for automation.
  tresult PLUGIN_API setComponentHandler(IComponentHandler* handler) override {
    component_handler_ = handler;
    return SingleComponentEffect::setComponentHandler(handler);
  }

  // A parameter change made in the editor: one begin / perform / end, as a user gesture.
  void host_edit(int id, double normalised) {
    if (!component_handler_) return;
    component_handler_->beginEdit(static_cast<ParamID>(id));
    component_handler_->performEdit(static_cast<ParamID>(id), normalised);
    component_handler_->endEdit(static_cast<ParamID>(id));
  }

  // A host parameter that is a module setting. False for other parameters.
  bool apply_host_value(ParamID id, double normalised) {
    if (id == kClipColourId) return true;  // retired
    for (int i = 0; i < zaagbaker::ui::kHostBindings; ++i) {
      const auto& b = zaagbaker::ui::kHostBinding[i];
      if (static_cast<ParamID>(b.id) != id) continue;
      if (const auto* m = zaagbaker::ui::first_of(current_->rack, b.type))
        apply_edit_live(zaagbaker::ui::Edit::param(m->uid, b.index, zaagbaker::ui::host_plain(i, normalised)));
      return true;
    }
    return false;
  }

  // The host-bound settings as they are now, for the editor.
  void publish_live_values() {
    for (int i = 0; i < zaagbaker::ui::kHostBindings; ++i) {
      const auto& b = zaagbaker::ui::kHostBinding[i];
      const auto* m = zaagbaker::ui::first_of(current_->rack, b.type);
      live_.host_value[i].store(m ? m->p[b.index] : 0.0f);
      live_.host_uid[i].store(m ? m->uid : 0);
    }
  }

  // Sends those settings to the host (output changes).
  void publish_host_values(ProcessData& data) {
    if (!data.outputParameterChanges) return;
    for (int i = 0; i < zaagbaker::ui::kHostBindings; ++i) {
      const auto& b = zaagbaker::ui::kHostBinding[i];
      const auto* m = zaagbaker::ui::first_of(current_->rack, b.type);
      if (!m) continue;
      int32 index = 0;
      const ParamID id = static_cast<ParamID>(b.id);
      if (IParamValueQueue* q = data.outputParameterChanges->addParameterData(id, index)) {
        int32 point = 0;
        q->addPoint(0, zaagbaker::ui::host_normalise(i, m->p[b.index]), point);
      }
    }
  }

  // Applies an editor edit to the audio side: the data, and the DSP that depends on it.
  void apply_edit_live(const zaagbaker::ui::Edit& e) {
    const bool had = zaagbaker::ui::has_osc(*current_, e.uid);
    zaagbaker::ui::apply_edit(*current_, e);
    bake_dirty_ = true;
    // An oscillator that appeared or went starts from silence.
    if ((e.kind == zaagbaker::ui::EditKind::OscAdd || e.kind == zaagbaker::ui::EditKind::OscRemove) &&
        had != zaagbaker::ui::has_osc(*current_, e.uid))
      reset_oscillator(e.uid);
    chain_.apply(*current_, e);
    if (e.changes_layout()) {
      const int count = zaagbaker::ui::count_of(current_->rack, zaagbaker::ui::ModuleType::PitchShift);
      if (rack_pitch_modules_.exchange(count, std::memory_order_relaxed) != count)
        live_.latency_generation.fetch_add(1, std::memory_order_release);
    }
    publish_live_values();
    if (e.changes_layout()) publish_wanted_ = true;  // another module may be first now
  }

  // The editor loads a preset from the library: the same hand-over a host state load makes, with
  // the patch's editor copy and its generation, so the editor follows it. The audio side takes it
  // at its next block (take_loaded_state).
  void load_patch_from_editor(const Patch& patch, int base) {
    base = std::clamp(base, 0, kFactoryCount - 1);
    samples_.load(patch);
    {
      std::lock_guard<std::mutex> lock(live_.blob.mu);
      live_.blob.preset = patch;
    }
    {
      std::lock_guard<std::mutex> lock(load_mutex_);
      loaded_ = std::make_unique<Patch>(patch);
      loaded_preset_ = base;
      load_pending_ = true;
      preset_index_ = base;
    }
    live_.preset_index.store(base, std::memory_order_relaxed);
    live_.blob.generation.fetch_add(1, std::memory_order_release);
    // Keep the host's preset parameter in step with a browser selection. Otherwise the host
    // can send its previous value back and replace the newly loaded patch on the audio thread.
    const double normalised = kFactoryCount > 1 ? base / static_cast<double>(kFactoryCount - 1) : 0.0;
    setParamNormalized(kPresetId, normalised);
    host_edit(kPresetId, normalised);
  }

  // Picks up a state the host loaded. Never waits: if the host is just writing it, the next
  // block does.
  void take_loaded_state() {
    std::unique_lock<std::mutex> lock(load_mutex_, std::try_to_lock);
    if (!lock.owns_lock() || !load_pending_) return;
    std::swap(current_, loaded_);  // nothing is allocated or freed here
    load_pending_ = false;
    loaded_index_ = loaded_preset_;  // keep these edits
    preset_index_ = loaded_preset_;
    select_preset(preset_index_);  // reconfigure with them
  }

  // Switches to preset A (0) or B (1) when the editor asks. The active and the other preset, with
  // their baselines, are swapped by pointer: nothing is allocated or copied here except the blob the
  // editor reads, which is one patch. If a state is being written the switch waits for the next block.
  void take_ab_request() {
    const int target = live_.ab_request.load(std::memory_order_acquire);
    if (target < 0) return;
    std::unique_lock<std::mutex> lock(load_mutex_, std::try_to_lock);
    if (!lock.owns_lock()) return;
    live_.ab_request.store(-1, std::memory_order_relaxed);
    if (target > 1 || target == ab_active_ || !alternate_) return;
    std::swap(current_, alternate_);
    std::swap(baseline_, alternate_baseline_);
    std::swap(preset_index_, alternate_index_);
    ab_active_ = target;
    live_.ab_active.store(target, std::memory_order_relaxed);
    loaded_index_ = preset_index_;  // the patch is the one to keep, not a factory reset
    select_preset(preset_index_);
    publish_active();
  }

  // Copies preset A (0) or B (1) over the other, with its baseline and index. Copying over the
  // active preset reloads it, as a switch does; copying the active one only changes the other.
  void take_ab_clone() {
    const int from = live_.ab_clone.load(std::memory_order_acquire);
    if (from < 0) return;
    std::unique_lock<std::mutex> lock(load_mutex_, std::try_to_lock);
    if (!lock.owns_lock()) return;
    live_.ab_clone.store(-1, std::memory_order_relaxed);
    if (from > 1 || !alternate_ || !current_ || !baseline_) return;
    if (from == ab_active_) {
      *alternate_ = *current_;
      if (alternate_baseline_) *alternate_baseline_ = *baseline_;
      alternate_index_ = preset_index_;
      return;
    }
    *current_ = *alternate_;
    if (baseline_ && alternate_baseline_) *baseline_ = *alternate_baseline_;
    preset_index_ = alternate_index_;
    loaded_index_ = preset_index_;
    select_preset(preset_index_);
    publish_active();
  }

  // Starts the preview the editor asked for, from its beginning. A preview still playing is let go.
  void take_preview_request() {
    const unsigned generation = live_.preview_generation.load(std::memory_order_acquire);
    if (generation == preview_seen_) return;
    preview_seen_ = generation;
    if (preview_pos_ >= 0) cut_note_ = preview_note_;
    const int note = live_.preview_note.load(std::memory_order_relaxed);
    preview_pos_ = -1.0;
    if (note < 0 || note > 127) return;
    preview_note_ = note;
    preview_bpm_ = std::max(20, live_.preview_bpm.load(std::memory_order_relaxed));
    preview_pos_ = 0.0;
  }

  // Tells the editor the active preset, with its baseline, and that it changed.
  void publish_active() {
    {
      std::lock_guard<std::mutex> blob(live_.blob.mu);
      live_.blob.preset = *current_;
      live_.blob.has_baseline = baseline_ != nullptr;
      if (baseline_) live_.blob.baseline = *baseline_;
    }
    live_.blob.generation.fetch_add(1, std::memory_order_release);
  }

 private:
#if !defined(ZAAGBAKER_HEADLESS) && !defined(ZAAGBAKER_EFFECTS)
  std::unique_ptr<SessionKeeper> session_keeper_;
#endif
#ifndef ZAAGBAKER_HEADLESS
  std::shared_ptr<zaagbaker::ui::DiagnosticLog> diagnostics_;
#endif
  void publish_current_patch() {
    {
      std::lock_guard<std::mutex> lock(load_mutex_);
      std::lock_guard<std::mutex> blob(live_.blob.mu);
      live_.blob.preset = load_pending_ ? *loaded_ : *current_;
      live_.blob.has_baseline = baseline_ != nullptr;
      if (baseline_) live_.blob.baseline = *baseline_;
    }
    live_.blob.generation.fetch_add(1, std::memory_order_release);
  }

  // ---- Samplers ----

  // Room for the longest delay the path can have at this rate.
  void size_direct_delay() {
    const int most_modules =
        zaagbaker::ui::module_info(zaagbaker::ui::ModuleType::PitchShift).cap;
    const std::size_t size =
        static_cast<std::size_t>(std::max(zaagbaker::rack::MasterPitch::latency_for(sample_rate_),
                                          chain_.master_latency())) +
        static_cast<std::size_t>(most_modules) *
            static_cast<std::size_t>(zaagbaker::rack::MasterPitch::latency_for(sample_rate_, 100.0)) + 1;
    for (auto& channel : direct_delay_) channel.assign(size, 0.0);
    for (auto& channel : baked_delay_) channel.assign(size, 0.0);
    direct_at_ = 0;
  }

  void reset_samplers() {
    for (auto& player : players_) player.kill();
    for (auto& pos : live_.sample_pos) pos.store(-1.0f, std::memory_order_relaxed);
    for (auto& channel : direct_delay_) std::fill(channel.begin(), channel.end(), 0.0);
    for (auto& channel : baked_delay_) std::fill(channel.begin(), channel.end(), 0.0);
    path_hold_ = 0;
    since_beat_ = kNoBeat;
    beat_clock_.reset();
  }

  // Once per block: the newest decoded files, and which of them each sampler plays.
  void take_samples(const Patch& p) {
    const zaagbaker::ui::SampleSet* set = samples_.acquire();
    for (int o = 0; o < kOscs; ++o) {
      const auto& osc = p.osc[o];
      const bool sampler = osc.kind == OscKind::Sampler;
      sample_[o] = sampler && set && osc.sampler.path[0] ? set->find(osc.sampler.path) : nullptr;
      // First what is no longer loaded (comparing addresses only), then another file's play.
      players_[o].drop_unless([set](const zaagbaker::dsp::SampleWav* wav) { return set && set->holds(wav); });
      if (!sampler) players_[o].kill();
      else if (players_[o].playing() && players_[o].playing() != sample_[o]) players_[o].stop();
    }
  }

  // Starts the samplers a note (`beat` false) or a beat (true) triggers.
  void trigger_samplers(const Patch& p, double velocity, bool beat, double sr) {
    using zaagbaker::ui::SampleTrigger;
    for (int o = 0; o < kOscs; ++o) {
      const auto& osc = p.osc[o];
      if (osc.kind != OscKind::Sampler || !osc.enabled) continue;
      const auto mode = static_cast<SampleTrigger>(osc.sampler.trigger);
      // A note that comes just after a beat (a host rounding its time) still counts as on it.
      const bool wanted = beat ? mode != SampleTrigger::Note
                               : mode != SampleTrigger::Beat || since_beat_ <= 0.002 * sr;
      if (wanted) players_[o].trigger(sample_[o], velocity, sr);
    }
  }

  struct SamplerOut {
    double path_left = 0.0, path_right = 0.0;  // into the signal path with the oscillators
    double left = 0.0, right = 0.0;  // around it
    bool feeds_path = false;         // a sample routed into the path is playing
  };

  SamplerOut render_samplers(const Patch& preset, double sr) {
    using zaagbaker::ui::SampleRoute;
    SamplerOut out;
    const Voice& v = voices_[0];
    for (int o = 0; o < kOscs; ++o) {
      const auto& osc = preset.osc[o];
      if (osc.kind != OscKind::Sampler) continue;
      smooth_oscillator(o, preset, sr);
      // A keytracked sample follows the note while it is held, and stays there afterwards.
      if (v.active && v.gate) sample_note_[o] = v.pitch;
      auto& player = players_[o];
      if (!player.active()) continue;
      double semis = osc.octave * 12.0 + osc.semi + osc.fine / 100.0 +
                     osc_mod_[o][zaagbaker::ui::OscOctave] * 36.0 +
                     osc_mod_[o][zaagbaker::ui::OscSemitone] * 12.0 + osc_mod_[o][zaagbaker::ui::OscFine];
      if (osc.sampler.pitch == static_cast<int>(zaagbaker::ui::SamplePitch::Keytracked))
        semis += sample_note_[o] - osc.sampler.root;
      // Pitch bend and the note's own tuning move the sample too, like the synth oscillators.
      semis += pitch_bend_semis_ + v.tuning_semis;
      const double gain = lvl_s_[o] * level_gain(o, preset, sr, 1.0);
      osc_env_gain_[o] = static_cast<float>(lvl_s_[o] > 0.0 ? gain / lvl_s_[o] : 1.0);
      const bool direct = osc.sampler.route == static_cast<int>(SampleRoute::Master);
      double l = 0.0, r = 0.0;
      player.render(std::pow(2.0, semis / 12.0), sr, l, r, osc.sampler.end);
      if (direct) {
        out.left += l * gain;
        out.right += r * gain;
      } else {
        out.path_left += l * gain;
        out.path_right += r * gain;
        out.feeds_path = true;
      }
    }
    return out;
  }

  void reset_oscillator(int o) {
    if (o < 0 || o >= kOscs) return;
    const auto& osc = current_->osc[o];
    Voice& v = voices_[0];
    const double p0 = osc.phase_deg / 360.0;
    v.phase[o] = p0 - std::floor(p0);
    v.env_cycle[o] = -1.0;
    v.lp_state[o] = 0.0;
    v.osc_adsr[o] = Adsr{};
    if (v.gate) v.osc_adsr[o].gate_on();
    lvl_s_[o] = 0.0;  // glides up to its level
    pos_s_[o] = osc.position;
    blend_s_[o] = osc.blend;
    std::fill(std::begin(level_target_[o]), std::end(level_target_[o]), 0.0);
    std::fill(std::begin(level_s_[o]), std::end(level_s_[o]), 0.0);
    std::fill(std::begin(level_range_s_[o]), std::end(level_range_s_[o]), LevelRange{});
    std::fill(std::begin(osc_mod_[o]), std::end(osc_mod_[o]), 0.0);
    sync_env_[o] = -1;
    osc_env_gain_[o] = 1.0f;
    players_[o].kill();
  }

// Evaluate the envelopes at the current time and let the routes move the modules.
// Envelopes restart at every note-on (the NOTE retrigger mode) and either
// loop (phase wraps every `beats`) or run once and hold the last value.
  void update_modulation(const Patch& preset, double sr) {
    namespace ui = zaagbaker::ui;
    float value[zaagbaker::ui::kModSources] = {};
    const bool held = voices_[0].active && voices_[0].gate;
    live_.note_held.store(held, std::memory_order_relaxed);
    // A macro's play button: that macro plays from the moment it goes down, with no note.
    const int previewed = live_.macro_preview.load(std::memory_order_relaxed);
    if (previewed != macro_previewed_) macro_preview_clock_ = 0.0;
    macro_previewed_ = previewed;
    for (int i = 0; i < zaagbaker::ui::kModSources; ++i) {
      const auto& e = preset.env[i];
      if (preset.macro[i] && preset.macro_tune[i].manual && e.enabled) {
        // Held at its position knob: the recorded move, swept by hand.
        const double x = std::clamp(static_cast<double>(preset.macro_tune[i].position), 0.0, 1.0);
        value[i] = shape_eval(e.pts, e.points, x);
        live_.env_pos[i].store(static_cast<float>(x), std::memory_order_relaxed);
        live_.env_value[i].store(value[i], std::memory_order_relaxed);
        continue;
      }
      if (preset.macro[i]) {
        const int mode = preset.macro_mode[i];
        const bool preview = previewed == i;
        const bool alone = preview && !held;  // previewed with no note
        const bool running = e.enabled && (preview || (zaagbaker::kEffectsBuild ? env_clock_running_ : held));
        // A note restarts the macro (or its beat). A preview alone counts from its own press.
        const double elapsed =
            alone ? (mode == 2 ? std::fmod(macro_preview_clock_, 1.0) : macro_preview_clock_)
                  : std::max(0.0, env_clock_ - (mode == 2 ? macro_beat_start_ : 0.0));
        const double progress = elapsed / std::max(0.001, static_cast<double>(e.beats));
        double x = !running ? 0.0 : mode == 3 ? progress - std::floor(progress) : std::min(progress, 1.0);
        if (running && override_active_) x = ui::envelope_override_position(override_beat_, e.beats, mode);
        value[i] = running ? shape_eval(e.pts, e.points, x) : 0.0f;
        live_.env_pos[i].store(static_cast<float>(x), std::memory_order_relaxed);
        live_.env_value[i].store(value[i], std::memory_order_relaxed);
        continue;
      }
      if (!e.enabled) continue;
      const double beats = std::max(0.001, static_cast<double>(e.beats));
      const int mode = ui::mod_playback_mode(preset, i);
      double x;
      if (mode == 2) {
        x = std::clamp((env_clock_ - macro_beat_start_) / beats, 0.0, 1.0);
      } else if (mode == 3) {
        x = env_clock_ / beats;
        x -= std::floor(x + 1e-8);
        if (x < 0.0) x += 1.0;
      } else {
        x = std::clamp((env_clock_ - env_start_[i]) / beats, 0.0, 1.0);  // one-shot from its start
      }
      if (freeze_held_note_ >= 0 || freeze_frozen_audition_)
        x = ui::freeze_envelope_position(freeze_active_beat_, beats, mode);
      else if (override_active_)
        x = ui::envelope_override_position(override_beat_, beats, mode);
      value[i] = static_cast<float>(shape_eval(e.pts, e.points, x));
      // The editor's playhead shows the same position as the audio envelope. It is only drawn
      // while a note is held (see note_held in LiveState).
      float shown = value[i];
      // An envelope that only moves oscillator levels runs on their clock: show that one.
      if (level_only_[i]) shown = static_cast<float>(note_envelope(e, mode, sr, x));
      live_.env_pos[i].store(static_cast<float>(x), std::memory_order_relaxed);
      live_.env_value[i].store(shown, std::memory_order_relaxed);
    }
    for (auto& row : macro_osc_) std::fill(std::begin(row), std::end(row), 0.0);
    for (int r = 0; r < preset.route_count; ++r) {
      const auto& route = preset.routes[r];
      if (!preset.macro[route.source]) continue;
      const int osc = ui::osc_target_index(preset, route.target);
      if (osc >= 0) macro_osc_[osc][ui::target_param(route.target)] += ui::route_offset(preset, route, value[route.source]);
    }
    chain_.control(preset, value);
  }

  void select_preset(int index) {
    preset_index_ = index;
    // A new preset starts from the factory data. Re-selecting the same one (for example
    // on a sample-rate change) keeps the editor's changes.
    if (index != loaded_index_) {
      *current_ = zaagbaker::legacy::factory_patch(index);
      loaded_index_ = index;
    }
    const int count = zaagbaker::ui::count_of(current_->rack, zaagbaker::ui::ModuleType::PitchShift);
    if (rack_pitch_modules_.exchange(count, std::memory_order_relaxed) != count)
      live_.latency_generation.fetch_add(1, std::memory_order_release);
    live_.preset_index.store(index, std::memory_order_relaxed);
    publish_live_values();
    chain_.load(*current_);
    for (auto& player : players_) player.kill();
    control_counter_ = 0;
    // Another sound: its samples, not the last one's.
    bake_player_.kill();
    ++bake_epoch_;
    bake_dirty_ = true;
  }

  // ---- Pitch baker ----

  // Once per block: asks for samples when the sound, tempo, rate or keys change, and takes the
  // newest. Returns the keys the synth plays, or none.
  zaagbaker::ui::BakeBlock take_bake(const Patch& p, double sr, double bpm, bool offline) {
    namespace ui = zaagbaker::ui;
    ui::BakeBlock block = ui::block_of(p);
    const int anchor = live_.bake_preview.load(std::memory_order_relaxed);
    if (anchor >= 0) {  // the wizard's keys, while it is open
      block.anchor = anchor;
      block.below = live_.bake_preview_below.load(std::memory_order_relaxed);
      block.above = live_.bake_preview_above.load(std::memory_order_relaxed);
    }
    const bool wanted = ui::bake_block_problem(p, block) == nullptr;
    if (wanted != bake_wanted_ || (wanted && (bake_dirty_ || sr != bake_rate_ || std::fabs(bpm - bake_bpm_) > 0.005 ||
                                             block != bake_block_))) {
      if (baker_.request(p, block, sr, bpm, bake_epoch_, wanted, offline)) {
        bake_wanted_ = wanted;
        bake_dirty_ = false;
        bake_rate_ = sr;
        bake_bpm_ = bpm;
        bake_block_ = block;
      }
    }
    // An offline render must not run ahead of the samples.
    if (offline && wanted) baker_.wait();
    const zaagbaker::dsp::BakeSet* set = baker_.acquire();
    bake_audio_ = set && set->epoch == bake_epoch_ ? set->audio.get() : nullptr;
    live_.bake_ready.store(wanted && ui::bake_covers(bake_audio_, block), std::memory_order_relaxed);
    for (int i = 0; i < zaagbaker::dsp::kBakeSlots; ++i)
      live_.bake_progress[i].store(baker_.progress(i), std::memory_order_relaxed);
    live_.bake_busy.store(wanted && baker_.busy(), std::memory_order_release);
    if (!wanted) {
      bake_player_.stop();
      return {};
    }
    return block;
  }

  // A baked key takes over from the synth voice and its samplers.
  void start_bake_key(int pitch, int index) {
    std::fill(std::begin(held_), std::end(held_), false);
    Voice& v = voices_[0];
    if (v.active) {
      live_.key_down[v.pitch].store(false, std::memory_order_relaxed);
      v.gate = false;
      for (auto& a : v.osc_adsr) a.gate_off(10.0, sample_rate_);
      v.pitch_adsr.gate_off(10.0, sample_rate_);
    }
    for (auto& player : players_) player.stop();
    bake_consumed_[pitch] = true;
    bake_key_ = pitch;
    bake_player_.start(index);
    live_.key_down[pitch].store(true, std::memory_order_relaxed);
  }

  // One baked sample, before resampling: a second instance of the synth, run offline.
  static bool render_bake(const Patch& patch, int note, double sr, double bpm, std::size_t frames,
                          std::vector<float>& out, const std::atomic<bool>& stop, std::atomic<float>& progress) {
    constexpr int kBlock = 512;
    auto synth = std::make_unique<ZaagBakerSynth>();
    synth->render_only_ = true;
    if (synth->initialize(nullptr) != kResultOk) return false;
    ProcessSetup setup{kOffline, kSample32, kBlock, sr};
    bool ok = synth->setupProcessing(setup) == kResultOk;
    if (ok) {
      *synth->current_ = patch;
      synth->key_pitch_enabled_.store(false);
      ok = synth->setActive(true) == kResultOk;
    }
    if (ok) {
      synth->select_preset(synth->preset_index_);  // set the path up for the patch
      std::size_t skip = synth->getLatencySamples();
      synth->notes_.push({note, true, 0.8f});
      float left[kBlock], right[kBlock];
      float* channels[] = {left, right};
      out.reserve(frames * 2);
      for (std::size_t done = 0; out.size() < frames * 2 && ok; done += kBlock) {
        AudioBusBuffers bus{};
        bus.numChannels = 2;
        bus.channelBuffers32 = channels;
        ProcessContext context{};
        context.sampleRate = sr;
        context.tempo = bpm;
        context.projectTimeMusic = static_cast<double>(done) * bpm / (60.0 * sr);
        context.state = ProcessContext::kPlaying | ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
        ProcessData data{};
        data.processMode = kOffline;
        data.symbolicSampleSize = kSample32;
        data.numSamples = kBlock;
        data.numOutputs = 1;
        data.outputs = &bus;
        data.processContext = &context;
        ok = !stop.load() && synth->process(data) == kResultOk;
        for (int i = 0; i < kBlock && out.size() < frames * 2; ++i) {
          if (skip) { --skip; continue; }
          out.push_back(std::isfinite(left[i]) ? left[i] : 0.0f);
          out.push_back(std::isfinite(right[i]) ? right[i] : 0.0f);
        }
        // The last of it is the resampling.
        progress.store(0.95f * static_cast<float>(out.size()) / static_cast<float>(frames * 2));
      }
      synth->setActive(false);
    }
    synth->terminate();
    return ok;
  }

  // Which envelopes move each oscillator's level, from the patch's routes.
  void find_level_links(const Patch& p) {
    namespace ui = zaagbaker::ui;
    bool level[ui::kModSources] = {}, other[ui::kModSources] = {};
    bool seen[kOscs][ui::kModSources] = {};
    for (int o = 0; o < kOscs; ++o) {
      sync_env_[o] = -1;
      for (double& d : level_target_[o]) d = 0.0;
      for (auto& range : level_range_target_[o]) range = {};
    }
    for (int r = 0; r < std::min(p.route_count, ui::kMaxRoutes); ++r) {
      const zaagbaker::RouteData& route = p.routes[r];
      const int j = route.source, o = ui::target_osc(route.target);
      if (j < 0 || j >= ui::kModSources || p.macro[j]) continue;
      if (o < 0) {
        other[j] = true;
        continue;
      }
      level[j] = true;
      if (seen[o][j]) continue;
      seen[o][j] = true;
      if (!route.level_range) level_mode_[o][j] = ui::level_mode(route);
      if (!p.env[j].enabled || (!route.level_range && route.amount == 0.0f)) continue;
      if (p.osc[o].enabled) {
        if (route.level_range)
          level_range_target_[o][j] = {ui::level_endpoint(route, false) - 1.0, ui::level_endpoint(route, true) - 1.0};
        else
          level_target_[o][j] = ui::level_depth(route);
      }
      // Phase sync follows the loop of the first looping envelope on the level.
      if (p.env[j].loop && !p.osc[o].legacy_adsr && (sync_env_[o] < 0 || j < sync_env_[o])) sync_env_[o] = j;
    }
    // An oscillator that uses its ADSR settings has them in the place of its own envelope.
    for (int o = 0; o < kOscs; ++o) {
      if (!p.osc[o].legacy_adsr) continue;
      level_mode_[o][o] = ui::LevelMode::Up;
      level_range_target_[o][o] = {};
      level_target_[o][o] = p.osc[o].enabled && p.osc[o].env_enabled ? 1.0 : 0.0;
    }
    for (int j = 0; j < ui::kModSources; ++j) level_only_[j] = level[j] && !other[j];
  }

  // The beats an envelope has run since the note-on, in loops of its length.
  double note_phase(const zaagbaker::EnvData& e, double sr) const {
    const double loop_beats = std::max(0.001, static_cast<double>(e.beats));
    return mod_age_ / sr * bpm_ / 60.0 / loop_beats;
  }

  // The most recently pressed freezer wins; releasing it falls back to a key still held.
  void select_held_freezer(const Patch& preset) {
    freeze_held_note_ = -1;
    std::uint64_t latest = 0;
    for (const auto& key : preset.freezes) {
      if (!zaagbaker::ui::freeze_note_assignable(preset, key.note)) continue;
      const auto order = freeze_press_order_[key.note];
      if (order <= latest) continue;
      latest = order;
      freeze_held_note_ = key.note;
      freeze_active_beat_ = key.beat;
    }
    control_counter_ = 0;
  }

  // An envelope as an oscillator level hears it, sample by sample: its position is the musical
  // time since the note started. A looping one wraps every `beats`, and near a wrap its
  // contribution is faded over min(10 % of the loop, 3 ms) with a raised cosine; otherwise it
  // runs once and holds. `position` receives where in the envelope it is.
  double note_envelope(const zaagbaker::EnvData& e, int mode, double sr, double& position) const {
    if (freeze_held_note_ >= 0 || freeze_frozen_audition_) {
      position = zaagbaker::ui::freeze_envelope_position(freeze_active_beat_, e.beats, mode);
      return shape_eval(e.pts, e.points, position);
    }
    if (override_active_) {
      position = zaagbaker::ui::envelope_override_position(override_beat_, e.beats, mode);
      return shape_eval(e.pts, e.points, position);
    }
    double ph = mode == 2 ? std::max(0.0, env_clock_ - macro_beat_start_) /
                                std::max(0.001, static_cast<double>(e.beats))
                          : note_phase(e, sr);
    if (mode != 3) {
      ph = std::clamp(ph, 0.0, 1.0);
      position = ph;
      return shape_eval(e.pts, e.points, ph);
    }
    ph -= std::floor(ph + 1e-8);
    if (ph < 0.0) ph = 0.0;
    position = ph;
    double env = shape_eval(e.pts, e.points, ph);
    const double loop_seconds = std::max(0.001, static_cast<double>(e.beats)) * 60.0 / bpm_;
    const double edge = std::min(1.0 - ph, ph) * loop_seconds;
    const double width = std::min(loop_seconds * 0.1, 0.003);
    if (width > edge) env *= 0.5 - 0.5 * std::cos(0.5 * kTwoPi * edge / width);
    return env;
  }

  double render_voice(Voice& v, const Patch& preset, double sr) {
    const double seconds_per_beat = 60.0 / bpm_;
    const double age_seconds = v.age / sr;

    // Pitch modulation: shape mode is bipolar around y = 0.5 (ASSUMPTION), ADSR
    // mode scales the depth by the envelope level. Both only if enabled.
    double pitch_semis = 0.0;
    if (preset.pitch.enabled) {
      if (preset.pitch.adsr) {
        const double env = v.pitch_adsr.next(preset.pitch.attack_ms, 0.0, preset.pitch.decay_ms,
                                             preset.pitch.sustain, sr);
        pitch_semis = preset.pitch.depth *
                      (override_active_ ? adsr_at(override_beat_ * seconds_per_beat * 1000.0, preset.pitch.attack_ms, 0.0,
                                                  preset.pitch.decay_ms, preset.pitch.sustain)
                                        : env);
      } else {
        double x = age_seconds / (std::max(0.001, static_cast<double>(preset.pitch.beats)) * seconds_per_beat);
        if (preset.pitch.loop) x -= std::floor(x);
        if (override_active_)
          x = zaagbaker::ui::envelope_override_position(override_beat_, preset.pitch.beats, preset.pitch.loop ? 3 : 1);
        const double y = shape_eval(preset.pitch.pts, preset.pitch.points, x);
        pitch_semis = (y - 0.5) * 2.0 * preset.pitch.depth;
      }
    }
    const double base_hz = 440.0 * std::pow(2.0, (v.pitch - 69) / 12.0);

    // Gate ramp: linear 3 ms attack while the gate is held, linear 8 ms
    // release afterwards. It persists between notes (a new note continues from its level) and
    // multiplies every oscillator. The voice ends when the release reaches zero.
    if (v.gate) {
      gate_ramp_ = std::min(1.0, gate_ramp_ + 1.0 / (0.003 * sr));
    } else {
      gate_ramp_ = std::max(0.0, gate_ramp_ - 1.0 / (0.008 * sr));
      if (gate_ramp_ <= 0.0) { v.active = false; return 0.0; }
    }
    if (!smooth_init_) {
      for (int o = 0; o < kOscs; ++o) {
        const auto& so = preset.osc[o];
        lvl_s_[o] = so.enabled ? so.level : 0.0;
        std::copy(std::begin(level_target_[o]), std::end(level_target_[o]), level_s_[o]);
        std::copy(std::begin(level_range_target_[o]), std::end(level_range_target_[o]), level_range_s_[o]);
        pos_s_[o] = so.position;
        blend_s_[o] = so.blend;
      }
      smooth_init_ = true;
    }

    // Beat-synced mode (retrigger mode 2 with phase sync; 21 factory presets): every oscillator's phase is
    // frac(hz * time-since-the-last-beat + start phase), so it restarts at each beat of the
    // musical clock, and the amplitude is faded to zero over 0.5 ms around each beat.
    const double beat_clock = (env_ppq_valid_ ? env_ppq_at_note_ : 0.0) + v.age / sr * bpm_ / 60.0;
    const double beat_frac = std::max(0.0, beat_clock - std::floor(beat_clock + 1e-8));
    // Under the envelope override there is no beat to restart on: the phases run on, and restart
    // when the fader crosses a beat line.
    double sum = 0.0;
    for (int i = 0; i < std::min(preset.osc_count, kOscs); ++i) {
      const int o = preset.osc_order[i];
      const auto& osc = preset.osc[o];
      if (!zaagbaker::ui::is_synth_kind(osc.kind)) continue;  // samplers play apart from the voice
      if (!smooth_oscillator(o, preset, sr)) continue;
      const bool beat_sync = osc.retrigger_mode == 2 && osc.phase_sync;
      double beat_fade = 1.0;
      if (beat_sync) {
        const double edge = override_active_ ? std::abs(v.restart_age) / sr
                                             : std::min(1.0 - beat_frac, beat_frac) * 60.0 / bpm_;
        if (edge < 0.0005) beat_fade = 0.5 - 0.5 * std::cos(3.14159265358979323846 * edge / 0.0005);
      }

      double adsr = 1.0;
      if (osc.legacy_adsr && osc.env_enabled)
        adsr = v.osc_adsr[o].next(osc.attack_ms, osc.hold_ms, osc.decay_ms, osc.sustain, sr);
      if (override_active_ && osc.legacy_adsr && osc.env_enabled)
        adsr = adsr_at(override_beat_ * seconds_per_beat * 1000.0, osc.attack_ms, osc.hold_ms, osc.decay_ms, osc.sustain);
      if (sync_env_[o] >= 0 && override_active_) {
        const double beats = std::max(0.001, static_cast<double>(preset.env[sync_env_[o]].beats));
        if (osc.phase_sync && osc.retrigger_mode == 0 && v.restart_age == 0)
          v.phase[o] = osc.phase_deg / 360.0 - std::floor(osc.phase_deg / 360.0);
        v.env_cycle[o] = -1.0;  // no restart left over when the override lets go
      } else if (sync_env_[o] >= 0) {
        // Phase sync in retrigger mode 0: each time the envelope enters a new loop cycle the
        // oscillator restarts at its start phase.
        const double cycle = std::floor(note_phase(preset.env[sync_env_[o]], sr) + 1e-8);
        if (osc.phase_sync && osc.retrigger_mode == 0 && v.env_cycle[o] >= 0.0 && cycle != v.env_cycle[o]) {
          v.phase[o] = osc.phase_deg / 360.0 - std::floor(osc.phase_deg / 360.0);
        }
        v.env_cycle[o] = cycle;
      }
      const double gain = level_gain(o, preset, sr, adsr);

      // Pitch bend and note tuning are performance data, not patch settings: they move every
      // oscillator equally and are added on top of its own octave, semitone and fine tuning.
      const double semis = osc.octave * 12.0 + osc.semi + osc.fine / 100.0 +
                           osc_mod_[o][zaagbaker::ui::OscOctave] * 36.0 +
                           osc_mod_[o][zaagbaker::ui::OscSemitone] * 12.0 +
                           osc_mod_[o][zaagbaker::ui::OscFine] + (osc.pitch_env ? pitch_semis : 0.0) +
                           pitch_bend_semis_ + v.tuning_semis;
      const double hz = base_hz * std::pow(2.0, semis / 12.0);
      if (beat_sync && !override_active_) {
        const double p0 = osc.phase_deg / 360.0;
        v.phase[o] = hz * beat_frac * 60.0 / bpm_ + p0;
      } else if (beat_sync && v.restart_age == 0) {
        v.phase[o] = osc.phase_deg / 360.0;
      } else {
        v.phase[o] += hz / sr;
      }
      v.phase[o] -= std::floor(v.phase[o]);

      const double phase_mod = osc_mod_[o][zaagbaker::ui::OscPhase];
      const double wave_phase = v.phase[o] + phase_mod - std::floor(v.phase[o] + phase_mod);
      double sample = wave_sample(osc.kind, osc.wave, wave_phase, hz / sr,
                                  std::clamp(pos_s_[o] + osc_mod_[o][zaagbaker::ui::OscPosition], 0.0, 1.0),
                                  std::clamp(blend_s_[o] + osc_mod_[o][zaagbaker::ui::OscBlend], 0.0, 1.0));

      // Per-oscillator high cut ("SUB HIGH CUT"): one-pole low-pass below 19 kHz.
      const double cut_mod = osc_mod_[o][zaagbaker::ui::OscHighCut];
      const double cutoff = std::clamp(osc.lowpass_hz * std::exp2(cut_mod * 5.0), 20.0, 20000.0);
      if (cut_mod != 0.0) {
        // Crossfade the high-cut bypass over the top of its range rather than switching it abruptly.
        const double a = 1.0 - std::exp(-kTwoPi * cutoff / sr);
        v.lp_state[o] += a * (sample - v.lp_state[o]);
        const double wet = std::clamp((20000.0 - cutoff) / 1000.0, 0.0, 1.0);
        sample += (v.lp_state[o] - sample) * wet;
      } else if (cutoff < 19000.0) {
        const double a = 1.0 - std::exp(-kTwoPi * cutoff / sr);
        v.lp_state[o] += a * (sample - v.lp_state[o]);
        sample = v.lp_state[o];
      }
      osc_env_gain_[o] = static_cast<float>(gain);  // for the editor
      sum += sample * lvl_s_[o] * gate_ramp_ * gain * beat_fade;
    }
    v.age += 1.0;
    if (v.restart_age < (1 << 30)) ++v.restart_age;
    return sum * v.velocity;
  }

  // Moves an oscillator's modulation and its smoothed settings on by a sample. False if it is
  // off and has faded out.
  bool smooth_oscillator(int o, const Patch& preset, double sr) {
    const auto& osc = preset.osc[o];
    // Envelope destinations are summed per sample and slewed to avoid abrupt parameter steps.
    double target_mod[zaagbaker::ui::kOscTargets];
    std::copy(std::begin(macro_osc_[o]), std::end(macro_osc_[o]), target_mod);
    for (int r = 0; r < preset.route_count; ++r) {
      const auto& route = preset.routes[r];
      if (zaagbaker::ui::osc_target_index(preset, route.target) != o) continue;
      const int param = zaagbaker::ui::target_param(route.target), env = route.source;
      if (param == zaagbaker::ui::OscLevel || env < 0 || env >= zaagbaker::ui::kModSources ||
          preset.macro[env] || !preset.env[env].enabled) continue;
      double pos = 0.0;
      const double value = note_envelope(preset.env[env], zaagbaker::ui::mod_playback_mode(preset, env), sr, pos);
      const double bent = route.curve == 0.0f ? value
                                              : std::pow(std::clamp(value, 0.0, 1.0), std::exp2(route.curve * 2.0));
      target_mod[param] += (route.centered ? bent - 0.5 : bent) * route.amount + route.lo;
    }
    for (int k = 1; k < zaagbaker::ui::kOscTargets; ++k)
      osc_mod_[o][k] += smooth_k_ * (target_mod[k] - osc_mod_[o][k]);
    // Level, envelope depths, wavetable position and blend glide to their targets with the
    // 5 ms one-pole, per sample.
    const double level = std::clamp(osc.level + target_mod[zaagbaker::ui::OscLevel], 0.0, 1.0);
    lvl_s_[o] += smooth_k_ * ((osc.enabled ? level : 0.0) - lvl_s_[o]);
    for (int j = 0; j < zaagbaker::ui::kModSources; ++j) {
      level_s_[o][j] += smooth_k_ * (level_target_[o][j] - level_s_[o][j]);
      auto& s = level_range_s_[o][j];
      const auto& target = level_range_target_[o][j];
      if (s.active() || target.active()) {
        s.a += smooth_k_ * (target.a - s.a);
        s.b += smooth_k_ * (target.b - s.b);
        if (!target.active() && std::abs(s.a) + std::abs(s.b) < 1e-8) s = {};
      }
    }
    pos_s_[o] += smooth_k_ * (osc.position - pos_s_[o]);
    blend_s_[o] += smooth_k_ * (osc.blend - blend_s_[o]);
    return osc.enabled || lvl_s_[o] >= 1e-7;
  }

  // The level: every envelope linked to it. `adsr` is the value of the oscillator's ADSR, which
  // stands in the place of its own envelope.
  double level_gain(int o, const Patch& preset, double sr, double adsr) const {
    const auto& osc = preset.osc[o];
    double gain = 1.0;
    for (int j = 0; j < zaagbaker::ui::kModSources; ++j) {
      const double depth = level_s_[o][j];
      const auto& range = level_range_s_[o][j];
      if (depth == 0.0 && !range.active()) continue;
      double position = 0.0;
      if (j == o && osc.legacy_adsr)
        gain *= (1.0 - depth) + depth * adsr;
      // A switched-off envelope reads full while its depth glides away.
      else if (preset.env[j].enabled) {
        const double env = note_envelope(preset.env[j], zaagbaker::ui::mod_playback_mode(preset, j), sr, position);
        const double legacy = zaagbaker::ui::level_factor(level_mode_[o][j], depth, env);
        gain *= range.active() ? legacy + std::lerp(range.a, range.b, std::clamp(env, 0.0, 1.0)) : legacy;
      }
      else
        gain *= (1.0 - depth) + depth;
    }
    return gain;
  }

  // The synth is monophonic with last-note priority ("MONO / LAST NOTE"). A new note
  // reuses the single voice and restarts its envelopes. Oscillator phase restarts only in
  // SYNC mode (phaseSync); in FREE mode it keeps running between notes.
  void note_on(int pitch, float velocity, int event_offset, double tuning_cents = 0.0) {
    // On every note, legato or not: the note joins the held-note table (with an order stamp), becomes the current
    // note, the gate opens, the clock is set (see below), the gate ramp restarts at 0, every
    // oscillator phase goes back to its start phase, and the smoothed values snap to their targets.
    if (pitch < 0 || pitch > 127) return;
    const Patch& p = *current_;
    held_[pitch] = true;
    live_.key_down[pitch].store(true, std::memory_order_relaxed);
    held_stamp_[pitch] = ++held_counter_;
    held_vel_[pitch] = velocity;
    held_tuning_[pitch] = static_cast<float>(tuning_cents);
    Voice& v = voices_[0];
    double previous_phase[kOscs];
    std::copy(std::begin(v.phase), std::end(v.phase), previous_phase);
    const bool had_voice = v.active;
    v = Voice{};
    voice_started_ = true;
    v.active = true;
    v.gate = true;
    v.pitch = pitch;
    v.velocity = std::clamp(static_cast<double>(velocity), 0.0, 1.0);
    v.tuning_semis = tuning_cents / 100.0;
    for (int o = 0; o < kOscs; ++o) {
      const double p0 = p.osc[o].phase_deg / 360.0;
      v.phase[o] = had_voice && !p.osc[o].phase_sync ? previous_phase[o] : p0 - std::floor(p0);
      v.osc_adsr[o].gate_on();
    }
    v.pitch_adsr.gate_on();
    gate_ramp_ = 0.0;
    smooth_init_ = false;
    override_was_ = false;
    // Modulation envelopes retrigger on every note. The clock restarts at the note-on, and with a
    // playing host it is measured from the host position of this note.
    env_clock_ = 0.0;
    macro_beat_start_ = 0.0;
    if (!host_ppq_valid_) {
      note_beat_clock_.reset();
      since_beat_ = 0.0;
    }
    for (double& t : env_start_) t = 0.0;
    env_ppq_valid_ = host_ppq_valid_;
    env_ppq_at_note_ = host_ppq_ + event_offset * bpm_ / (60.0 * sample_rate_);
    // The oscillator shape-envelope clock (proc+0x512a0). Mode 0/1: reset to 0 on every note.
    // Mode 2 ("shared quarter-note clock"): locked to the host's musical position when the
    // transport plays; otherwise reset like mode 0.
    if (p.retrigger_mode == 2 && host_ppq_valid_) {
      mod_age_ = (host_ppq_ + event_offset * bpm_ / (60.0 * sample_rate_)) * 60.0 / std::max(1.0, bpm_) * sample_rate_;
    } else {
      mod_age_ = 0.0;
    }
    control_counter_ = 0;
    trigger_samplers(p, v.velocity, false, sample_rate_);
  }

  // Note off: clear the held flag; if it was the current note, fall back to the
  // most recently pressed note still held (new pitch and velocity, no retrigger); if none is
  // held, close the gate.
  void note_off(int pitch) {
    if (pitch < 0 || pitch > 127) return;
    held_[pitch] = false;
    live_.key_down[pitch].store(false, std::memory_order_relaxed);
    Voice& v = voices_[0];
    if (!v.active || v.pitch != pitch) return;
    int best = -1;
    for (int n = 0; n < 128; ++n)
      if (held_[n] && (best < 0 || held_stamp_[n] > held_stamp_[best])) best = n;
    if (best >= 0) {
      v.pitch = best;
      v.velocity = std::clamp(static_cast<double>(held_vel_[best]), 0.0, 1.0);
      v.tuning_semis = held_tuning_[best] / 100.0;
      return;
    }
    v.gate = false;
    for (auto& a : v.osc_adsr) a.gate_off(10.0, sample_rate_);
    v.pitch_adsr.gate_off(10.0, sample_rate_);
  }

  bool held_[128] = {};
  unsigned long long held_stamp_[128] = {};
  float held_vel_[128] = {};
  float held_tuning_[128] = {};  // each held note's tuning, in cents
  unsigned long long held_counter_ = 0;

  Voice voices_[kVoices];
  bool voice_started_ = false;
  int shown_note_ = -1;  // the note last published to the editor (LiveState::played_note)
  int preset_index_ = 0;
  int loaded_index_ = -1;  // the factory preset current_ was copied from
  // The patch being played; editor edits change this copy.
  std::unique_ptr<Patch> current_ = std::make_unique<Patch>();
  // A state from the host, waiting for the audio side.
  std::mutex load_mutex_;
  std::unique_ptr<Patch> loaded_ = std::make_unique<Patch>();
  std::unique_ptr<Patch> baseline_;
  // The preset that is not active (A or B), with its baseline and factory base. Guarded by load_mutex_.
  std::unique_ptr<Patch> alternate_, alternate_baseline_;
  int alternate_index_ = 0;
  int ab_active_ = 0;  // 0: A, 1: B
  // Preview: samples since it started (-1 when none), its note and tempo, and the generation taken.
  double preview_pos_ = -1.0, preview_bpm_ = 150.0;
  int preview_note_ = -1, cut_note_ = -1;
  unsigned preview_seen_ = 0;
  int loaded_preset_ = 0;
  bool load_pending_ = false;
  bool publish_wanted_ = false;
  zaagbaker::ui::EditQueue edits_;       // editor -> audio
  zaagbaker::ui::NoteQueue notes_;       // the editor's piano -> audio
  zaagbaker::ui::LiveState live_;        // audio -> editor
  IComponentHandler* component_handler_ = nullptr;
  float master_db_ = 0.0f;
  double fallback_bpm_ = 120.0;
  double bpm_ = 120.0;
  double sample_rate_ = 48000.0;
  // MIDI pitch bend, before the signal path and in semitones. `target` is the newest value; the
  // smoothed one follows it per sample so block-rate automation does not step audibly.
  double pitch_bend_target_ = 0.0, pitch_bend_semis_ = 0.0, pitch_bend_smooth_ = 1.0 - std::exp(-1.0 / 48.0);
  zaagbaker::rack::Chain chain_;  // the signal path
  bool idle_flushed_ = false;
  std::atomic<float> master_pitch_st_{0.0f};  // the master pitch, after the path
  std::atomic<bool> key_pitch_enabled_{true};
  std::atomic<bool> key_legato_{false};  // glide only between overlapping notes
  std::atomic<int> pitch_algorithm_{0};
  std::array<std::atomic<float>, zaagbaker::ui::kMasterPitchSettings> master_pitch_settings_{40.0f, 1.0f, 0.0f, 0.0f};
  std::atomic<int> rack_pitch_modules_{0}, unit_latency_{4096}, rack_unit_latency_{4096};
  zaagbaker::rack::KeyPitch key_pitch_;
  int last_mapped_note_ = -1;
  std::atomic<float> key_glide_ms_{0.0f};
  zaagbaker::rack::PitchGlide pitch_glide_;
  // The per-block values the audio path uses; the live state holds the host parameters.
  bool override_active_ = false;
  bool override_restart_ = false;    // a smooth crossing of a beat line: restart this sample
  bool override_restart_on_ = false; // the checkbox: whether crossings restart the oscillators
  bool override_was_ = false;        // the override was on in the last block
  double override_prev_beat_ = 0.0;  // the fader's position in the last block
  double override_beat_ = 0.0;

  // Samplers.
  static constexpr double kNoBeat = 1e18;
  zaagbaker::ui::SampleBank samples_;  // the files, decoded off the audio thread
  const zaagbaker::dsp::SampleWav* sample_[kOscs] = {};  // each sampler's, for this block
  zaagbaker::dsp::SamplePlayer players_[kOscs];
  int sample_note_[kOscs] = {60, 60, 60, 60, 60, 60, 60, 60};
  zaagbaker::dsp::BeatClock beat_clock_;
  zaagbaker::dsp::NoteBeatClock note_beat_clock_;
  double since_beat_ = kNoBeat;  // samples since the last beat
  std::size_t path_hold_ = 0;    // samples the path stays awake for a sample in it
  std::vector<double> direct_delay_[2];
  std::vector<double> baked_delay_[2];  // shares direct_delay_'s size and position
  std::size_t direct_at_ = 0;

  // Pitch baker.
  bool render_only_ = false;  // an instance that renders for the baker
  zaagbaker::ui::PitchBaker baker_;
  zaagbaker::dsp::BakePlayer bake_player_;
  const zaagbaker::dsp::BakeAudio* bake_audio_ = nullptr;  // for this block
  bool bake_consumed_[128] = {};
  int bake_key_ = -1;
  uint64_t bake_epoch_ = 0;
  bool bake_dirty_ = true, bake_wanted_ = false;
  zaagbaker::ui::BakeBlock bake_block_;  // the keys last asked for
  double bake_rate_ = 0.0, bake_bpm_ = 0.0;

    // Modulation. The envelopes
  // feed a route list; the output array is indexed by target id.
  static constexpr int kControlPeriod = 16;  // samples between modulation updates
  double gate_ramp_ = 0.0;                   // 0..1, persists between notes
  double smooth_k_ = 0.0, osc_gain_s_ = -1.0;
  bool smooth_init_ = false;
  double lvl_s_[kOscs] = {}, pos_s_[kOscs] = {}, blend_s_[kOscs] = {};
  // Each envelope's depth on each oscillator's level: where it is going and where it is.
  double level_target_[kOscs][zaagbaker::ui::kModSources] = {}, level_s_[kOscs][zaagbaker::ui::kModSources] = {};
  // Custom endpoints glide independently, as deviations from unity. During conversion from a
  // legacy route, its old depth fades out as the custom endpoints fade in.
  struct LevelRange {
    double a = 0, b = 0;
    bool active() const { return a != 0.0 || b != 0.0; }
  };
  LevelRange level_range_target_[kOscs][zaagbaker::ui::kModSources]{}, level_range_s_[kOscs][zaagbaker::ui::kModSources]{};
  double osc_mod_[kOscs][zaagbaker::ui::kOscTargets] = {};
  double macro_osc_[kOscs][zaagbaker::ui::kOscTargets] = {};
  double macro_beat_start_ = 0.0;
  double macro_preview_clock_ = 0.0;  // beats since the play button went down
  int macro_previewed_ = -1;
  zaagbaker::ui::LevelMode level_mode_[kOscs][zaagbaker::ui::kModSources] = {};
  int sync_env_[kOscs] = {-1, -1, -1, -1, -1, -1, -1, -1};
  static_assert(kOscs == 8);
  bool level_only_[zaagbaker::ui::kModSources] = {};  // moves oscillator levels and nothing else
  float osc_env_gain_[kOscs] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f};  // each level envelope, now
  double env_clock_ = 0.0;                   // modulation envelope clock, in beats
  int freeze_held_note_ = -1;
  int freeze_setup_mode_ = 0, freeze_audition_note_ = -1, freeze_audition_mode_ = -1;
  bool freeze_frozen_audition_ = false;  // FROZEN audition: hold the duty-cycle value with no key
  bool freeze_setup_consumed_[128] = {};
  bool freeze_runtime_consumed_[128] = {};
  std::array<std::uint64_t, 128> freeze_press_order_{};
  std::uint64_t freeze_press_serial_ = 0;
  float freeze_active_beat_ = 0;
  double freeze_audition_beats_ = 0;
  double env_start_[zaagbaker::ui::kModSources] = {};  // start of each one-shot envelope, in beats
  bool env_clock_running_ = true;
  bool env_ppq_valid_ = false;     // the host position of the current note is known
  double env_ppq_at_note_ = 0.0;   // host position (beats) at the last note-on
  bool host_ppq_valid_ = false;
  double host_ppq_ = 0.0;
  double mod_age_ = 1e9;                     // samples since the last note-on
  int control_counter_ = 0;
};

}  // namespace

// Each build has its own class ID, so a host never mixes the instrument up with the effects.
#ifdef ZAAGBAKER_EFFECTS
static const FUID kZaagBakerUid(0x5A41A6E2, 0x2C4B4D11, 0x9E7F3B22, 0x0A5C6D89);
#define ZAAGBAKER_CLASS_NAME "ZAAGBAKER FX"
#define ZAAGBAKER_PLUGIN_TYPE PlugType::kFx
#else
static const FUID kZaagBakerUid(0x5A41A6E1, 0x2C4B4D10, 0x9E7F3B21, 0x0A5C6D88);
#define ZAAGBAKER_CLASS_NAME "ZAAGBAKER"
#define ZAAGBAKER_PLUGIN_TYPE PlugType::kInstrumentSynth
#endif

BEGIN_FACTORY_DEF(ZAAGBAKER_CLASS_NAME, "", "")

DEF_CLASS2(INLINE_UID_FROM_FUID(kZaagBakerUid), PClassInfo::kManyInstances,
           kVstAudioEffectClass, ZAAGBAKER_CLASS_NAME, kDistributable,
           ZAAGBAKER_PLUGIN_TYPE, zaagbaker::kVersion, kVstVersionString,
           ZaagBakerSynth::createInstance)

END_FACTORY
