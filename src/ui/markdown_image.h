#pragma once
#include <string>

namespace zaagbaker::ui {
// A standalone Markdown image. Keeping the same parser in the loader and renderer avoids
// downloading images for syntax the modal cannot display.
inline bool markdown_image(const std::string& line, std::string* alt, std::string* url) {
  auto start = line.find_first_not_of(" \t");
  if (start == std::string::npos || line.compare(start, 2, "![") != 0) return false;
  auto middle = line.find("](", start + 2);
  if (middle == std::string::npos) return false;
  auto end = line.find(')', middle + 2);
  if (end == std::string::npos || line.find_first_not_of(" \t\r", end + 1) != std::string::npos) return false;
  *alt = line.substr(start + 2, middle - start - 2);
  *url = line.substr(middle + 2, end - middle - 2);
  return !url->empty();
}
}
