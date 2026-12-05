#pragma once

#include <filesystem>
#include "rack/patch.h"

namespace zaagbaker::ui {
bool render_local_preview(const std::filesystem::path& preset, const Patch& patch, int base);
}
