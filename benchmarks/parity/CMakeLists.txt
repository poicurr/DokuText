cmake_minimum_required(VERSION 3.20)
project(DokuTextParity LANGUAGES C CXX)

set(DOKUTEXT_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH
    "DokuText revision to capture")
add_subdirectory("${DOKUTEXT_SOURCE_DIR}" dokutext EXCLUDE_FROM_ALL)
add_executable(dokutext-parity parity.cpp)
target_compile_features(dokutext-parity PRIVATE cxx_std_20)
if(MSVC)
  target_compile_options(dokutext-parity PRIVATE /utf-8)
endif()
target_link_libraries(dokutext-parity PRIVATE DokuText::DokuText)
