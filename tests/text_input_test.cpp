// Text fields: selection with shift and select-all, typing and pasting over a selection, copy and
// cut into the clipboard buffer, and that a password is never copied or cut.
#include <cstdio>

#include "ui/text_input.h"

using namespace zaagbaker::ui;

static KeyEvent ch(char32_t c, bool ctrl = false) {
  KeyEvent e;
  e.key = Key::Char;
  e.ch = c;
  e.ctrl = ctrl;
  return e;
}

static KeyEvent key(Key k, bool shift = false) {
  KeyEvent e;
  e.key = k;
  e.shift = shift;
  return e;
}

static KeyEvent paste(const std::string& s) {
  KeyEvent e;
  e.key = Key::Text;
  e.text = s;
  return e;
}

int main() {
  TextInput in;

  // Select all, then typing replaces the text.
  in.set("hello world");
  in.key(ch('a', true));
  if (!in.selected() || in.selected_text() != "hello world") return 1;
  in.key(ch('x'));
  if (in.text != "x" || in.selected()) return 2;

  // Shift+Left grows the selection from the end, one character at a time.
  in.set("abcdef");
  in.key(key(Key::Left, true));
  if (in.selected_text() != "f") return 3;
  in.key(key(Key::Left, true));
  if (in.selected_text() != "ef") return 4;

  // Copy takes the selection and leaves the text alone.
  in.key(ch('c', true));
  if (in.copied != "ef" || in.text != "abcdef") return 5;
  in.copied.clear();

  // Cut takes the selection out of the text and copies it.
  in.key(ch('x', true));
  if (in.text != "abcd" || in.copied != "ef" || in.selected()) return 6;
  in.copied.clear();

  // Typing and pasting over a selection replace it.
  in.set("abcdef");
  in.move_to(1, false);
  in.move_to(4, true);  // bcd
  in.key(ch('Z'));
  if (in.text != "aZef") return 7;
  in.set("one two");
  in.select_all();
  in.key(paste("new"));
  if (in.text != "new") return 8;

  // Backspace and Delete take a selection, as a whole.
  in.set("abcdef");
  in.move_to(2, false);
  in.move_to(5, true);  // cde
  in.key(key(Key::Backspace));
  if (in.text != "abf") return 9;

  // Deleting a single character must not leave a phantom selection behind.
  in.set("a\xC3\xA9 b");
  in.key(key(Key::Left));
  in.key(key(Key::Left));
  in.key(key(Key::Backspace));
  if (in.text != "a b" || in.selected()) return 14;
  in.key(ch('x'));
  if (in.text != "ax b" || in.selected()) return 15;
  in.key(key(Key::Delete));
  if (in.text != "axb" || in.selected()) return 16;

  // Left without shift drops the selection at its start.
  in.set("abcdef");
  in.move_to(1, false);
  in.move_to(4, true);
  in.key(key(Key::Left));
  if (in.caret != 1 || in.selected()) return 10;

  // Shift+Home selects back to the start.
  in.set("abc");
  in.key(key(Key::Home, true));
  if (in.selected_text() != "abc") return 11;

  // A password is never copied or cut.
  in.set("secret");
  in.secret = true;
  in.select_all();
  in.key(ch('c', true));
  if (!in.copied.empty()) return 12;
  in.key(ch('x', true));
  if (in.text != "secret" || !in.copied.empty()) return 13;
  return 0;
}
