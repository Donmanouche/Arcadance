# Third-party libraries are fetched at configure time so every platform builds
# against the same pinned versions.
include(FetchContent)

FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(nlohmann_json)

if(MIDIPAD_BUILD_TESTS AND MIDIPAD_TESTS_PRESENT)
    FetchContent_Declare(doctest
        GIT_REPOSITORY https://github.com/doctest/doctest.git
        GIT_TAG v2.4.12
        GIT_SHALLOW TRUE)
    FetchContent_MakeAvailable(doctest)
endif()

if(MIDIPAD_BUILD_APP)
    set(SDL_SHARED OFF CACHE BOOL "" FORCE)
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3
        GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
        GIT_TAG release-3.4.8
        GIT_SHALLOW TRUE
        SYSTEM)

    set(RTMIDI_BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
    set(RTMIDI_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(RTMIDI_TARGETNAME_UNINSTALL "rtmidi_uninstall" CACHE STRING "" FORCE)
    FetchContent_Declare(rtmidi
        GIT_REPOSITORY https://github.com/thestk/rtmidi.git
        GIT_TAG 6.0.0
        GIT_SHALLOW TRUE
        SYSTEM)

    FetchContent_Declare(imgui
        GIT_REPOSITORY https://github.com/ocornut/imgui.git
        GIT_TAG v1.92.9b
        GIT_SHALLOW TRUE)

    FetchContent_MakeAvailable(SDL3 rtmidi imgui)

    # Ableton Link (GPL v2 or later): tempo, beat and phase shared with the
    # DAW and other apps on the local network. Header-only, with asio.
    FetchContent_Declare(link
        GIT_REPOSITORY https://github.com/Ableton/link.git
        GIT_TAG Link-4.1
        GIT_SHALLOW TRUE
        GIT_SUBMODULES "modules/asio-standalone")
    FetchContent_GetProperties(link)
    if(NOT link_POPULATED)
        FetchContent_Populate(link)
    endif()
    # Its config sets CMAKE_CXX_STANDARD to 17 for everyone: keep ours.
    set(MIDIPAD_CXX_STANDARD ${CMAKE_CXX_STANDARD})
    include(${link_SOURCE_DIR}/AbletonLinkConfig.cmake)
    set(CMAKE_CXX_STANDARD ${MIDIPAD_CXX_STANDARD})

    # CLAP (MIT): the plugin format's headers.
    if(MIDIPAD_BUILD_CLAP)
        FetchContent_Declare(clap
            GIT_REPOSITORY https://github.com/free-audio/clap.git
            GIT_TAG 1.2.7
            GIT_SHALLOW TRUE)
        FetchContent_GetProperties(clap)
        if(NOT clap_POPULATED)
            FetchContent_Populate(clap)
        endif()
        add_library(clap_headers INTERFACE)
        target_include_directories(clap_headers SYSTEM INTERFACE ${clap_SOURCE_DIR}/include)
    endif()

    # Dear ImGui has no CMake project: build it with its SDL3 backends.
    add_library(imgui STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
        ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp
        ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp)
    target_include_directories(imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
    target_compile_definitions(imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
    target_link_libraries(imgui PUBLIC SDL3::SDL3)
endif()
