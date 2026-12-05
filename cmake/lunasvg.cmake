# The vendored SVG rasteriser (third_party/lunasvg, with its plutovg backend), as two static
# libraries. Their symbols stay inside our module: a DAW may load other plugins that carry
# another version of the same library.
set(LUNASVG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/lunasvg")

file(GLOB plutovg_sources CONFIGURE_DEPENDS "${LUNASVG_ROOT}/plutovg/source/*.c")
add_library(plutovg STATIC ${plutovg_sources})
target_include_directories(plutovg PUBLIC "${LUNASVG_ROOT}/plutovg/include")
target_include_directories(plutovg PRIVATE "${LUNASVG_ROOT}/plutovg/source")
target_compile_definitions(plutovg PUBLIC PLUTOVG_BUILD_STATIC PRIVATE PLUTOVG_BUILD PLUTOVG_DISABLE_FONT_FACE_CACHE_LOAD)
set_target_properties(plutovg PROPERTIES C_STANDARD 11 C_VISIBILITY_PRESET hidden)
if(NOT WIN32)
  target_link_libraries(plutovg PRIVATE m Threads::Threads)
  include(CheckIncludeFile)
  check_include_file("threads.h" HAVE_THREADS_H)
  if(HAVE_THREADS_H)
    target_compile_definitions(plutovg PRIVATE HAVE_THREADS_H)
  endif()
endif()

file(GLOB lunasvg_sources CONFIGURE_DEPENDS "${LUNASVG_ROOT}/source/*.cpp")
add_library(lunasvg STATIC ${lunasvg_sources})
target_include_directories(lunasvg PUBLIC "${LUNASVG_ROOT}/include")
target_include_directories(lunasvg PRIVATE "${LUNASVG_ROOT}/source")
# No SVG <text> is used (the editor draws text with cairo), so system fonts are never scanned.
target_compile_definitions(lunasvg PUBLIC LUNASVG_BUILD_STATIC PRIVATE LUNASVG_BUILD LUNASVG_DISABLE_LOAD_SYSTEM_FONTS)
set_target_properties(lunasvg PROPERTIES CXX_VISIBILITY_PRESET hidden)
target_link_libraries(lunasvg PRIVATE plutovg)
