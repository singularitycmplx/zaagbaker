// The text of one input field and its cursor. Positions are bytes, always at the start of a UTF-8
// character.
#pragma once

#include <algorithm>
#include <cstddef>
#include <string>

#include "ui/component.h"

namespace zaagbaker::ui {

struct TextInput {
  std::string text;
  std::size_t caret = 0;
  // A selection runs from the anchor to the caret (the caret is the moving end). `all` is the whole
  // text selected (select-all), kept as its own flag so it reads the same as before.
  std::size_t anchor = 0;
  bool all = false;
  bool secret = false;  // a password: its text is never copied or cut
  std::string copied;   // what a copy or cut takes; the caller puts it on the clipboard and clears it
  std::size_t limit = 200;  // characters

  void set(const std::string& s) {
    text = s;
    caret = anchor = text.size();
    all = false;
  }
  void clear() { set({}); }

  // The selected range is lo() up to hi(); nothing is selected when the two ends meet.
  bool selected() const { return all ? !text.empty() : anchor != caret; }
  std::size_t lo() const { return all ? 0 : std::min(anchor, caret); }
  std::size_t hi() const { return all ? text.size() : std::max(anchor, caret); }
  std::string selected_text() const { return selected() ? text.substr(lo(), hi() - lo()) : std::string(); }
  void select_all() {
    anchor = 0;
    caret = text.size();
    all = !text.empty();
  }
  // Takes the selection out of the text; the caret is left where it starts.
  void remove_selection() {
    const std::size_t from = lo(), to = hi();
    text.erase(from, to - from);
    caret = anchor = from;
    all = false;
  }
  // Moves the caret. With shift, the selection grows from its anchor; without, it goes.
  void move_to(std::size_t to, bool shift) {
    if (all) {
      anchor = 0;
      caret = text.size();
      all = false;
    }
    caret = to;
    if (!shift) anchor = to;
  }

  static std::size_t characters(const std::string& s) {
    std::size_t n = 0;
    for (const char c : s) n += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    return n;
  }
  static std::string utf8(char32_t c) {
    std::string out;
    if (c < 0x80) out += static_cast<char>(c);
    else if (c < 0x800) (out += static_cast<char>(0xC0 | c >> 6)) += static_cast<char>(0x80 | (c & 63));
    else if (c < 0x10000)
      ((out += static_cast<char>(0xE0 | c >> 12)) += static_cast<char>(0x80 | (c >> 6 & 63))) +=
          static_cast<char>(0x80 | (c & 63));
    else if (c < 0x110000)
      (((out += static_cast<char>(0xF0 | c >> 18)) += static_cast<char>(0x80 | (c >> 12 & 63))) +=
       static_cast<char>(0x80 | (c >> 6 & 63))) += static_cast<char>(0x80 | (c & 63));
    return out;
  }

  // Puts text at the cursor. Line breaks become spaces; other control characters are left out,
  // as is whatever exceeds the limit or is not valid UTF-8.
  void insert(const std::string& s) {
    if (selected()) remove_selection();
    std::size_t room = limit - std::min(limit, characters(text));
    std::string clean;
    for (std::size_t i = 0; i < s.size() && room > 0;) {
      const auto c = static_cast<unsigned char>(s[i]);
      const std::size_t n = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
      bool valid = n > 0 && i + n <= s.size();
      for (std::size_t k = 1; valid && k < n; ++k) valid = (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80;
      if (!valid) {
        ++i;
        continue;
      }
      if (c == '\n' || c == '\t') {
        clean += ' ';
        --room;
      } else if (c >= 32 && c != 127 && !(c == 0xC2 && static_cast<unsigned char>(s[i + 1]) < 0xA0)) {
        clean.append(s, i, n);
        --room;
      }
      i += n;
    }
    text.insert(caret, clean);
    caret += clean.size();
    anchor = caret;
  }

  std::size_t before(std::size_t at) const {
    if (at == 0) return 0;
    for (--at; at > 0 && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80; --at) {}
    return at;
  }
  std::size_t after(std::size_t at) const {
    if (at >= text.size()) return text.size();
    for (++at; at < text.size() && (static_cast<unsigned char>(text[at]) & 0xC0) == 0x80; ++at) {}
    return at;
  }

  // An editing key. False if it is not one.
  bool key(const KeyEvent& e) {
    switch (e.key) {
      case Key::Char:
        if (e.ctrl) {
          switch (e.ch) {
            case 'a': select_all(); return true;
            case 'c': copied = secret ? std::string() : selected_text(); return true;
            case 'x':  // cut: copy, then take the selection out (a password is not cut)
              if (secret) return true;
              copied = selected_text();
              if (selected()) remove_selection();
              return true;
            default: return false;  // paste comes as Key::Text, from the view
          }
        }
        insert(utf8(e.ch));
        return true;
      case Key::Text: insert(e.text); return true;
      case Key::Backspace:
      case Key::Delete: {
        if (selected()) {
          remove_selection();
          return true;
        }
        const bool back = e.key == Key::Backspace;
        const std::size_t from = back ? before(caret) : caret, to = back ? caret : after(caret);
        text.erase(from, to - from);
        caret = anchor = from;
        return true;
      }
      // Without shift, a selection goes to the end it moves towards.
      case Key::Left: move_to(selected() && !e.shift ? lo() : before(caret), e.shift); return true;
      case Key::Right: move_to(selected() && !e.shift ? hi() : after(caret), e.shift); return true;
      case Key::Home: move_to(0, e.shift); return true;
      case Key::End: move_to(text.size(), e.shift); return true;
      default: return false;
    }
  }
};

}  // namespace zaagbaker::ui
