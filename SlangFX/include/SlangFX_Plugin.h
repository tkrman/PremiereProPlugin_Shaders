/**
 * SlangFX_Plugin.h
 * 
 * Master header: Premiere Pro SDK types, forward declarations,
 * and all compile-time constants for the SlangFX plugin.
 */

#pragma once

// ──────────────────────────────────────────────────────────────────────────────
// Platform Detection
// ──────────────────────────────────────────────────────────────────────────────
#if defined(_WIN32) || defined(_WIN64)
    #define SLANGFX_WINDOWS 1
    #define WIN32_LEAN_AND_MEAN
    #define NOMINMAX
    #include <windows.h>
#elif defined(__APPLE__)
    #define SLANGFX_MACOS 1
#else
    #error "Unsupported platform. SlangFX supports Windows and macOS only."
#endif

// ──────────────────────────────────────────────────────────────────────────────
// Standard library
// ──────────────────────────────────────────────────────────────────────────────
#include <string>
#include <vector>
#include <unordered_map>
#include <memory>
#include <functional>
#include <filesystem>
#include <optional>
#include <variant>
#include <cstdint>
#include <cassert>

// ──────────────────────────────────────────────────────────────────────────────
// Adobe SDK – AE Effect API (shared between AE and Premiere for effects)
// ──────────────────────────────────────────────────────────────────────────────
#include "AEConfig.h"
#include "PrSDKTypes.h"
#include "AE_Effect.h"
#include "AE_EffectCB.h"
#include "AE_EffectCBSuites.h"
#include "AE_Macros.h"
#include "Param_Utils.h"
#include "AEFX_SuiteHandlerTemplate.h"
#include "PrSDKAESupport.h"

// ──────────────────────────────────────────────────────────────────────────────
// Premiere GPU filter API
// ──────────────────────────────────────────────────────────────────────────────
#include "PrGPUFilterModule.h"
#include "PrSDKGPUDeviceSuite.h"
#include "PrSDKGPUImageProcessingSuite.h"
#include "PrSDKMemoryManagerSuite.h"
#include "PrSDKPPixSuite.h"
#include "PrSDKPPix2Suite.h"
#include "PrSDKVideoSegmentSuite.h"
#include "PrSDKVideoSegmentProperties.h"
#include "PrSDKSequenceInfoSuite.h"

// ──────────────────────────────────────────────────────────────────────────────
// Slang compiler API
// ──────────────────────────────────────────────────────────────────────────────
#include <slang.h>
#include <slang-com-ptr.h>

// ──────────────────────────────────────────────────────────────────────────────
// Plugin Identity
// ──────────────────────────────────────────────────────────────────────────────
#define SLANGFX_PLUGIN_NAME      "SlangFX"
#define SLANGFX_PLUGIN_VERSION   0x00010000   // 1.0.0
#define SLANGFX_MATCH_NAME       "SlangFX"
#define SLANGFX_PLUGIN_CATEGORY  "SlangFX"

// ──────────────────────────────────────────────────────────────────────────────
// Parameter IDs  (Premiere uses integer indices, not strings)
// These must stay stable across versions for saved projects to load correctly.
// ──────────────────────────────────────────────────────────────────────────────
enum SlangFXParamID : int32_t
{
    // Fixed/structural parameters (always present)
    kParamID_ShaderPath   = 0,   // File path chooser
    kParamID_Reload       = 1,   // Button – force hot-reload
    kParamID_PassCount    = 2,   // Info display (read-only)

    // Dynamic Slang #pragma parameters start at this offset.
    // Each loaded shader appends its parameters sequentially.
    kParamID_DynamicBase  = 10,

    kParamID_MaxDynamic   = 256  // Hard cap: 246 user parameters
};

// ──────────────────────────────────────────────────────────────────────────────
// Maximum pass count for .slangp pipelines
// ──────────────────────────────────────────────────────────────────────────────
#define SLANGFX_MAX_PASSES  32

// ──────────────────────────────────────────────────────────────────────────────
// GPU frame buffer pixel format (RGBA 16-bit float for HDR headroom)
// ──────────────────────────────────────────────────────────────────────────────
#define SLANGFX_PIXEL_FORMAT  PrPixelFormat_VUYA_4444_32f_709

namespace slangfx {

// Forward declarations
class ShaderLoader;
class SlangCompiler;
class PipelineManager;
class ParameterBlock;
class GPUBackend;

#if SLANGFX_WINDOWS
class DX12Backend;
#elif SLANGFX_MACOS
class MetalBackend;
#endif

} // namespace slangfx
