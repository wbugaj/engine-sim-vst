include(FetchContent)

# The plugin's patch mechanism is .mr script compilation, so the script
# interpreter is not optional here. That target only exists when
# PIRANHA_ENABLED is ON, and a plugin built without it could never load an
# engine -- so fail at configure time with an actionable message rather than
# either a confusing "target not found" error or a plugin that builds and
# then cannot do anything.
if (NOT PIRANHA_ENABLED)
    message(FATAL_ERROR
        "BUILD_PLUGIN=ON requires PIRANHA_ENABLED=ON: the plugin loads .mr "
        "engine scripts through engine-sim-script-interpreter. Re-run cmake "
        "with -DPIRANHA_ENABLED=ON.")
endif ()

# JUCE is fetched rather than vendored: it is ~500 MB of submodule that only
# this optional target needs. Override FETCHCONTENT_BASE_DIR to share one clone
# between build directories, or set JUCE_DIR to use a local install offline.
if (DEFINED JUCE_DIR)
    add_subdirectory(${JUCE_DIR} juce EXCLUDE_FROM_ALL)
else ()
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG        8.0.15
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(JUCE)
endif ()

juce_add_plugin(EngineSimVST
    # The root project() call does not set PROJECT_VERSION, and JUCE's CMake
    # support requires one or the other; pin an explicit plugin version here
    # rather than versioning the whole engine-sim project.
    VERSION                   0.1.0
    PLUGIN_MANUFACTURER_CODE  EsVs
    PLUGIN_CODE               EsV1
    FORMATS                   AU VST3 Standalone
    PRODUCT_NAME              "Engine Sim"
    COMPANY_NAME              "engine-sim"
    IS_SYNTH                  TRUE
    NEEDS_MIDI_INPUT          TRUE
    NEEDS_MIDI_OUTPUT         FALSE
    IS_MIDI_EFFECT            FALSE
    EDITOR_WANTS_KEYBOARD_FOCUS FALSE
    # Installs the built bundle into ~/Library/Audio/Plug-Ins/ (outside the
    # repo) after every build, so a local DAW picks it up without a manual
    # copy step.
    COPY_PLUGIN_AFTER_BUILD   TRUE)

target_sources(EngineSimVST PRIVATE
    source/PluginProcessor.cpp
    source/PluginProcessor.h
    source/Parameters.h
    source/EngineVoice.cpp
    source/EngineVoice.h
    source/EngineLoader.cpp
    source/EngineLoader.h)

target_compile_features(EngineSimVST PRIVATE cxx_std_17)

target_compile_definitions(EngineSimVST PUBLIC
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    # No editor of its own yet; Phase 3 replaces this with a real UI.
    JUCE_DISPLAY_SPLASH_SCREEN=0)

target_link_libraries(EngineSimVST PRIVATE
    engine-sim
    engine-sim-headless
    engine-sim-script-interpreter
    juce::juce_audio_utils
    PUBLIC
    juce::juce_recommended_config_flags
    juce::juce_recommended_lto_flags)
