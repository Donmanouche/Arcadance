# Platform glue (SDL3 input, RtMidi output, real-time thread), shared by the
# app and its tests.
add_library(midipad_platform STATIC
    GamepadInput.cpp
    MidiOutput.cpp
    Runtime.cpp
    VirMidi.cpp
)
target_include_directories(midipad_platform PUBLIC .)
target_link_libraries(midipad_platform
    PUBLIC midipad::core SDL3::SDL3 rtmidi
    PRIVATE midipad_warnings Ableton::Link)
# Link's headers are third-party code: no warnings from them.
get_target_property(MIDIPAD_LINK_INCLUDES Ableton::Link INTERFACE_INCLUDE_DIRECTORIES)
set_target_properties(Ableton::Link PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${MIDIPAD_LINK_INCLUDES}")

include(${PROJECT_SOURCE_DIR}/cmake/EmbedFile.cmake)
set(MIDIPAD_FONT_SOURCE ${CMAKE_CURRENT_BINARY_DIR}/RobotoMedium.cpp)
midipad_embed_file(${imgui_SOURCE_DIR}/misc/fonts/Roboto-Medium.ttf ${MIDIPAD_FONT_SOURCE} kRobotoMedium)
set(MIDIPAD_FONT_BOLD_SOURCE ${CMAKE_CURRENT_BINARY_DIR}/RobotoBold.cpp)
midipad_embed_file(${PROJECT_SOURCE_DIR}/assets/fonts/Roboto-Bold.ttf ${MIDIPAD_FONT_BOLD_SOURCE} kRobotoBold)
set(MIDIPAD_FONT_CONDENSED_SOURCE ${CMAKE_CURRENT_BINARY_DIR}/RobotoCondensedBold.cpp)
midipad_embed_file(${PROJECT_SOURCE_DIR}/assets/fonts/RobotoCondensed-Bold.ttf ${MIDIPAD_FONT_CONDENSED_SOURCE} kRobotoCondensedBold)

# The window, for the application and the plugin.
add_library(arcadance_gui STATIC
    gui/GuiApp.cpp
    gui/MappingEditor.cpp
    gui/PerformanceView.cpp
    gui/ExternalDrag.cpp
    ${MIDIPAD_FONT_SOURCE}
    ${MIDIPAD_FONT_BOLD_SOURCE}
    ${MIDIPAD_FONT_CONDENSED_SOURCE}
)
target_link_libraries(arcadance_gui PUBLIC midipad_platform imgui PRIVATE midipad_warnings)
target_compile_definitions(arcadance_gui PRIVATE MIDIPAD_VERSION="${PROJECT_VERSION}")
# Dragging a clip out of the window into a DAW: the system's drag and drop,
# Wayland's and X11's (SDL only receives drops). Without them, not offered.
if(UNIX AND NOT APPLE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(ARCADANCE_WAYLAND_CLIENT QUIET IMPORTED_TARGET wayland-client)
        pkg_check_modules(ARCADANCE_X11 QUIET IMPORTED_TARGET x11)
    endif()
    if(ARCADANCE_WAYLAND_CLIENT_FOUND)
        target_link_libraries(arcadance_gui PRIVATE PkgConfig::ARCADANCE_WAYLAND_CLIENT)
        target_compile_definitions(arcadance_gui PRIVATE ARCADANCE_WAYLAND)
    endif()
    if(ARCADANCE_X11_FOUND)
        target_link_libraries(arcadance_gui PRIVATE PkgConfig::ARCADANCE_X11)
        target_compile_definitions(arcadance_gui PRIVATE ARCADANCE_X11)
    endif()
endif()

add_executable(arcadance main.cpp Headless.cpp)
target_link_libraries(arcadance PRIVATE arcadance_gui midipad_warnings)
target_compile_definitions(arcadance PRIVATE MIDIPAD_VERSION="${PROJECT_VERSION}")
