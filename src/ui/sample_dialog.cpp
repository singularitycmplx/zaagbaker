#include "ui/sample_dialog.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

#include "ui/scroll.h"
#include "ui/widgets.h"

namespace zaagbaker::ui {
namespace {

// A name cut to what fits in `width` pixels of bold text of this size, keeping its end if
// `tail` (a path).
std::string fitted(const std::string& s, double width, double size, bool tail = false) {
  const auto most = static_cast<std::size_t>(std::max(4.0, width / (size * 0.66)));
  if (s.size() <= most) return s;
  // Never cut a UTF-8 sequence in two.
  auto inside = [&](std::size_t i) { return i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80; };
  if (tail) {
    std::size_t from = s.size() - (most - 3);
    while (inside(from)) ++from;
    return "..." + s.substr(from);
  }
  std::size_t to = most - 3;
  while (to > 0 && inside(to)) --to;
  return s.substr(0, to) + "...";
}

// One folder or file of the list.
class SampleRow : public Component {
 public:
  SampleRow(std::string name, int depth, bool folder, std::function<bool()> marked, std::function<void()> action)
      : name_(std::move(name)), depth_(depth), folder_(folder), marked_(std::move(marked)), action_(std::move(action)) {}

  bool interactive() const override { return true; }
  bool press(const MouseEvent& e) override {
    if (e.button != MouseButton::Left) return false;
    action_();
    return true;
  }
  void paint(const Painter& p) override {
    const Rect& q = bounds_;
    const bool marked = marked_();
    if (marked || hovered_) p.r.fill(q.grown(-1), 7, p.t.primary.with(marked ? 0.22 : 0.12));
    const double x = q.x + 12 + depth_ * 18.0, y = q.y + q.h / 2;
    if (folder_) {
      // An arrow: down while the folder is open (`marked`).
      const Point closed[] = {{x, y - 4}, {x + 5, y}, {x, y + 4}};
      const Point open[] = {{x - 1, y - 2}, {x + 3, y + 3}, {x + 7, y - 2}};
      p.r.polyline(marked ? open : closed, 3, p.t.text, 1.6);
    } else if (marked) {
      p.r.circle(x + 3, y, 3, p.t.primary);
    }
    p.label(x + 16, y + 4, fitted(name_, q.x + q.w - x - 28, 11), 11, p.t.text, true);
  }
  void hash(Hash& h) const override { h.add(name_).add(hovered_).add(marked_()); }

 private:
  std::string name_;
  int depth_;
  bool folder_;
  std::function<bool()> marked_;
  std::function<void()> action_;
};

class SampleList : public ScrollView {
 public:
  explicit SampleList(EditorModel& model) : ScrollView(model, "samples") {}
  void add_row(std::string name, int depth, bool folder, std::function<bool()> marked, std::function<void()> action) {
    SampleRow& row = add<SampleRow>(std::move(name), depth, folder, std::move(marked), std::move(action));
    row.id = "sample.row." + std::to_string(rows_.size());
    rows_.push_back(&row);
  }

 protected:
  double content_length() const override { return rows_.size() * SampleDialog::kRow; }
  void place_content(const Rect& area) override {
    for (std::size_t i = 0; i < rows_.size(); ++i)
      rows_[i]->set_bounds({area.x, area.y + i * SampleDialog::kRow, area.w, SampleDialog::kRow});
  }

 private:
  std::vector<SampleRow*> rows_;
};

}  // namespace

SampleDialog::SampleDialog(EditorModel& model, int slot, Size window, std::string message)
    : model_(model), slot_(slot), message_(std::move(message)) {
  id = "sample.dialog";
  set_bounds({0, 0, static_cast<double>(window.w), static_cast<double>(window.h)});
  const double w = 560, h = std::min(560.0, window.h - 80.0);
  box_ = {std::floor((window.w - w) / 2), std::floor((window.h - h) / 2), w, h};
  list_ = {box_.x + 20, box_.y + 70, box_.w - 40, box_.h - 70 - 80};

  const std::filesystem::path root = samples_dir();
  folder_ = root.empty() ? std::string("No settings folder on this system") : root.string();
  const SampleFolder tree = scan_samples(root);
  empty_ = tree.files.empty() && tree.folders.empty();

  auto& list = add<SampleList>(model);
  std::function<void(const SampleFolder&, int)> fill = [&](const SampleFolder& folder, int depth) {
    for (const SampleFolder& sub : folder.folders) {
      // Folders start closed; which are open is remembered while the editor is.
      const std::string key = "samples.open:" + sample_reference(sub.path);
      const bool open = model.choice(key) != 0;
      list.add_row(sub.name, depth, true, [open] { return open; }, [&model, key, open] {
        model.choice(key) = open ? 0 : 1;
        model.sample_picker_changed();
      });
      if (open) fill(sub, depth + 1);
    }
    for (const SampleFile& file : folder.files) {
      const std::string reference = sample_reference(file.path);
      list.add_row(file.path.filename().string(), depth, false,
                   [this, reference] {
                     return has_osc(model_.preset(), slot_) && reference == model_.preset().osc[slot_].sampler.path;
                   },
                   [this, path = file.path] { choose(path); });
    }
  };
  fill(tree, 0);
  list.set_bounds(list_);

  const double y = box_.y + box_.h - 42;
  auto& refresh = add<Button>("REFRESH", [&model] {
    model.refresh_samples();
    model.sample_picker_changed();
  });
  refresh.id = "sample.dialog.refresh";
  refresh.set_bounds({box_.x + 20, y, 96, 26});
  auto& clear = add<Button>("NO SAMPLE", [this] {
    model_.send(Edit::of_sample(slot_, ""));
    model_.close_sample_picker();
  });
  clear.id = "sample.dialog.clear";
  clear.set_bounds({box_.x + 128, y, 108, 26});
  auto& cancel = add<Button>("CANCEL", [&model] { model.close_sample_picker(); });
  cancel.id = "sample.dialog.cancel";
  cancel.set_bounds({box_.x + box_.w - 116, y, 96, 26});
}

void SampleDialog::choose(const std::filesystem::path& file) {
  const std::string reference = sample_reference(file);
  if (reference.empty() || reference.size() >= kSamplePathBytes) {
    message_ = "That file's path in the sample folder is too long.";
    return;
  }
  model_.refresh_samples();  // the file as it is now
  if (model_.sample_preview(reference).status != SampleStatus::Ready) {
    message_ = "Can't read that file: PCM or float WAV, mono or stereo, up to 64 MB.";
    return;
  }
  model_.send(Edit::of_sample(slot_, reference.c_str()));
  model_.close_sample_picker();
}

void SampleDialog::paint(const Painter& p) {
  p.r.fill(bounds_, 0, rgb(0x000000).with(0.58));
  p.r.fill(box_, 12, mix(p.t.panel, p.t.text, 0.06));
  p.r.stroke(box_, 12, p.t.text.with(0.25), 1);
  p.label(box_.x + 22, box_.y + 30, "CHOOSE A SAMPLE", 13, p.t.text, true);
  p.label(box_.x + 22, box_.y + 52, fitted(folder_, box_.w - 44, 10, true), 10, p.t.primary, true);
  p.r.fill(list_.grown(4), kWellCorner, p.t.well);
  if (empty_) {
    const double cx = list_.x + list_.w / 2, cy = list_.y + list_.h / 2;
    p.label(cx, cy - 8, "NO WAV FILES YET", 12, p.t.text, true, Align::Center);
    p.label(cx, cy + 14, "Copy .wav files into the folder above, then press REFRESH.", 10, p.t.text_dim, false,
            Align::Center);
  }
  if (!message_.empty())
    p.label(box_.x + 22, box_.y + box_.h - 54, message_, 10, p.t.tertiary, true);
}

}  // namespace zaagbaker::ui
