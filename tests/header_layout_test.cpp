#include <memory>
#include <string>

#include "ui/editor.h"
#include "version.h"

int main() {
  using namespace zaagbaker::ui;
  auto live = std::make_unique<LiveState>();
  EditorContext ctx;
  ctx.live = live.get();
  Editor editor(ctx);
  for (Size size : {Size{1100, 800}, Size{1200, 800}, Size{2000, 1300}}) {
    editor.set_size(size);
    editor.tick(1.0);
    Component* menu = editor.find("header.preset_actions");
    Component* ideal = editor.find("header.ideal_note");
    auto* master = dynamic_cast<Knob*>(editor.find("header.master"));
    auto* mods_title = editor.find("title.mods");
    auto* path_title = editor.find("title.path");
    auto* mods = editor.find("scroll.mods");
    auto* add = editor.find("mod.add");
    if (!menu || !ideal || !master || editor.find("header.gear") || editor.find("header.easybake")) return 1;
    if (menu->bounds().x + menu->bounds().w > ideal->bounds().x ||
        ideal->bounds().x + ideal->bounds().w > master->bounds().x || !master->pressed_value_overlay) return 2;
    if (!mods_title || !path_title || !mods || !add || mods_title->bounds().y != 60 ||
        path_title->bounds().y != 60 || mods->bounds().y != 76 || add->bounds().y < 76) return 5;
  }
  // The subtitle is a link: a click asks the host to open the site.
  struct Host : EditorHost {
    std::string opened;
    void settings_changed(bool) override {}
    void scale_chosen() override {}
    void resize_to(Size) override {}
    void resize_finished() override {}
    void open_url(const std::string& url) override { opened = url; }
  } host;
  Editor linked(ctx, &host);
  linked.tick(1.0);
  Component* site = linked.find("header.site");
  if (!site || !site->visible) return 6;
  const Rect r = site->bounds();
  linked.press(r.x + 20, r.y + r.h / 2, MouseButton::Left, false, false, 2.0);
  linked.release(r.x + 20, r.y + r.h / 2, MouseButton::Left);
  if (host.opened != "https://singularitycmplx.com") return 7;
  Component* logo = linked.find("header.logo");
  if (!logo) return 8;
  const Rect l = logo->bounds();
  linked.press(l.x + 20, l.y + 20, MouseButton::Left, false, false, 3.0);
  linked.release(l.x + 20, l.y + 20, MouseButton::Left);
  if (!linked.menu() || !linked.menu()->modal() || linked.menu()->title() != "ZAAGBAKER" ||
      linked.menu()->message().find(zaagbaker::kVersion) == std::string::npos ||
      linked.menu()->message().find("singularitycmplx.com") == std::string::npos) return 9;
  const Rect saw = logo->bounds();
  linked.press(saw.x + 145, saw.y + 8, MouseButton::Left, false, false, 3.2);
  linked.release(saw.x + 145, saw.y + 8, MouseButton::Left);
  if (!linked.menu() || linked.menu()->title() != "ZAAGBAKER") return 10;
  editor.open_preset_actions({400, 15, 28, 28});
  if (!editor.menu()) return 3;
  bool theme = false, about = false, easybake = false;
  for (const auto& item : editor.menu()->items()) {
    theme |= item.label == "Theme Settings" && static_cast<bool>(item.action);
    about |= item.label == "About" && static_cast<bool>(item.action);
    easybake |= item.label == "Easybake" && static_cast<bool>(item.action);
  }
  // Theme Settings stays; Easybake is no longer in the preset menu.
  return theme && about && !easybake ? 0 : 4;
}
