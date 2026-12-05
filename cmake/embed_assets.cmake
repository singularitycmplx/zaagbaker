# Turns every SVG template in ASSET_DIR into a string in the header OUTPUT.
#   cmake -DASSET_DIR=... -DOUTPUT=... -P embed_assets.cmake
file(GLOB assets "${ASSET_DIR}/*.svg")
list(SORT assets)
set(body "// Generated from src/ui/assets/*.svg by cmake/embed_assets.cmake. Do not edit.\n#pragma once\n\n")
string(APPEND body "namespace zaagbaker::ui {\n\nstruct EmbeddedAsset {\n  const char* name;\n  const char* data;\n};\n\n")
string(APPEND body "inline constexpr EmbeddedAsset kEmbeddedAssets[] = {\n")
foreach(path IN LISTS assets)
  get_filename_component(name "${path}" NAME_WE)
  file(READ "${path}" data)
  string(APPEND body "    {\"${name}\", R\"~svg~(${data})~svg~\"},\n")
endforeach()
string(APPEND body "};\n\n}  // namespace zaagbaker::ui\n")
file(WRITE "${OUTPUT}" "${body}")
