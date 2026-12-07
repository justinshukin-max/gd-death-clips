cmake_minimum_required(VERSION 3.21)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_ARCHITECTURES "arm64;x86_64")
set(CMAKE_CXX_VISIBILITY_PRESET hidden)

project(AutoSolver VERSION 1.0.0)
add_compile_definitions(_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH)

add_library(${PROJECT_NAME} SHARED src/main.cpp)

if (NOT DEFINED ENV{GEODE_SDK})
    message(FATAL_ERROR "Unable to find Geode SDK! Please define GEODE_SDK environment variable to point to Geode")
endif()

add_subdirectory($ENV{GEODE_SDK} ${CMAKE_CURRENT_BINARY_DIR}/geode)

CPMAddPackage("gh:maxnut/GDReplayFormat#d8d2f0b1193a46cdf47b413dc832616dd052b6a9")
target_link_libraries(${PROJECT_NAME} libGDR)
# Silicate .slc replay format (header-only; only the headers are used)
CPMAddPackage(NAME slc GITHUB_REPOSITORY silicate-bot/slc GIT_TAG 56ca7e8e088ce3617ddab2fc606ee954bafc9d45 DOWNLOAD_ONLY YES)
target_include_directories(${PROJECT_NAME} PRIVATE ${slc_SOURCE_DIR}/include)

setup_geode_mod(${PROJECT_NAME})
