cmake_minimum_required(VERSION 3.20)
project(PiikRtcNative LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(/utf-8 /EHsc /MP /W3 /permissive- /Zc:__cplusplus)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Read version from root package.json when available (overridable via -DPIIK_APP_VERSION_OVERRIDE=x.y.z)
set(PIIK_APP_VERSION "1.2.8")
set(PIIK_APP_VERSION_OVERRIDE "" CACHE STRING "Optional semantic version override")
if(PIIK_APP_VERSION_OVERRIDE MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
  set(PIIK_APP_VERSION "${PIIK_APP_VERSION_OVERRIDE}")
elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../package.json")
  file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../../package.json" PKG_JSON)
  string(REGEX MATCH "\"version\"[ \t]*:[ \t]*\"([0-9]+\\.[0-9]+\\.[0-9]+)\"" _ver_match "${PKG_JSON}")
  if(CMAKE_MATCH_1)
    set(PIIK_APP_VERSION "${CMAKE_MATCH_1}")
  endif()
endif()
set(PIIK_DEFAULT_SERVER_URL "" CACHE STRING "Optional embedded locked server URL")

string(REGEX REPLACE "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$" "\\1" PIIK_VER_MAJOR "${PIIK_APP_VERSION}")
string(REGEX REPLACE "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$" "\\2" PIIK_VER_MINOR "${PIIK_APP_VERSION}")
string(REGEX REPLACE "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$" "\\3" PIIK_VER_PATCH "${PIIK_APP_VERSION}")

# Optional cached SDK headers for building VolcProvider / AgoraProvider / ZegoProvider (runtime loads DLLs dynamically)
set(VOLC_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../.cache/volc-native/volc-native-sdk/VolcEngineRTC_Windows_3.60.107.2100/VolcEngineRTC" CACHE PATH "Path to VolcEngineRTC Windows SDK")
set(AGORA_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../.cache/agora-native/agora-native-sdk/Agora_Native_SDK_for_Windows_FULL/sdk" CACHE PATH "Path to Agora Native Windows SDK")
set(ZEGO_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../.cache/zego-native/zego-native-sdk/release/Library/x64" CACHE PATH "Path to Zego Express Windows SDK")

add_executable(PiikNative WIN32
  src/main.cpp
  src/core/updater.cpp
  src/net/http_client.cpp
  src/net/ws_client.cpp
  src/capture/source_list.cpp
  src/capture/wgc_capture.cpp
  src/capture/wasapi_audio.cpp
  src/rtc/native_runtime.cpp
  src/rtc/volc_provider.cpp
  src/rtc/agora_provider.cpp
  src/rtc/zego_provider.cpp
  src/ui/renderer.cpp
  src/ui/app_ui.cpp
  app.rc
)

target_include_directories(PiikNative PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(EXISTS "${VOLC_SDK_DIR}/include/bytertc_engine.h" AND EXISTS "${VOLC_SDK_DIR}/lib/x64/VolcEngineRTC.lib")
  target_include_directories(PiikNative PRIVATE "${VOLC_SDK_DIR}/include")
  target_link_directories(PiikNative PRIVATE "${VOLC_SDK_DIR}/lib/x64")
  target_link_libraries(PiikNative PRIVATE VolcEngineRTC delayimp)
  target_link_options(PiikNative PRIVATE /DELAYLOAD:VolcEngineRTC.dll)
  target_compile_definitions(PiikNative PRIVATE PIIK_HAS_VOLC_HEADERS=1)
else()
  message(WARNING "VolcEngineRTC SDK not found at ${VOLC_SDK_DIR}. Run `node scripts/build-native-rtc.mjs --headers-only` first to enable Volc native RTC.")
  target_compile_definitions(PiikNative PRIVATE PIIK_HAS_VOLC_HEADERS=0)
endif()

if(EXISTS "${AGORA_SDK_DIR}/high_level_api/include/IAgoraRtcEngine.h" AND EXISTS "${AGORA_SDK_DIR}/x86_64/agora_rtc_sdk.dll.lib")
  target_include_directories(PiikNative PRIVATE "${AGORA_SDK_DIR}/high_level_api/include")
  target_link_libraries(PiikNative PRIVATE "${AGORA_SDK_DIR}/x86_64/agora_rtc_sdk.dll.lib" delayimp)
  target_link_options(PiikNative PRIVATE /DELAYLOAD:agora_rtc_sdk.dll)
  target_compile_definitions(PiikNative PRIVATE PIIK_HAS_AGORA_HEADERS=1)
else()
  message(WARNING "Agora SDK not found at ${AGORA_SDK_DIR}. Run `node scripts/build-native-rtc.mjs --headers-only` first to enable Agora native RTC.")
  target_compile_definitions(PiikNative PRIVATE PIIK_HAS_AGORA_HEADERS=0)
endif()

if(EXISTS "${ZEGO_SDK_DIR}/include/ZegoExpressSDK.h" AND EXISTS "${ZEGO_SDK_DIR}/ZegoExpressEngine.lib")
  target_include_directories(PiikNative PRIVATE "${ZEGO_SDK_DIR}/include")
  target_link_libraries(PiikNative PRIVATE "${ZEGO_SDK_DIR}/ZegoExpressEngine.lib" delayimp)
  target_link_options(PiikNative PRIVATE /DELAYLOAD:ZegoExpressEngine.dll)
  target_compile_definitions(PiikNative PRIVATE PIIK_HAS_ZEGO_HEADERS=1)
else()
  message(WARNING "Zego SDK not found at ${ZEGO_SDK_DIR}. Run `node scripts/build-native-rtc.mjs --headers-only` first to enable Zego native RTC.")
  target_compile_definitions(PiikNative PRIVATE PIIK_HAS_ZEGO_HEADERS=0)
endif()

target_compile_definitions(PiikNative PRIVATE
  UNICODE
  _UNICODE
  NOMINMAX
  WIN32_LEAN_AND_MEAN
  _WIN32_WINNT=0x0A00
  NTDDI_VERSION=0x0A00000B
  PIIK_APP_VERSION="${PIIK_APP_VERSION}"
  PIIK_VER_MAJOR=${PIIK_VER_MAJOR}
  PIIK_VER_MINOR=${PIIK_VER_MINOR}
  PIIK_VER_PATCH=${PIIK_VER_PATCH}
  PIIK_DEFAULT_SERVER_URL="${PIIK_DEFAULT_SERVER_URL}"
)

target_link_libraries(PiikNative PRIVATE
  d3d11
  dxgi
  d3dcompiler
  d2d1
  dwrite
  dwmapi
  windowscodecs
  winhttp
  crypt32
  ws2_32
  user32
  gdi32
  shell32
  ole32
  oleaut32
  uuid
  imm32
  psapi
  mmdevapi
  propsys
  windowsapp
  comdlg32
  shlwapi
  bcrypt
  winmm
)

if(MSVC)
  target_link_options(PiikNative PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup /MANIFEST:NO)
endif()
