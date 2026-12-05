// The skin: every static image of the editor, rendered from the SVG templates for one theme and
// scale. Baking composites the glass (frosted backdrop, shadows, glows) once; the result is kept
// in memory and saved to disk, so later openings just load it.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "ui/image.h"
#include "ui/theme.h"

namespace zaagbaker::ui {

// Bump when the baking code (or a component's baked titles and grids) changes how images look.
// Changes to the templates, panel positions and sprite sizes are detected by hash.
inline constexpr uint32_t kBakeVersion = 11;
// The settings gear of an oscillator, as a share of its 28 px icon (the drawn size and the baked
// symbol use the same value).
inline constexpr double kGearScale = 0.65;

// Transparent margins around sprites, for shadows and glows (logical pixels). A glow of
// softness s reaches about 1.5 s beyond its shape, so it has to fit inside the margin.
inline constexpr double kButtonPad = 10;
inline constexpr double kKnobPad = 10;
inline constexpr double kBarPad = 8;
inline constexpr double kDotPad = 10;
inline constexpr double kCardPad = 24;  // a scrolling panel's shadow
inline constexpr double kBarHeight = 6;
inline constexpr double kBandDotRadius = 9;
inline constexpr double kPointDotRadius = 5;
inline constexpr double kGhostRadius = 7, kGhostHalo = 11;  // modulated EQ points
inline constexpr double kThumbRadius = 7;
// Where the logo sits.
inline constexpr double kLogoX = 14, kLogoY = 4;

struct Skin {
  Theme theme;
  int scale = 100;     // percent
  Size size;        // logical window size the static images were drawn for
  uint64_t serial = 0;  // unique per skin object, to notice a change
  std::map<std::string, Image> images;

  const Image* find(const std::string& key) const {
    const auto it = images.find(key);
    return it == images.end() ? nullptr : &it->second;
  }
};

class Editor;
struct SpriteNeeds;
// Gathers the sprites an editor of the layout's size can ask for. Leaves the layout changed.
void collect_needs(Editor& layout, SpriteNeeds& needs);

// A skin with the theme and no images: the editor draws its draft look with it.
std::shared_ptr<const Skin> flat_skin(const ThemeSpec& spec, int scale, Size size = {});

// Renders every image. Slow (a few hundred ms at most); safe to call from any thread.
// Sprites that `reuse` (a skin of the same theme and scale) already has are copied from it, so
// after a resize little more than the backgrounds is rendered.
std::shared_ptr<const Skin> bake_skin(const ThemeSpec& spec, int scale, Size size = {}, const Skin* reuse = nullptr);

// ---- Disk cache ----

// Identifies the content of a skin: theme, scale, size, templates and bake version.
uint64_t skin_key(const ThemeSpec& spec, int scale, Size size = {});
std::filesystem::path skin_cache_file(const std::filesystem::path& dir, uint64_t key);
bool save_skin_cache(const std::filesystem::path& file, uint64_t key, const Skin& skin);
// False if the file is missing, damaged or for another key; `images` is then left empty.
bool load_skin_cache(const std::filesystem::path& file, uint64_t key, std::map<std::string, Image>* images);
// Deletes the oldest cache files beyond the limits.
void prune_skin_cache(const std::filesystem::path& dir, std::size_t max_files, std::uintmax_t max_bytes);

// Loads the skin from the cache in `dir`, or bakes it and saves it there. An empty dir means
// no disk access.
std::shared_ptr<const Skin> load_or_bake_skin(const ThemeSpec& spec, int scale, const std::filesystem::path& dir,
                                              bool* from_cache = nullptr, Size size = {},
                                              const Skin* reuse = nullptr);

// Bakes on a worker thread, so the editor never stalls. Only the newest request is kept.
class SkinLoader {
 public:
  SkinLoader();
  ~SkinLoader();  // waits for the worker
  SkinLoader(const SkinLoader&) = delete;
  SkinLoader& operator=(const SkinLoader&) = delete;

  // use_disk = false for live previews while a colour is being dragged: nothing is read or written.
  void request(const ThemeSpec& spec, int scale, bool use_disk, Size size = {});
  // The newest finished skin; null until the first one is ready.
  std::shared_ptr<const Skin> current();

 private:
  struct Request {
    ThemeSpec spec;
    int scale;
    bool use_disk;
    Size size;
  };
  void run();

  std::mutex mu_;
  std::condition_variable cv_;
  std::optional<Request> pending_;
  std::shared_ptr<const Skin> current_;
  bool stop_ = false;
  std::thread thread_;
};

}  // namespace zaagbaker::ui
