// The SVG templates (src/ui/assets/*.svg, embedded at build time) and their rasteriser.
// A template holds {{name}} placeholders that are filled with colours and sizes before parsing.
#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "ui/image.h"

namespace zaagbaker::ui {

class Vars {
 public:
  Vars& set(const char* name, const Color& c) { return put(name, to_hex(c)); }
  Vars& set(const char* name, const std::string& text) { return put(name, text); }
  Vars& set(const char* name, double value);
  const std::map<std::string, std::string>& map() const { return map_; }

 private:
  Vars& put(const char* name, std::string value) {
    map_[name] = std::move(value);
    return *this;
  }
  std::map<std::string, std::string> map_;
};

// The template with every placeholder filled. False for an unknown template or a placeholder
// without a value.
bool expand_asset(const char* name, const Vars& vars, std::string* out);

// Rasterises a template of logical size w x h at `scale` device pixels per logical pixel.
// Returns an empty image on failure.
Image render_asset(const char* name, const Vars& vars, double w, double h, double scale);

// The natural size of an embedded PNG, or false if there is no such asset.
bool png_size(const char* name, int* w, int* h);

// Rasterises an embedded PNG to w x h logical pixels at `scale` device pixels per logical pixel.
// The caller keeps the aspect ratio. Returns an empty image on failure.
Image render_png(const char* name, double w, double h, double scale);

// Changes whenever any template or PNG changes.
uint64_t assets_hash();

}  // namespace zaagbaker::ui
