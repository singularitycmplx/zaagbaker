#include "ui/assets.h"

#include <lunasvg.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "svg_assets_generated.h"

namespace zaagbaker::ui {

Vars& Vars::set(const char* name, double value) {
  // Always with a '.' decimal point, whatever locale the host has set.
  const long long milli = std::llround(value * 1000.0);
  const long long mag = milli < 0 ? -milli : milli;
  char buf[48];
  std::snprintf(buf, sizeof buf, "%s%lld.%03lld", milli < 0 ? "-" : "", mag / 1000, mag % 1000);
  return put(name, buf);
}

bool expand_asset(const char* name, const Vars& vars, std::string* out) {
  const char* src = nullptr;
  for (const auto& a : kEmbeddedAssets)
    if (std::strcmp(a.name, name) == 0) src = a.data;
  if (!src) return false;
  const std::string in(src);
  out->clear();
  std::size_t pos = 0;
  while (true) {
    const std::size_t open = in.find("{{", pos);
    if (open == std::string::npos) break;
    const std::size_t close = in.find("}}", open + 2);
    if (close == std::string::npos) return false;
    const auto it = vars.map().find(in.substr(open + 2, close - open - 2));
    if (it == vars.map().end()) return false;
    out->append(in, pos, open - pos);
    out->append(it->second);
    pos = close + 2;
  }
  out->append(in, pos, std::string::npos);
  return true;
}

Image render_asset(const char* name, const Vars& vars, double w, double h, double scale) {
  std::string svg;
  if (!expand_asset(name, vars, &svg)) {
    std::fprintf(stderr, "zaagbaker ui: cannot expand asset '%s'\n", name);
    return {};
  }
  const auto doc = lunasvg::Document::loadFromData(svg);
  if (!doc) {
    std::fprintf(stderr, "zaagbaker ui: cannot parse asset '%s'\n", name);
    return {};
  }
  Image img(static_cast<int>(std::ceil(w * scale - 1e-6)), static_cast<int>(std::ceil(h * scale - 1e-6)));
  if (img.empty()) return img;
  lunasvg::Bitmap bitmap(reinterpret_cast<uint8_t*>(img.px.data()), img.w, img.h, img.w * 4);
  // The drawing fills the requested box. Its own size may differ from the box (the logo is drawn
  // at 188 x 72 in a box of 155 x 59.36): drawing it at its own size would crop it.
  const double dw = doc->width(), dh = doc->height();
  const float sx = dw > 0 ? static_cast<float>(img.w / dw) : static_cast<float>(scale);
  const float sy = dh > 0 ? static_cast<float>(img.h / dh) : static_cast<float>(scale);
  doc->render(bitmap, lunasvg::Matrix(sx, 0.0f, 0.0f, sy, 0.0f, 0.0f));
  return img;
}

uint64_t assets_hash() {
  uint64_t h = 1469598103934665603ull;
  for (const auto& a : kEmbeddedAssets) {
    for (const char* p = a.name; *p; ++p) h = (h ^ static_cast<unsigned char>(*p)) * 1099511628211ull;
    for (const char* p = a.data; *p; ++p) h = (h ^ static_cast<unsigned char>(*p)) * 1099511628211ull;
  }
  return h;
}

}  // namespace zaagbaker::ui
