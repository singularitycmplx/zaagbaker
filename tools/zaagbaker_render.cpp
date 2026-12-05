// Renders the audio preview of a preset file with the plugin's own synth and signal path, without
// a window or a host. As a command, or as a small HTTP service (see renderer/README.md):
//
//   zaagbaker_render <preset.zgbkr> <preview.wav>
//   zaagbaker_render --serve <port>
//   zaagbaker_render --health <port>
//   zaagbaker_render --write-preset <factory index> <preset.zgbkr>
//
// The preview plays the preset's ideal note (F3 if it has none) at its recommended tempo (150 BPM if
// it has none): three beats held, two eighth notes, four beats held, as 16-bit stereo at 44.1 kHz,
// with the silence at its end cut so that it goes round cleanly. It comes with the ideal note, its
// length and 160 shape values for drawing. A preset that cannot be previewed is refused with the
// reason (exit code 2, or HTTP 422).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/vst/hosting/eventlist.h"

#include "rack/fxp.h"
#include "ui/storage.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

extern "C" Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory();

namespace {

using namespace Steinberg;
using namespace Steinberg::Vst;

constexpr double kRate = 44100.0;
constexpr int kDefaultBpm = 150;  // a preset that names no tempo is heard at this one
constexpr int kDefaultNote = 53, kBlock = 512, kPeaks = 160;
constexpr int32 kStateMagic = 0x435A4730, kMasterPitchTag = 0x43544950, kPitchSettingsTag = 0x5347504d;

class Stream final : public IBStream {
 public:
  std::vector<char> data;
  std::size_t at = 0;
  tresult PLUGIN_API queryInterface(const TUID, void** obj) override {
    *obj = nullptr;
    return kNoInterface;
  }
  uint32 PLUGIN_API addRef() override { return 1; }
  uint32 PLUGIN_API release() override { return 1; }
  tresult PLUGIN_API read(void* buffer, int32 n, int32* done) override {
    const std::size_t take = std::min(static_cast<std::size_t>(std::max<int32>(n, 0)), data.size() - at);
    std::memcpy(buffer, data.data() + at, take);
    at += take;
    if (done) *done = static_cast<int32>(take);
    return kResultOk;
  }
  tresult PLUGIN_API write(void* buffer, int32 n, int32* done) override {
    const char* from = static_cast<const char*>(buffer);
    data.insert(data.end(), from, from + n);
    if (done) *done = n;
    return kResultOk;
  }
  tresult PLUGIN_API seek(int64, int32, int64*) override { return kNotImplemented; }
  tresult PLUGIN_API tell(int64*) override { return kNotImplemented; }
  template <typename T>
  void put(const T& v) {
    write(const_cast<T*>(&v), sizeof v, nullptr);
  }
};

// Why a preset cannot be previewed. The text is fixed (it goes into JSON unescaped).
struct Refused : std::runtime_error {
  using std::runtime_error::runtime_error;
};
[[noreturn]] void refuse(const char* why) { throw Refused(why); }

std::string base64(const std::vector<uint8_t>& in) {
  static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  for (std::size_t i = 0; i < in.size(); i += 3) {
    const std::size_t left = in.size() - i;
    const uint32_t v = in[i] << 16 | (left > 1 ? in[i + 1] << 8 : 0) | (left > 2 ? in[i + 2] : 0);
    out += kDigits[v >> 18];
    out += kDigits[v >> 12 & 63];
    out += left > 1 ? kDigits[v >> 6 & 63] : '=';
    out += left > 2 ? kDigits[v & 63] : '=';
  }
  return out;
}

std::vector<uint8_t> wav_of(const std::vector<float>& stereo, float gain) {
  std::vector<uint8_t> out;
  auto text = [&](const char* s) { out.insert(out.end(), s, s + 4); };
  auto le = [&](uint32_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  const uint32_t size = static_cast<uint32_t>(stereo.size() * 2);
  text("RIFF");
  le(36 + size, 4);
  text("WAVE");
  text("fmt ");
  le(16, 4);
  le(1, 2);
  le(2, 2);
  le(static_cast<uint32_t>(kRate), 4);
  le(static_cast<uint32_t>(kRate) * 4, 4);
  le(4, 2);
  le(16, 2);
  text("data");
  le(size, 4);
  for (float v : stereo)
    le(static_cast<uint16_t>(static_cast<int16_t>(std::lround(std::clamp(v * gain, -1.0f, 1.0f) * 32767.0f))), 2);
  return out;
}

// The picture of a preview: per stretch, how loud it is, raised where it is bright. Loudness alone
// draws every heavily clipped preset as the same block.
std::vector<uint8_t> shape_of(const std::vector<float>& audio) {
  const std::size_t frames = audio.size() / 2;
  std::vector<double> loud(kPeaks), bright(kPeaks);
  for (int i = 0; i < kPeaks; ++i) {
    const std::size_t from = i * frames / kPeaks, to = (i + 1) * frames / kPeaks;
    double square = 0.0, level = 0.0, change = 0.0, last = 0.0;
    for (std::size_t f = from; f < to; ++f) {
      const double v = 0.5 * (audio[2 * f] + audio[2 * f + 1]);
      square += v * v;
      level += std::fabs(v);
      if (f > from) change += std::fabs(v - last);
      last = v;
    }
    loud[i] = std::sqrt(square / std::max<std::size_t>(1, to - from));
    bright[i] = level > 1e-6 ? change / level : 0.0;
  }
  const double loudest = std::max(1e-9, *std::max_element(loud.begin(), loud.end()));
  const double brightest = std::max(1e-9, *std::max_element(bright.begin(), bright.end()));
  std::vector<uint8_t> out(kPeaks);
  for (int i = 0; i < kPeaks; ++i) {
    const double v = loud[i] / loudest * (0.3 + 0.7 * std::sqrt(bright[i] / brightest));
    out[i] = static_cast<uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
  }
  return out;
}

std::vector<float> render(const zaagbaker::fxp::Decoded& preset, int note, int bpm) {
  IPluginFactory* factory = GetPluginFactory();
  PClassInfo info;
  if (!factory || factory->getClassInfo(0, &info) != kResultOk) refuse("The renderer is broken.");
  IComponent* component = nullptr;
  factory->createInstance(info.cid, IComponent::iid, reinterpret_cast<void**>(&component));
  if (!component || component->initialize(nullptr) != kResultOk) refuse("The renderer is broken.");
  IAudioProcessor* processor = nullptr;
  component->queryInterface(IAudioProcessor::iid, reinterpret_cast<void**>(&processor));
  if (!processor) refuse("The renderer is broken.");
  ProcessSetup setup{kOffline, kSample32, kBlock, kRate};
  processor->setupProcessing(setup);
  component->activateBus(kAudio, kOutput, 0, true);

  // The patch as a saved state, with key-mapped pitch off so that every note plays.
  const std::vector<uint8_t> body = zaagbaker::ui::write_patch(preset.patch);
  Stream state;
  state.put(kStateMagic);
  state.put(static_cast<int32>(preset.base));
  state.put(0.0f);
  state.put(static_cast<float>(bpm));
  state.put(static_cast<int32>(body.size()));
  state.write(const_cast<uint8_t*>(body.data()), static_cast<int32>(body.size()), nullptr);
  char name[128] = {}, author[129] = {};
  std::strncpy(name, preset.patch.name ? preset.patch.name : "", sizeof(name) - 1);
  std::strncpy(author, preset.patch.author ? preset.patch.author : "", sizeof(author) - 1);
  state.write(name, sizeof(name), nullptr);
  state.write(author, sizeof(author), nullptr);
  state.put(static_cast<int32>(0));  // the renderer does not need a revert snapshot
  state.put(kMasterPitchTag);
  state.put(0.0f);
  state.put(static_cast<int32>(0));
  state.put(static_cast<int32>(0));
  state.put(kPitchSettingsTag);
  for (float setting : {40.0f, 1.0f, 0.0f, 0.0f}) state.put(setting);
  if (component->setState(&state) != kResultOk) refuse("The synth cannot load this preset.");
  component->setActive(true);

  const double beat = kRate * 60.0 / bpm;
  struct Note {
    int at;
    bool on;
  };
  std::vector<Note> notes;
  auto play = [&](double from, double length) {
    notes.push_back({static_cast<int>(from * beat), true});
    notes.push_back({static_cast<int>((from + length) * beat), false});
  };
  // Two bars. Each note runs to the next one, so the preview is solid, and a new one starts on
  // every beat line:
  //   BBBBBBBBBBBB|BB|BB|BBBBBBBBBBBBBBBB      (a character is a sixteenth)
  // three beats held, two eighth notes, four beats held.
  play(0, 3);
  play(3, 0.5);
  play(3.5, 0.5);
  play(4, 4);
  const int latency = static_cast<int>(std::min<uint32>(processor->getLatencySamples(), 44100));
  const int wanted = static_cast<int>(8 * beat + kRate);  // and a second for the last note to die away
  const int length = wanted + latency;

  std::vector<float> audio;
  std::vector<float> left(kBlock), right(kBlock);
  for (int start = 0; start < length; start += kBlock) {
    const int n = std::min(kBlock, length - start);
    EventList events(16);
    for (const Note& at : notes) {
      if (at.at < start || at.at >= start + n) continue;
      Event e{};
      e.sampleOffset = at.at - start;
      if (at.on) {
        e.type = Event::kNoteOnEvent;
        e.noteOn.pitch = static_cast<int16>(note);
        e.noteOn.velocity = 0.9f;
        e.noteOn.noteId = -1;
      } else {
        e.type = Event::kNoteOffEvent;
        e.noteOff.pitch = static_cast<int16>(note);
        e.noteOff.noteId = -1;
      }
      events.addEvent(e);
    }
    float* channels[2] = {left.data(), right.data()};
    AudioBusBuffers bus;
    bus.numChannels = 2;
    bus.channelBuffers32 = channels;
    ProcessContext context{};
    context.sampleRate = kRate;
    context.state = ProcessContext::kPlaying | ProcessContext::kTempoValid | ProcessContext::kProjectTimeMusicValid;
    context.tempo = bpm;
    context.projectTimeMusic = start / beat;
    ProcessData data{};
    data.processMode = kOffline;
    data.symbolicSampleSize = kSample32;
    data.numSamples = n;
    data.numOutputs = 1;
    data.outputs = &bus;
    data.inputEvents = &events;
    data.processContext = &context;
    if (processor->process(data) != kResultOk) refuse("The synth could not play this preset.");
    for (int i = 0; i < n; ++i) {
      if (start + i < latency) continue;
      audio.push_back(std::isfinite(left[i]) ? left[i] : 0.0f);
      audio.push_back(std::isfinite(right[i]) ? right[i] : 0.0f);
    }
  }
  component->setActive(false);
  component->terminate();
  processor->release();
  component->release();
  return audio;
}

struct Preview {
  std::vector<uint8_t> wav;
  std::string peaks;  // base64
  int ideal_note = -1, ms = 0;
  int recommended_bpm = 0;  // the preset's own tempo, or 0
  int bpm = kDefaultBpm;    // the tempo the preview was played at
};

constexpr std::size_t kMaxPresetBytes = 256 * 1024;

Preview preview_of(const std::vector<uint8_t>& file) {
  namespace ui = zaagbaker::ui;
  const auto preset = zaagbaker::fxp::decode(file);
  if (!preset) refuse("The preset file is damaged or from a newer version.");
  for (int i = 0; i < preset->patch.osc_count; ++i) {
    const auto& osc = preset->patch.osc[preset->patch.osc_order[i]];
    if (osc.kind == ui::OscKind::Sampler && osc.enabled && osc.sampler.path[0])
      refuse("Presets that play sample files cannot be shared yet.");
  }
  Preview out;
  out.ideal_note = preset->patch.ideal_note;
  out.recommended_bpm = preset->patch.recommended_bpm;
  out.bpm = out.recommended_bpm > 0
                ? std::clamp(out.recommended_bpm, zaagbaker::ui::kMinRecommendedBpm, zaagbaker::ui::kMaxRecommendedBpm)
                : kDefaultBpm;
  std::vector<float> audio = render(*preset, out.ideal_note >= 0 ? out.ideal_note : kDefaultNote, out.bpm);
  float peak = 0.0f;
  for (float v : audio) peak = std::max(peak, std::fabs(v));
  if (peak < 0.001f) refuse("The preset is silent in the preview.");
  // Previews are comparably loud: the peak is brought to -1 dB (by at most 18 dB upwards).
  const float gain = std::min(0.89f / peak, 8.0f);
  // The preview is played round and round, so the silence at its end goes (what is under -54 dB once
  // it is as loud as it will be heard), keeping at least a quarter second.
  std::size_t frames = audio.size() / 2;
  const std::size_t floor = static_cast<std::size_t>(kRate / 4);
  while (frames > floor && std::fabs(audio[2 * frames - 2]) * gain <= 0.002f && std::fabs(audio[2 * frames - 1]) * gain <= 0.002f) --frames;
  audio.resize(frames * 2);
  out.wav = wav_of(audio, gain);
  out.peaks = base64(shape_of(audio));
  out.ms = static_cast<int>(std::lround(audio.size() / 2 * 1000.0 / kRate));
  return out;
}

// ---- The HTTP service ----
//
// Every connection is handled by a process of its own with limits on its time and memory: the
// parent never reads what a client sends, and a render that crashes or hangs takes only itself.

constexpr int kMaxRenders = 3, kRenderSeconds = 60;

void send_all(int fd, const void* data, std::size_t size) {
  const char* at = static_cast<const char*>(data);
  while (size > 0) {
    const ssize_t n = send(fd, at, size, MSG_NOSIGNAL);
    if (n <= 0) return;
    at += n;
    size -= static_cast<std::size_t>(n);
  }
}

void respond(int fd, const char* status, const char* type, const void* body, std::size_t size,
             const std::string& headers = {}) {
  const std::string head = std::string("HTTP/1.1 ") + status + "\r\nContent-Type: " + type +
                           "\r\nContent-Length: " + std::to_string(size) + "\r\nConnection: close\r\n" + headers + "\r\n";
  send_all(fd, head.data(), head.size());
  send_all(fd, body, size);
}

void respond_error(int fd, const char* status, const char* why) {
  const std::string body = std::string("{\"error\":\"") + why + "\"}";
  respond(fd, status, "application/json", body.data(), body.size());
}

void respond_preview(int fd, const std::vector<uint8_t>& file) {
  try {
    const Preview p = preview_of(file);
    respond(fd, "200 OK", "audio/wav", p.wav.data(), p.wav.size(),
            "X-Ideal-Note: " + std::to_string(p.ideal_note) + "\r\nX-Preview-Ms: " + std::to_string(p.ms) +
                "\r\nX-Recommended-Bpm: " + std::to_string(p.recommended_bpm) + "\r\nX-Preview-Bpm: " + std::to_string(p.bpm) +
                "\r\nX-Peaks: " + p.peaks + "\r\n");
  } catch (const Refused& why) {
    respond_error(fd, "422 Unprocessable Content", why.what());
  }
}

void handle(int fd) {
  const timeval patience{10, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &patience, sizeof patience);
  std::string in;
  std::size_t end = std::string::npos;
  char buffer[4096];
  while ((end = in.find("\r\n\r\n")) == std::string::npos) {
    const ssize_t n = recv(fd, buffer, sizeof buffer, 0);
    if (n <= 0 || in.size() > 16384) return;
    in.append(buffer, static_cast<std::size_t>(n));
  }
  std::string head = in.substr(0, end);
  const std::string line = head.substr(0, head.find("\r\n"));
  for (char& c : head) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (line.rfind("GET /health ", 0) == 0) {
    respond(fd, "200 OK", "text/plain", "ok\n", 3);
    return;
  }
  // Renders a built-in preset, to show that rendering works.
  if (line.rfind("GET /selftest ", 0) == 0) {
    auto patch = zaagbaker::legacy::factory_patch(0);
    zaagbaker::ui::add_oscillator(patch, 0, zaagbaker::ui::OscKind::Sub);
    respond_preview(fd, zaagbaker::fxp::encode(patch, 0));
    return;
  }
  if (line.rfind("POST /render ", 0) != 0) {
    respond_error(fd, "404 Not Found", "Use POST /render.");
    return;
  }
  const std::size_t at = head.find("\r\ncontent-length:");
  const long length = at == std::string::npos ? -1 : std::strtol(head.c_str() + at + 17, nullptr, 10);
  if (length <= 0 || length > static_cast<long>(kMaxPresetBytes)) {
    respond_error(fd, "413 Content Too Large", "Send one preset file of at most 256 KiB, with its length.");
    return;
  }
  if (head.find("\r\nexpect: 100-continue") != std::string::npos) {
    static constexpr char kContinue[] = "HTTP/1.1 100 Continue\r\n\r\n";
    send_all(fd, kContinue, sizeof kContinue - 1);
  }
  std::vector<uint8_t> body(in.begin() + static_cast<std::ptrdiff_t>(end + 4), in.end());
  while (body.size() < static_cast<std::size_t>(length)) {
    const ssize_t n = recv(fd, buffer, sizeof buffer, 0);
    if (n <= 0) return;
    body.insert(body.end(), buffer, buffer + n);
  }
  body.resize(static_cast<std::size_t>(length));
  respond_preview(fd, body);
}

volatile sig_atomic_t g_stop = 0;

void limit(int what, rlim_t value) {
  const rlimit r{value, value};
  setrlimit(what, &r);
}

int serve(int port) {
  const int listener = socket(AF_INET, SOCK_STREAM, 0);
  const int yes = 1;
  setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(static_cast<uint16_t>(port));
  if (listener < 0 || bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof address) || listen(listener, 16)) {
    std::perror("zaagbaker renderer");
    return 1;
  }
  // As the first process of a container, signals do nothing unless handled.
  struct sigaction stop{};
  stop.sa_handler = [](int) { g_stop = 1; };
  sigaction(SIGTERM, &stop, nullptr);
  sigaction(SIGINT, &stop, nullptr);
  std::fprintf(stderr, "zaagbaker renderer listening on port %d\n", port);
  std::map<pid_t, int> running;  // the child and its connection
  while (!g_stop) {
    int status = 0;
    for (pid_t done; (done = waitpid(-1, &status, WNOHANG)) > 0;) {
      const auto it = running.find(done);
      if (it == running.end()) continue;
      if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        static const std::string kBody = "{\"error\":\"The preview took too long to render, or it failed.\"}";
        static const std::string kFailed = "HTTP/1.1 422 Unprocessable Content\r\nContent-Type: application/json\r\n"
                                           "Content-Length: " + std::to_string(kBody.size()) +
                                           "\r\nConnection: close\r\n\r\n" + kBody;
        send(it->second, kFailed.data(), kFailed.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
        std::fprintf(stderr, "zaagbaker renderer: a render failed\n");
      }
      close(it->second);
      running.erase(it);
    }
    pollfd wait{listener, POLLIN, 0};
    if (static_cast<int>(running.size()) >= kMaxRenders) {
      usleep(100000);
      continue;
    }
    if (poll(&wait, 1, 100) <= 0) continue;
    const int client = accept(listener, nullptr, nullptr);
    if (client < 0) continue;
    const pid_t child = fork();
    if (child == 0) {
      signal(SIGTERM, SIG_DFL);
      signal(SIGINT, SIG_DFL);
      close(listener);
      limit(RLIMIT_CPU, 50);
      limit(RLIMIT_AS, 1024ull * 1024 * 1024);
      limit(RLIMIT_FSIZE, 0);
      limit(RLIMIT_CORE, 0);
      alarm(kRenderSeconds);
      try {
        handle(client);
      } catch (...) {
        _exit(1);
      }
      _exit(0);
    }
    if (child < 0) {
      respond_error(client, "503 Service Unavailable", "The renderer is busy.");
      close(client);
    } else {
      running[child] = client;
    }
  }
  return 0;
}

int health(int port) {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<uint16_t>(port));
  inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
  const timeval patience{5, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
  if (fd < 0 || connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof address)) return 1;
  static constexpr char kRequest[] = "GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n";
  send_all(fd, kRequest, sizeof kRequest - 1);
  char reply[16] = {};
  const ssize_t n = recv(fd, reply, 15, MSG_WAITALL);
  close(fd);
  return n >= 12 && std::strncmp(reply, "HTTP/1.1 200", 12) == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  namespace ui = zaagbaker::ui;
  const std::string first = argc > 1 ? argv[1] : "";
  if (argc == 3 && first == "--serve") return serve(std::atoi(argv[2]));
  if (argc == 3 && first == "--health") return health(std::atoi(argv[2]));
  if (argc == 4 && first == "--write-preset") {
    const int index = std::atoi(argv[2]);
    if (index < 0 || index >= zaagbaker::kFactoryCount) return 1;
    const std::vector<uint8_t> file = zaagbaker::fxp::encode(zaagbaker::legacy::factory_patch(index), index);
    return ui::write_file_atomic(argv[3], file.data(), file.size()) ? 0 : 1;
  }
  if (argc != 3) {
    std::fprintf(stderr, "usage: %s <preset.zgbkr> <preview.wav> | --serve <port>\n", argv[0]);
    return 1;
  }
  try {
    std::vector<uint8_t> bytes;
    if (!ui::read_file(argv[1], &bytes, kMaxPresetBytes)) refuse("The file cannot be read, or is too large.");
    const Preview p = preview_of(bytes);
    if (!ui::write_file_atomic(argv[2], p.wav.data(), p.wav.size())) {
      std::fprintf(stderr, "cannot write %s\n", argv[2]);
      return 1;
    }
    std::printf("{\"ok\":true,\"idealNote\":%d,\"previewMs\":%d,\"bpm\":%d,\"previewBpm\":%d,\"peaks\":\"%s\"}\n",
                p.ideal_note, p.ms, p.recommended_bpm, p.bpm, p.peaks.c_str());
  } catch (const Refused& why) {
    std::printf("{\"ok\":false,\"error\":\"%s\"}\n", why.what());
    return 2;
  }
  return 0;
}
