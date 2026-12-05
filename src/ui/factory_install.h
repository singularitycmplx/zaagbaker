#pragma once
#include <filesystem>

namespace zaagbaker::ui {
// Install once under config_root; never replace existing files. A failed installation is retried
// next time. Must be called off the audio thread, before attempting to load the default preset.
bool install_factory_library(const std::filesystem::path& config_root);

// Writes the embedded wavetables to the configuration folder if the file is missing, then loads
// that file as the process's tables. False when there is no usable installed file; the tables
// then come from the embedded copy (see wavetables.h).
bool install_wavetables(const std::filesystem::path& config_root);
}
