cmake_minimum_required(VERSION 3.20)
project(ECStrips LANGUAGES CXX)

# EuroScope is a 32-bit program, so the plugin must be built for Win32:
#   cmake -S plugin -B build -A Win32
#   cmake --build build --config Release
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "Configure with -A Win32. EuroScope only loads 32-bit plugins.")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# EuroScopePlugIn.h and EuroScopePlugInDll.lib ship with EuroScope
# (in its PlugInEnvironment folder). Copy both into plugin/sdk or point ES_SDK_DIR at them.
set(ES_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/sdk" CACHE PATH "Folder with EuroScopePlugIn.h and EuroScopePlugInDll.lib")
if(NOT EXISTS "${ES_SDK_DIR}/EuroScopePlugIn.h" OR NOT EXISTS "${ES_SDK_DIR}/EuroScopePlugInDll.lib")
  message(FATAL_ERROR "EuroScope SDK not found in ${ES_SDK_DIR}. See plugin/sdk/README.md.")
endif()

include(FetchContent)
FetchContent_Declare(json
  URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
  URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d)
FetchContent_MakeAvailable(json)

add_library(ECStrips SHARED
  src/Main.cpp
  src/StripsPlugin.cpp
  src/StripWindows.cpp
  src/WsServer.cpp)
target_include_directories(ECStrips PRIVATE "${ES_SDK_DIR}")
target_link_libraries(ECStrips PRIVATE
  nlohmann_json::nlohmann_json
  "${ES_SDK_DIR}/EuroScopePlugInDll.lib"
  ws2_32 bcrypt user32 gdi32 winhttp)
# Version shown in EuroScope's plug-in list. The release build passes the release number,
# e.g. -DECSTRIPS_VERSION=1.0.0; a local build shows "dev".
set(ECSTRIPS_VERSION "dev" CACHE STRING "Plugin version shown in EuroScope")
target_compile_definitions(ECStrips PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS
  ECSTRIPS_VERSION="${ECSTRIPS_VERSION}")
if(MSVC)
  target_compile_options(ECStrips PRIVATE /W4 /utf-8)
  # Static runtime: no need to install the VC++ redistributable next to EuroScope.
  set_property(TARGET ECStrips PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
