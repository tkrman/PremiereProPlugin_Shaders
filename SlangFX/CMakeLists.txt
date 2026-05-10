cmake_minimum_required(VERSION 3.24)
project(SlangFX VERSION 1.0.0 LANGUAGES CXX)

# ──────────────────────────────────────────────────────────────────────────────
# Language standard
# ──────────────────────────────────────────────────────────────────────────────
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# ──────────────────────────────────────────────────────────────────────────────
# Required external paths – override on command line or via CMakePresets.json
# ──────────────────────────────────────────────────────────────────────────────

# Adobe Premiere Pro SDK root – set to the "Examples" subdirectory of the SDK.
# Default points to the known local copy; override with -DPREMIERE_SDK_ROOT=...
set(PREMIERE_SDK_ROOT
    "C:/Users/Tucker/Downloads/Premiere Pro 22.0 C++ SDK/Premiere Pro 22.0 C++ SDK/Examples"
    CACHE PATH "Path to the Premiere Pro SDK 'Examples' directory")

# After Effects SDK root – required for PF_InData, AE_Effect.h, Param_Utils.h etc.
# Premiere GPU effects share the AE parameter/effect-control system.
set(AE_SDK_ROOT
    "C:/Users/Tucker/Downloads/October2021_AfterEffectsSDK_Windows/AfterEffectsSDK/Examples"
    CACHE PATH "Path to the After Effects SDK 'Examples' directory")

# Slang SDK root – defaults to the bundled SDK in external/slang
set(SLANG_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/slang" CACHE PATH "Path to the Slang SDK root directory")

# stb_image.h is already placed in include/ – no separate path needed

if(NOT EXISTS "${AE_SDK_ROOT}/Headers/AE_Effect.h")
    message(FATAL_ERROR
        "After Effects SDK not found at: ${AE_SDK_ROOT}\n"
        "Expected: ${AE_SDK_ROOT}/Headers/AE_Effect.h\n"
        "Set -DAE_SDK_ROOT=<path to AE SDK>/Examples")
endif()
message(STATUS "Using After Effects SDK: ${AE_SDK_ROOT}")

if(NOT EXISTS "${PREMIERE_SDK_ROOT}/Headers/PrSDKEffect.h")
    message(FATAL_ERROR
        "Premiere Pro SDK not found at: ${PREMIERE_SDK_ROOT}\n"
        "Expected: ${PREMIERE_SDK_ROOT}/Headers/PrSDKEffect.h\n"
        "Set -DPREMIERE_SDK_ROOT=<path to SDK>/Examples")
endif()
message(STATUS "Using Premiere Pro SDK: ${PREMIERE_SDK_ROOT}")

if(NOT EXISTS "${SLANG_SDK_ROOT}/include/slang.h")
    message(FATAL_ERROR
        "Slang SDK not found at: ${SLANG_SDK_ROOT}\n"
        "Expected: ${SLANG_SDK_ROOT}/include/slang.h")
endif()
message(STATUS "Using Slang SDK: ${SLANG_SDK_ROOT}")

# ──────────────────────────────────────────────────────────────────────────────
# Platform detection
# ──────────────────────────────────────────────────────────────────────────────
if(WIN32)
    set(SLANGFX_WINDOWS TRUE)
    add_compile_definitions(SLANGFX_WINDOWS=1)
elseif(APPLE)
    set(SLANGFX_MACOS TRUE)
    add_compile_definitions(SLANGFX_MACOS=1)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 17)
else()
    message(FATAL_ERROR "Unsupported platform – only Windows and macOS are supported.")
endif()

# ──────────────────────────────────────────────────────────────────────────────
# Premiere SDK – include dirs
# Effects plugins are pure MODULE exports; no Premiere import lib is needed.
# Set PREMIERE_SDK_ROOT to the "Examples" subfolder of the SDK download.
# ──────────────────────────────────────────────────────────────────────────────
set(PREMIERE_SDK_INCLUDE
    ${PREMIERE_SDK_ROOT}/Headers
    ${PREMIERE_SDK_ROOT}/Headers/PrGPU
    ${PREMIERE_SDK_ROOT}/Headers/PrGPU/KernelSupport
    ${PREMIERE_SDK_ROOT}/Projects/GPUVideoFilter/Utils
)

set(AE_SDK_INCLUDE
    ${AE_SDK_ROOT}/Headers
    ${AE_SDK_ROOT}/Util
)

# ──────────────────────────────────────────────────────────────────────────────
# Slang SDK
# ──────────────────────────────────────────────────────────────────────────────
set(SLANG_INCLUDE ${SLANG_SDK_ROOT}/include)

if(SLANGFX_WINDOWS)
    set(SLANG_LIB ${SLANG_SDK_ROOT}/lib/slang.lib)
    set(SLANG_DLL ${SLANG_SDK_ROOT}/bin/slang.dll)
elseif(SLANGFX_MACOS)
    set(SLANG_LIB ${SLANG_SDK_ROOT}/lib/libslang.dylib)
endif()

# ──────────────────────────────────────────────────────────────────────────────
# Source files
# ──────────────────────────────────────────────────────────────────────────────
set(SLANGFX_SOURCES
    src/SlangFX_Main.cpp
    src/ShaderLoader.cpp
    src/SlangCompiler.cpp
    src/PipelineManager.cpp
)

set(SLANGFX_HEADERS
    include/SlangFX_Plugin.h
    include/ShaderTypes.h
    include/ShaderLoader.h
    include/SlangCompiler.h
    include/GPUBackend.h
    include/PipelineManager.h
    include/stb_image.h
)

# Platform-specific GPU backend
if(SLANGFX_WINDOWS)
    list(APPEND SLANGFX_SOURCES
        gpu/dx12/DX12Backend.cpp
    )
    list(APPEND SLANGFX_HEADERS
        gpu/dx12/DX12Backend.h
    )
elseif(SLANGFX_MACOS)
    list(APPEND SLANGFX_SOURCES
        gpu/metal/MetalBackend.mm
    )
    list(APPEND SLANGFX_HEADERS
        gpu/metal/MetalBackend.h
    )
endif()

# ──────────────────────────────────────────────────────────────────────────────
# Plugin target
# ──────────────────────────────────────────────────────────────────────────────

# ──────────────────────────────────────────────────────────────────────────────
# PiPL resource compilation (Windows only)
# ──────────────────────────────────────────────────────────────────────────────
if(SLANGFX_WINDOWS)
    set(PIPLTOOL "${AE_SDK_ROOT}/Resources/PiPLtool.exe")
    set(PIPL_R   "${CMAKE_CURRENT_SOURCE_DIR}/resources/SlangFX.r")
    set(PIPL_RR  "${CMAKE_CURRENT_BINARY_DIR}/SlangFX.rr")
    set(PIPL_RCP "${CMAKE_CURRENT_SOURCE_DIR}/resources/SlangFX_PiPL.rcp")
    set(PIPL_RC  "${CMAKE_CURRENT_SOURCE_DIR}/resources/SlangFX.rc")

    # Step 1: C-preprocess the .r file (cmd /c needed for > redirect in MSBuild)
    add_custom_command(
        OUTPUT "${PIPL_RR}"
        COMMAND cmd /c "cl /nologo /D PRWIN_ENV /I \"${AE_SDK_ROOT}/Headers\" /I \"${AE_SDK_ROOT}/Resources\" /EP \"${PIPL_R}\" > \"${PIPL_RR}\""
        DEPENDS "${PIPL_R}"
        COMMENT "Preprocessing SlangFX.r"
    )

    # Step 2: Convert to .rcp using PiPLtool from the AE SDK
    add_custom_command(
        OUTPUT "${PIPL_RCP}"
        COMMAND "${PIPLTOOL}" "${PIPL_RR}" "${PIPL_RCP}"
        DEPENDS "${PIPL_RR}"
        COMMENT "Converting PiPL SlangFX.rr -> SlangFX_PiPL.rcp"
    )

    add_custom_target(SlangFX_PiPL DEPENDS "${PIPL_RCP}")
    list(APPEND SLANGFX_SOURCES "${PIPL_RC}")
endif()


add_library(SlangFX MODULE ${SLANGFX_SOURCES} ${SLANGFX_HEADERS})

# Link CRT statically so the plugin has no MSVC runtime dependency on the target machine
set_property(TARGET SlangFX PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(SLANGFX_WINDOWS)
    add_dependencies(SlangFX SlangFX_PiPL)
    set_source_files_properties("${PIPL_RC}" PROPERTIES
        COMPILE_FLAGS "/I \"${CMAKE_CURRENT_SOURCE_DIR}/resources\""
        OBJECT_DEPENDS "${PIPL_RCP}"
    )
endif()

# Premiere expects a .prm extension on Windows, .bundle on macOS
if(SLANGFX_WINDOWS)
    set_target_properties(SlangFX PROPERTIES
        SUFFIX ".prm"
        PREFIX ""
    )
elseif(SLANGFX_MACOS)
    set_target_properties(SlangFX PROPERTIES
        BUNDLE TRUE
        BUNDLE_EXTENSION "plugin"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resources/Info.plist.in"
    )
endif()

# ──────────────────────────────────────────────────────────────────────────────
# Include directories
# ──────────────────────────────────────────────────────────────────────────────
target_include_directories(SlangFX PRIVATE
    include
    ${PREMIERE_SDK_INCLUDE}
    ${AE_SDK_INCLUDE}
    ${SLANG_INCLUDE}
)

if(SLANGFX_WINDOWS)
    target_include_directories(SlangFX PRIVATE gpu/dx12)
elseif(SLANGFX_MACOS)
    target_include_directories(SlangFX PRIVATE gpu/metal)
endif()

# ──────────────────────────────────────────────────────────────────────────────
# Compile options
# ──────────────────────────────────────────────────────────────────────────────
if(SLANGFX_WINDOWS)
    target_compile_options(SlangFX PRIVATE
        /W4 /WX- /MP             # Warnings, multi-process build
        /fp:fast                 # Fast floating point
        /Oi                      # Intrinsic functions
        /arch:AVX2               # AVX2 instruction set (optional)
        /EHa                     # Async (SEH) exception handling so catch(...) catches AV/GPF
        /DWIN32_LEAN_AND_MEAN
        /DNOMINMAX
        $<$<CONFIG:Release>:/O2 /GL>
        $<$<CONFIG:Debug>:/Od /Zi /RTC1>
    )
    target_link_options(SlangFX PRIVATE
        $<$<CONFIG:Release>:/LTCG>
    )
elseif(SLANGFX_MACOS)
    target_compile_options(SlangFX PRIVATE
        -Wall -Wextra
        -ffast-math
        $<$<CONFIG:Release>:-O3>
        $<$<CONFIG:Debug>:-O0 -g>
    )
    target_compile_options(SlangFX PRIVATE
        $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>
    )
endif()

# ──────────────────────────────────────────────────────────────────────────────
# Link libraries
# ──────────────────────────────────────────────────────────────────────────────
target_link_libraries(SlangFX PRIVATE ${SLANG_LIB})

if(SLANGFX_WINDOWS)
    target_link_libraries(SlangFX PRIVATE
        d3d12
        dxgi
        d3dcompiler
        dxguid
        delayimp   # required for /DELAYLOAD
    )
    # Delay-load slang.dll so DllMain can pre-load it from the plugin directory
    target_link_options(SlangFX PRIVATE "/DELAYLOAD:slang.dll")
elseif(SLANGFX_MACOS)
    target_link_libraries(SlangFX PRIVATE
        "-framework Metal"
        "-framework Foundation"
        "-framework QuartzCore"
    )
endif()

# ──────────────────────────────────────────────────────────────────────────────
# Post-build: copy slang.dll next to the plugin (Windows only)
# ──────────────────────────────────────────────────────────────────────────────
if(SLANGFX_WINDOWS)
    add_custom_command(TARGET SlangFX POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${SLANG_DLL}"
            "$<TARGET_FILE_DIR:SlangFX>/slang.dll"
        COMMENT "Copying slang.dll to output directory"
    )
endif()

# ──────────────────────────────────────────────────────────────────────────────
# Install rules
# ──────────────────────────────────────────────────────────────────────────────
if(SLANGFX_WINDOWS)
    # Default Premiere plug-ins folder
    set(PREMIERE_PLUGINS_DIR
        "C:/Program Files/Adobe/Common/Plug-ins/7.0/MediaCore"
        CACHE PATH "Premiere Pro plug-ins directory")

    install(TARGETS SlangFX DESTINATION "${PREMIERE_PLUGINS_DIR}")
    install(FILES "${SLANG_DLL}" DESTINATION "${PREMIERE_PLUGINS_DIR}")

elseif(SLANGFX_MACOS)
    set(PREMIERE_PLUGINS_DIR
        "/Library/Application Support/Adobe/Common/Plug-ins/7.0/MediaCore"
        CACHE PATH "Premiere Pro plug-ins directory")

    install(TARGETS SlangFX BUNDLE DESTINATION "${PREMIERE_PLUGINS_DIR}")
    install(FILES "${SLANG_LIB}" DESTINATION "${PREMIERE_PLUGINS_DIR}")
endif()
