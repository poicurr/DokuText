cmake_minimum_required(VERSION 3.20)
project(DokuText VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (MSVC AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  message(STATUS "Compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
  message(STATUS "System: ${CMAKE_SYSTEM_NAME}")

  if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_compile_options(-Wall -Wextra -Wpedantic)
    add_link_options(-fuse-ld=lld)
  elseif (CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_compile_options(-Wall -Wextra -Wpedantic)
    add_link_options(-fuse-ld=lld)
  elseif (CMAKE_SYSTEM_NAME STREQUAL "Windows")
    if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC") # clang-cl
      add_compile_options(/std:c++20 /EHsc /W4)
    else() # MinGW clang++
      add_compile_options(-Wall -Wextra -Wpedantic)
      add_link_options(-fuse-ld=lld)
    endif()
  endif()
endif()

add_compile_options("$<$<CXX_COMPILER_ID:MSVC>:/utf-8>")

option(DOKU_TEXT_BUILD_CLI
  "Build DokuText CLI executable"
  ${PROJECT_IS_TOP_LEVEL}
)
option(DOKU_TEXT_BUILD_EXAMPLES
  "Build DokuText examples"
  ${PROJECT_IS_TOP_LEVEL}
)
option(DOKU_TEXT_BUILD_TESTS
  "Build DokuText tests"
  ${PROJECT_IS_TOP_LEVEL}
)

set(DOKU_TEXT_ENABLE_PNG_IO_DEFAULT OFF)
if (DOKU_TEXT_BUILD_CLI OR DOKU_TEXT_BUILD_EXAMPLES OR DOKU_TEXT_BUILD_TESTS)
  set(DOKU_TEXT_ENABLE_PNG_IO_DEFAULT ON)
endif()
option(DOKU_TEXT_ENABLE_PNG_IO
  "Enable PNG output support for CLI, examples, and tests"
  ${DOKU_TEXT_ENABLE_PNG_IO_DEFAULT}
)

find_package(Freetype REQUIRED)
find_package(harfbuzz CONFIG REQUIRED)
include(FetchContent)

# Keep Unicode data private to the text backend and consistent across hosts.
# The pinned libraries are compiled in; game exports need no extra DLLs.
function(doku_text_add_unicode_libraries)
  if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
  endif()
  set(BUILD_SHARED_LIBS OFF)
  set(BUILD_TESTING OFF)
  FetchContent_Declare(doku_text_sheenbidi
    URL https://github.com/Tehreer/SheenBidi/archive/v3.0.0.tar.gz
    URL_HASH SHA256=86c56014034739ba39a24c23eb00323b0bf6f737354f665786015fca842af786)
  FetchContent_Declare(doku_text_utf8proc
    URL https://github.com/JuliaLang/utf8proc/archive/v2.12.0.tar.gz
    URL_HASH SHA256=f564011d38b2888d583d510b08e69ffa15aa117155db1b9b49ef1dfe1fa25111)
  FetchContent_MakeAvailable(doku_text_sheenbidi doku_text_utf8proc)
  set(DOKU_TEXT_UNICODE_SOURCE_DIRS
    "${doku_text_sheenbidi_SOURCE_DIR};${doku_text_utf8proc_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
doku_text_add_unicode_libraries()
if (DOKU_TEXT_ENABLE_PNG_IO)
  find_package(PNG REQUIRED)
endif()

set(DOKU_TEXT_LIBRARY_SOURCES
  src/DokuText.cpp
  src/core/ir/Bitmap.cpp
  src/adapter/render/ColrV0Renderer.cpp
  src/adapter/render/ColrV1Renderer.cpp
)
add_library(DokuText ${DOKU_TEXT_LIBRARY_SOURCES})
if (DOKU_TEXT_ENABLE_PNG_IO)
  target_sources(DokuText PRIVATE
    src/adapter/io/PngWriter.cpp
  )
endif()
add_library(DokuText::DokuText ALIAS DokuText)
list(GET DOKU_TEXT_UNICODE_SOURCE_DIRS 0 DOKU_TEXT_SHEEN_BIDI_SOURCE)
list(GET DOKU_TEXT_UNICODE_SOURCE_DIRS 1 DOKU_TEXT_UTF8PROC_SOURCE)
configure_file("${DOKU_TEXT_SHEEN_BIDI_SOURCE}/LICENSE"
  "${CMAKE_CURRENT_BINARY_DIR}/unicode-notices/SheenBidi-LICENSE.txt" COPYONLY)
configure_file("${DOKU_TEXT_UTF8PROC_SOURCE}/LICENSE.md"
  "${CMAKE_CURRENT_BINARY_DIR}/unicode-notices/utf8proc-LICENSE.md" COPYONLY)
set_property(TARGET DokuText PROPERTY DOKU_TEXT_UNICODE_NOTICES
  "${CMAKE_CURRENT_BINARY_DIR}/unicode-notices/SheenBidi-LICENSE.txt;${CMAKE_CURRENT_BINARY_DIR}/unicode-notices/utf8proc-LICENSE.md")

target_include_directories(DokuText
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    src
)
target_link_libraries(DokuText PRIVATE
  Freetype::Freetype
  harfbuzz::harfbuzz
  utf8proc::utf8proc SheenBidi::SheenBidi
)
if (DOKU_TEXT_ENABLE_PNG_IO)
  target_link_libraries(DokuText PRIVATE PNG::PNG)
  target_compile_definitions(DokuText PRIVATE DOKU_TEXT_ENABLE_PNG_IO=1)
else()
  target_compile_definitions(DokuText PRIVATE DOKU_TEXT_ENABLE_PNG_IO=0)
endif()
target_compile_features(DokuText PUBLIC cxx_std_20)
if (WIN32)
  target_compile_definitions(DokuText PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
if (DOKU_TEXT_BUILD_CLI)
  # The optional CLI tool for development and diagnostics.
  # It is intentionally built separately and does not pollute the library.
  add_executable(DokuTextCli
    src/cli/main.cpp
    src/cli/RunCli.cpp
  )
  set_target_properties(DokuTextCli PROPERTIES OUTPUT_NAME "dokutext-cli")
  target_include_directories(DokuTextCli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(DokuTextCli PRIVATE DokuText::DokuText Freetype::Freetype harfbuzz::harfbuzz)
  target_compile_features(DokuTextCli PRIVATE cxx_std_20)
  if (WIN32)
    target_compile_definitions(DokuTextCli PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  endif()
  target_compile_definitions(DokuTextCli PRIVATE DOKU_TEXT_ENABLE_PNG_IO=$<BOOL:${DOKU_TEXT_ENABLE_PNG_IO}>)
endif()

option(DOKU_TEXT_BUILD_RASTER_BENCH "Build the private raster measurement executable" OFF)
if (DOKU_TEXT_BUILD_RASTER_BENCH)
  option(DOKU_TEXT_RASTER_PROBES "Collect internal raster timings in this benchmark build" ON)
  add_executable(DokuTextRasterBench benchmarks/RasterBench.cpp)
  target_include_directories(DokuTextRasterBench PRIVATE src)
  target_link_libraries(DokuTextRasterBench PRIVATE DokuText::DokuText Freetype::Freetype harfbuzz::harfbuzz)
  if (DOKU_TEXT_RASTER_PROBES)
    target_compile_definitions(DokuText PRIVATE DOKU_TEXT_RASTER_PROBES)
    target_compile_definitions(DokuTextRasterBench PRIVATE DOKU_TEXT_RASTER_PROBES)
  endif()
  target_compile_definitions(DokuTextRasterBench PRIVATE
    DOKU_BENCH_COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
    DOKU_BENCH_CONFIG="$<CONFIG>")
endif()

if (DOKU_TEXT_BUILD_EXAMPLES)
  add_subdirectory(examples)
endif()

if (DOKU_TEXT_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

install(TARGETS DokuText EXPORT DokuTextTargets
  ARCHIVE DESTINATION lib
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION bin
)
install(DIRECTORY include/ DESTINATION include)
install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/unicode-notices/"
  DESTINATION share/licenses/DokuText)
install(EXPORT DokuTextTargets
  FILE DokuTextTargets.cmake
  NAMESPACE DokuText::
  DESTINATION lib/cmake/DokuText
)

include(CMakePackageConfigHelpers)

set(DOKU_TEXT_INSTALL_CMAKE_DIR lib/cmake/DokuText)
configure_package_config_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/cmake/DokuTextConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/DokuTextConfig.cmake
  INSTALL_DESTINATION ${DOKU_TEXT_INSTALL_CMAKE_DIR}
)

write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/DokuTextConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion
)

install(
  FILES
    ${CMAKE_CURRENT_BINARY_DIR}/DokuTextConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/DokuTextConfigVersion.cmake
  DESTINATION ${DOKU_TEXT_INSTALL_CMAKE_DIR}
)
