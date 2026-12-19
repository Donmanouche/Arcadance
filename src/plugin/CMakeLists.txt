# Arcadance.clap: the plugin, its window and engine inside, its one export clap_entry.
add_library(arcadance_clap MODULE ArcadanceClap.cpp)
target_link_libraries(arcadance_clap PRIVATE arcadance_gui clap_headers midipad_warnings)
target_compile_definitions(arcadance_clap PRIVATE MIDIPAD_VERSION="${PROJECT_VERSION}")
set_target_properties(arcadance_clap PROPERTIES
    OUTPUT_NAME Arcadance PREFIX "" SUFFIX ".clap"
    CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
# The libraries inside stay hidden from the host and its other plugins.
# Never unloaded: its window's thread stays (see WindowThread).
target_link_options(arcadance_clap PRIVATE -Wl,--exclude-libs,ALL -Wl,--no-undefined -Wl,-z,nodelete)
