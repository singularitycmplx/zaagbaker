// Build-time embedded factory files. Only the first-run installer consumes these bytes.
#pragma once
#include <cstddef>
#include <cstdint>

namespace zaagbaker::ui {
struct FactoryAssetPart { const uint8_t* data; std::size_t size; };
struct FactoryAsset { const char* relative_path; const FactoryAssetPart* parts; std::size_t count; };
const FactoryAsset* factory_assets(std::size_t& count);
}
