cmake_minimum_required(VERSION 3.22)

project(HybridStudio2 VERSION 2.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static MSVC runtime: the installer does not need to ship the VC++ redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(HEM_BUILD_TESTS "Build the HEM unit test console app" ON)

# ---------------------------------------------------------------------------
# JUCE 8.0.15 (pinned). Pass -DHEM_JUCE_DIR=<path> to use a local checkout.
# ---------------------------------------------------------------------------
set(HEM_JUCE_DIR "" CACHE PATH "Optional local JUCE 8.0.15 checkout")

if(HEM_JUCE_DIR)
    add_subdirectory(${HEM_JUCE_DIR} ${CMAKE_BINARY_DIR}/JUCE EXCLUDE_FROM_ALL)
else()
    include(FetchContent)
    FetchContent_Declare(JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG        8.0.15
        GIT_SHALLOW    TRUE)
    FetchContent_MakeAvailable(JUCE)
endif()

# ---------------------------------------------------------------------------
# Embedded faceplate (always available, no missing-file failure mode)
# ---------------------------------------------------------------------------
juce_add_binary_data(HEMAssets
    NAMESPACE HEMBinary
    HEADER_NAME HEMBinaryData.h
    SOURCES
        Assets/Faceplates/00-Blank-DAW-Template-Original-Faceplate.png)

# Steven's 3D knobs and buttons (Assets/Parts/README.md says where they come from)
juce_add_binary_data(HEMPartsArt
    NAMESPACE HEMParts
    HEADER_NAME HEMPartsData.h
    SOURCES
        Assets/Parts/layers/knob-cyan-base.png
        Assets/Parts/layers/knob-cyan-ring.png
        Assets/Parts/layers/knob-cyan-pointer.png
        Assets/Parts/layers/knob-amber-base.png
        Assets/Parts/layers/knob-amber-ring.png
        Assets/Parts/layers/knob-amber-pointer.png
        Assets/Parts/layers/square-off.png
        Assets/Parts/layers/square-on.png
        Assets/Parts/layers/power-off.png
        Assets/Parts/layers/power-on.png)

# ---------------------------------------------------------------------------
# Shared engine + IO sources. JUCE modules are INTERFACE targets that compile
# their sources into each consumer, so shared sources are added per target
# (one module compilation per executable, no duplicate symbols).
# ---------------------------------------------------------------------------
set(HEM_CORE_SOURCES
    Source/Engine/HybridEngine.cpp
    Source/Engine/Modules/ModuleRegistry.cpp
    Source/Engine/Modules/Mod01_TransientArchitect.cpp
    Source/Engine/Modules/Mod02_DynamicResonanceSuppressor.cpp
    Source/Engine/Modules/Mod03_DynamicEqEight.cpp
    Source/Engine/Modules/Mod04_MultibandDynamics.cpp
    Source/Engine/Modules/Mod05_VocalRider.cpp
    Source/Engine/Modules/Mod06_BreathMouthControl.cpp
    Source/Engine/Modules/Mod07_PlosiveControl.cpp
    Source/Engine/Modules/Mod08_SmartGate.cpp
    Source/Engine/Modules/Mod09_ClipRepair.cpp
    Source/Engine/Modules/Mod10_HumBuzzRemover.cpp
    Source/Engine/Modules/Mod11_DcSubsonicCleaner.cpp
    Source/Engine/Modules/Mod12_StereoPhaseLab.cpp
    Source/Engine/Modules/Mod13_MidSideEq.cpp
    Source/Engine/Modules/Mod14_MultibandImager.cpp
    Source/Engine/Modules/Mod15_ReferenceMatch.cpp
    Source/Engine/Modules/Mod16_DrumReplacer.cpp
    Source/Engine/Modules/Mod17_PitchFormant.cpp
    Source/Engine/Modules/Mod18_TimePitchStretch.cpp
    Source/Engine/Modules/Mod19_ConvolutionReverb.cpp
    Source/Engine/Modules/Mod20_AlgorithmicReverb.cpp
    Source/Engine/Modules/Mod21_MultitapDelay.cpp
    Source/Engine/Modules/Mod22_TapeDelay.cpp
    Source/Engine/Modules/Mod23_ChorusFlangerPhaser.cpp
    Source/Engine/Modules/Mod24_RotaryTremoloAutopan.cpp
    Source/Engine/Modules/Mod25_AmpCabinetLab.cpp
    Source/Engine/Modules/Mod26_ParallelDistortion.cpp
    Source/Engine/Modules/Mod27_Exciter.cpp
    Source/Engine/Modules/Mod28_TapeMachine.cpp
    Source/Engine/Modules/Mod29_LoudnessMeteringLab.cpp
    Source/Engine/Modules/Mod30_SpectrumSpectrogram.cpp
    Source/Engine/Modules/Mod31_DeltaMonitor.cpp
    Source/IO/SampleLoader.cpp
    Source/IO/ProjectManager.cpp
    Source/IO/WavExporter.cpp
    Source/IO/StreamingExport.cpp
    Source/IO/PresetManager.cpp
    Source/IO/ChainPresets.cpp
    Source/Engine/SunoFix/SunoFixEngine.cpp
    Source/Engine/SunoFix/SunoFixAnalysis.cpp
    Source/IO/StemExport.cpp
    Source/Engine/BeatForge/BeatForgeEngine.cpp
    Source/Engine/BeatForge/Composer.cpp
    Source/IO/AiComposer.cpp
    Source/IO/AceStepClient.cpp)

set(HEM_JUCE_MODULES
    juce::juce_audio_utils
    juce::juce_audio_processors
    juce::juce_audio_formats
    juce::juce_audio_devices
    juce::juce_dsp
    juce::juce_gui_extra
    juce::juce_opengl)

set(HEM_COMMON_DEFS
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_STRICT_REFCOUNTEDPOINTER=1
    JUCE_MODAL_LOOPS_PERMITTED=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_USE_MP3AUDIOFORMAT=1)

# ---------------------------------------------------------------------------
# Application
# ---------------------------------------------------------------------------
juce_add_gui_app(HybridStudio
    PRODUCT_NAME "Hybrid Studio 2.0"
    COMPANY_NAME "Hybrid Elite Mafia"
    COMPANY_COPYRIGHT "Copyright (c) 2026 Steven Reliford / Hybrid Elite Mafia. All rights reserved."
    BUNDLE_ID com.hybridelitemafia.studiosuite
    VERSION ${PROJECT_VERSION}
    ICON_BIG   ${CMAKE_CURRENT_SOURCE_DIR}/Assets/Icon/HEM-Icon-1024.png
    ICON_SMALL ${CMAKE_CURRENT_SOURCE_DIR}/Assets/Icon/HEM-Icon-1024.png
    MICROPHONE_PERMISSION_ENABLED TRUE)

target_sources(HybridStudio PRIVATE
    ${HEM_CORE_SOURCES}
    Source/Main.cpp
    Source/UI/HEMLookAndFeel.cpp
    Source/UI/PartsArt.cpp
    Source/UI/AnalysisHub.cpp
    Source/UI/Visualizers.cpp
    Source/UI/Overlays.cpp
    Source/UI/Pages.cpp
    Source/UI/ModuleEditor.cpp
    Source/UI/SunoFixEditor.cpp
    Source/UI/BeatForgePage.cpp
    Source/UI/SongForgePage.cpp
    Source/UI/MainComponent.cpp)

target_include_directories(HybridStudio PRIVATE Source)
target_compile_definitions(HybridStudio PRIVATE ${HEM_COMMON_DEFS} HEM_VERSION_STRING="${PROJECT_VERSION}")
target_link_libraries(HybridStudio
    PRIVATE
        HEMAssets
        HEMPartsArt
        ${HEM_JUCE_MODULES}
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

# Copy the full faceplate library beside the executable for the module editors.
add_custom_command(TARGET HybridStudio POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/Assets/Faceplates
            $<TARGET_FILE_DIR:HybridStudio>/Assets/Faceplates
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/Assets/Manual
            $<TARGET_FILE_DIR:HybridStudio>/Manual)

# ---------------------------------------------------------------------------
# Unit tests (console app, runs headless in CI)
# ---------------------------------------------------------------------------
if(HEM_BUILD_TESTS)
    juce_add_console_app(HEMTests PRODUCT_NAME "HEMTests")
    target_sources(HEMTests PRIVATE ${HEM_CORE_SOURCES} Tests/TestMain.cpp Tests/EngineTests.cpp Tests/ModuleTests.cpp
        Tests/RenderTests.cpp Tests/SunoFixTests.cpp Tests/BeatForgeTests.cpp Tests/SongForgeTests.cpp Tests/StreamingTests.cpp Source/UI/ModuleEditor.cpp Source/UI/HEMLookAndFeel.cpp Source/UI/PartsArt.cpp Source/UI/Overlays.cpp)
    target_include_directories(HEMTests PRIVATE Source)
    target_compile_definitions(HEMTests PRIVATE ${HEM_COMMON_DEFS} JUCE_UNIT_TESTS=1 HEM_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(HEMTests
        PRIVATE
            HEMPartsArt
            ${HEM_JUCE_MODULES}
        PUBLIC
            juce::juce_recommended_config_flags
            juce::juce_recommended_warning_flags)
    if(MSVC)
        # Windows gives the main thread 1 MB of stack; some tests keep whole patterns / repair buffers on it
        target_link_options(HEMTests PRIVATE /STACK:16777216)
    endif()
    enable_testing()
    add_test(NAME HEMTests COMMAND HEMTests)
endif()

# ---------------------------------------------------------------------------
# Install layout (consumed by Installer/HEMStudioSuite.iss and CPack ZIP)
# ---------------------------------------------------------------------------
install(TARGETS HybridStudio RUNTIME DESTINATION . BUNDLE DESTINATION .)
install(DIRECTORY Assets/Faceplates DESTINATION Assets)
install(DIRECTORY Assets/Manual/ DESTINATION Manual)

set(CPACK_PACKAGE_NAME "HybridStudio2")
set(CPACK_PACKAGE_VENDOR "Hybrid Elite Mafia")
set(CPACK_GENERATOR "ZIP")
include(CPack)
