#include "ui/update_check.h"
#include "ui/popup_menu.h"
#include "ui/markdown_image.h"
#include "ui/renderer_cairo.h"
#include <cairo.h>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#if !defined(_WIN32)
#include <unistd.h>
#endif

#define CHECK(condition) do { if (!(condition)) { std::cerr << "Failed: " #condition "\n"; return 1; } } while (false)
int main() {
  using namespace zaagbaker::ui;
  CHECK(newer_version("0.4.0", "0.3.0"));
  CHECK(newer_version("1.10.0", "1.9.9"));
  CHECK(!newer_version("0.3.0", "0.3.0"));
  CHECK(!newer_version("0.2.9", "0.3.0"));
  CHECK(!newer_version("01.0.0", "0.3.0"));
  CHECK(!newer_version("1.0.0-beta", "0.3.0"));
  CHECK(newer_announcement("10", "9"));
  CHECK(!newer_announcement("9", "10"));
  CHECK(!newer_announcement("10", "10"));
  CHECK(safe_https_url("https://example.com/download?q=1"));
  CHECK(!safe_https_url("http://example.com/"));
  CHECK(!safe_https_url("https://example.com@evil.test/"));
  CHECK(!safe_https_url("https://example.com/\nother"));
  const std::string manifest = R"({"schema":1,"update":{"version":"1.2.3","downloadUrl":"https://example.com/download","markdown":"https://singularitycmplx.com/apps/zaagbaker/content.php?type=update&id=1"},"announcement":{"id":2,"markdown":"https://singularitycmplx.com/apps/zaagbaker/content.php?type=announcement&id=2"}})";
  auto found = parse_update_manifest(manifest, "1.0.0", "", "");
  CHECK(found.size() == 2 && found[0].release && found[1].id == "2");
  CHECK(parse_update_manifest(manifest, "1.2.3", "", "2").empty());
  CHECK(parse_update_manifest(manifest, "1.0.0", "1.2.3", "2").empty());
  CHECK(parse_update_manifest("{bad", "1.0.0", "", "").empty());
  CHECK(parse_update_manifest(R"({"schema":2})", "1.0.0", "", "").empty());
  const std::string static_manifest = R"({"schema":1,"update":{"version":"1.2.3","downloadUrl":"https://example.com/download","markdown":"https://singularitycmplx.com/apps/zaagbaker/announcements/update-1.md"},"announcement":{"id":2,"markdown":"https://singularitycmplx.com/apps/zaagbaker/announcements/announcement-2.md"}})";
  CHECK(parse_update_manifest(static_manifest, "1.0.0", "", "").size() == 2);
  const std::string traversal = R"({"schema":1,"announcement":{"id":2,"markdown":"https://singularitycmplx.com/apps/zaagbaker/announcements/announcement-2/../../secret.md"}})";
  CHECK(parse_update_manifest(traversal, "1.0.0", "", "").empty());
  std::string alt, image_url;
  CHECK(markdown_image("![picture](https://singularitycmplx.com/art.png)", &alt, &image_url));
  CHECK(alt == "picture" && image_url == "https://singularitycmplx.com/art.png");
  CHECK(!markdown_image("Text ![picture](https://example.com/a.png)", &alt, &image_url));
  cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 2, 3);
  cairo_t* cairo = cairo_create(surface);
  cairo_set_source_rgba(cairo, 1, 0, 0, 1); cairo_paint(cairo); cairo_destroy(cairo);
  std::string png;
  auto write_png = [](void* p, const unsigned char* bytes, unsigned int n) -> cairo_status_t {
    static_cast<std::string*>(p)->append(reinterpret_cast<const char*>(bytes), n); return CAIRO_STATUS_SUCCESS;
  };
  CHECK(cairo_surface_write_to_png_stream(surface, write_png, &png) == CAIRO_STATUS_SUCCESS);
  cairo_surface_destroy(surface);
  Image decoded;
  CHECK(decode_announcement_png(png, &decoded));
  CHECK(decoded.w == 2 && decoded.h == 3 && decoded.px[0] == 0xffff0000u);
  std::string bad = png; bad[16] = 0x7f;
  CHECK(!decode_announcement_png(bad, &decoded));
  CHECK(!decode_announcement_png("not a png", &decoded));
  std::map<std::string, Image> images;
  Image visible(60, 60);
  std::fill(visible.px.begin(), visible.px.end(), 0xffff0000u);
  images.emplace(image_url, std::move(visible));
  auto image_popup = PopupMenu::announcement("IMAGE", "![picture](" + image_url + ")", {}, {1200, 800}, 0, std::move(images));
  CHECK(image_popup->modal());
  for (int i = 1; i <= 4; ++i) image_popup->tick(i * 0.1);
  cairo_surface_t* preview = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1200, 800);
  {
    CairoRenderer renderer(preview, 1.0);
    auto skin = flat_skin(ThemeSpec{}, 100, {1200, 800});
    image_popup->paint(Painter(renderer, *skin, true));
  }
  cairo_surface_flush(preview);
  auto* row = reinterpret_cast<uint32_t*>(cairo_image_surface_get_data(preview) + 200 * cairo_image_surface_get_stride(preview));
  CHECK((row[310] & 0x00ffffffu) == 0x00ff0000u);
  cairo_surface_destroy(preview);
  const auto tracked = download_tracking_url("https://example.com/path?x=1#section", "1.2.3");
  CHECK(tracked.find("?x=1&src=vst&v=1.2.3&plat=") != std::string::npos);
  CHECK(tracked.ends_with("#section"));
#if !defined(_WIN32)
  auto base = std::filesystem::temp_directory_path() / "zaagbaker-update-test-XXXXXX";
  std::string tmp = base.string();
  char* dir = mkdtemp(tmp.data());
  CHECK(dir != nullptr);
  const char* old = std::getenv("XDG_CONFIG_HOME");
  const bool had_old = old != nullptr;
  const std::string old_value = old ? old : "";
  setenv("XDG_CONFIG_HOME", dir, 1);
  CHECK(read_update_choice(true).empty());
  CHECK(save_update_choice(true, "1.2.3"));
  CHECK(save_update_choice(false, "42"));
  CHECK(read_update_choice(true) == "1.2.3");
  CHECK(read_update_choice(false) == "42");
  CHECK(save_update_choice(true, "1.3.0"));
  CHECK(read_update_choice(true) == "1.3.0");
  std::filesystem::remove(std::filesystem::path(dir) / "zaagbaker" / "skipped-version");
  std::filesystem::remove(std::filesystem::path(dir) / "zaagbaker" / "dismissed-announcement");
  std::filesystem::remove(std::filesystem::path(dir) / "zaagbaker");
  rmdir(dir);
  if (had_old) setenv("XDG_CONFIG_HOME", old_value.c_str(), 1); else unsetenv("XDG_CONFIG_HOME");
#endif
  std::string long_message = "# Changes\n";
  for (int i = 0; i < 100; ++i) long_message += "- A long announcement line\n";
  bool skipped = false;
  std::vector<MenuItem> buttons(3);
  buttons[0].label = "OK";
  buttons[1].label = "Skip this version";
  buttons[1].action = [&] { skipped = true; };
  buttons[2].label = "Download";
  auto popup = PopupMenu::announcement("UPDATE", long_message, std::move(buttons), {1200, 800}, 0);
  CHECK(popup->modal());
  CHECK(popup->item_rect(0).x < popup->item_rect(1).x);
  CHECK(popup->item_rect(1).x < popup->item_rect(2).x);
  Hash before; popup->hash(before);
  const auto body = popup->bounds();
  CHECK(popup->wheel({body.x + 30, body.y + 60, -5, false, false}));
  Hash after; popup->hash(after);
  CHECK(before.value() != after.value());
  auto skip = popup->item_rect(1);
  popup->press({skip.x + 1, skip.y + 1, MouseButton::Left, false, false, 1});
  CHECK(skipped && popup->closing());
  std::cout << "Update checks passed\n";
}
