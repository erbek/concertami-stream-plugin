cmake_minimum_required(VERSION 3.28)
project(concertami-stream VERSION 0.1.0 LANGUAGES CXX)

find_package(Qt6 REQUIRED COMPONENTS Core Widgets)
set(CMAKE_AUTOMOC ON)

set(OBS_SOURCE "" CACHE PATH "OBS Studio source tree matching the target installation")
set(OBS_BROWSER_HEADERS "" CACHE PATH "Directory containing the matching obs-browser browser-panel.hpp")
set(SIMDE_HEADERS "" CACHE PATH "Directory containing SIMDe headers")
set(OBS_LIBRARIES "" CACHE PATH "macOS OBS Frameworks directory or Windows OBS import libraries")
if(NOT EXISTS "${OBS_SOURCE}/libobs/obs-module.h" OR
   NOT EXISTS "${OBS_BROWSER_HEADERS}/browser-panel.hpp")
    message(FATAL_ERROR "Set OBS_SOURCE and OBS_BROWSER_HEADERS to the matching OBS SDK directories.")
endif()

set(OBS_INSTALL_PREFIX "")
set(OBS_DATA_PATH "data")
configure_file("${OBS_SOURCE}/libobs/obsconfig.h.in" "${CMAKE_CURRENT_BINARY_DIR}/obsconfig.h")

add_library(concertami-stream MODULE src/plugin.cpp)
target_compile_features(concertami-stream PRIVATE cxx_std_17)
target_include_directories(concertami-stream PRIVATE
    "${OBS_SOURCE}/libobs"
    "${OBS_SOURCE}/frontend/api"
    "${OBS_BROWSER_HEADERS}"
    "${SIMDE_HEADERS}"
    "${CMAKE_CURRENT_BINARY_DIR}"
)
target_link_libraries(concertami-stream PRIVATE Qt6::Core Qt6::Widgets)

if(APPLE)
    enable_language(OBJCXX)
    target_sources(concertami-stream PRIVATE src/native-login-mac.mm)
    set_source_files_properties(src/native-login-mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_link_options(concertami-stream PRIVATE
        "LINKER:${OBS_LIBRARIES}/libobs.framework/Versions/A/libobs"
        "LINKER:${OBS_LIBRARIES}/obs-frontend-api.dylib"
    )
    target_link_libraries(concertami-stream PRIVATE "-framework AppKit" "-framework AuthenticationServices" "-framework WebKit")
    set_target_properties(concertami-stream PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION plugin
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in"
        INSTALL_RPATH "@executable_path/../Frameworks"
    )
    install(TARGETS concertami-stream BUNDLE DESTINATION . LIBRARY DESTINATION .)
elseif(WIN32)
    target_sources(concertami-stream PRIVATE src/native-login-win.cpp)
    target_compile_options(concertami-stream PRIVATE /utf-8)
    target_link_libraries(concertami-stream PRIVATE
        "${OBS_LIBRARIES}/obs.lib"
        "${OBS_LIBRARIES}/obs-frontend-api.lib" winhttp
    )
    install(TARGETS concertami-stream RUNTIME DESTINATION concertami-stream LIBRARY DESTINATION concertami-stream)
else()
    message(FATAL_ERROR "This plugin supports macOS and Windows.")
endif()
