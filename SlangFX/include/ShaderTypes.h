/**
 * ShaderTypes.h
 *
 * Data structures that represent a parsed .slang / .slangp file.
 * These are purely in-memory POD/value types – no GPU resources live here.
 */

#pragma once
#include <string>
#include <vector>
#include <unordered_map>
#include <optional>
#include <cstdint>
#include <filesystem>

namespace slangfx {

// ──────────────────────────────────────────────────────────────────────────────
// #pragma parameter  (one line in a .slang file)
// ──────────────────────────────────────────────────────────────────────────────
struct PragmaParam
{
    std::string id;            // Identifier used in GLSL code
    std::string label;         // Human-readable name shown in Premiere controls
    float       defaultValue;
    float       minValue;
    float       maxValue;
    float       stepValue;

    // Derived convenience
    bool isToggle() const { return minValue == 0.f && maxValue == 1.f && stepValue == 1.f; }
    bool isInteger() const { return stepValue >= 1.f; }
};

// ──────────────────────────────────────────────────────────────────────────────
// Framebuffer output format as declared by "#pragma format …"
// ──────────────────────────────────────────────────────────────────────────────
enum class FramebufferFormat : uint8_t
{
    R8G8B8A8_UNORM = 0,
    R8G8B8A8_SRGB,
    R16G16B16A16_SFLOAT,
    R32G32B32A32_SFLOAT,
    A2B10G10R10_UNORM,
    // Extend as needed – see annotated_passthru.slang for the full list
};

FramebufferFormat ParseFramebufferFormat(const std::string& token);
const char*       FramebufferFormatName(FramebufferFormat fmt);

// ──────────────────────────────────────────────────────────────────────────────
// Scale type for a pass output (mirrors .slangp scale_type0 etc.)
// ──────────────────────────────────────────────────────────────────────────────
enum class ScaleType : uint8_t
{
    Source,      // relative to input framebuffer
    Viewport,    // relative to final output viewport
    Absolute,    // fixed pixel size
};

// ──────────────────────────────────────────────────────────────────────────────
// One LUT (texture) declared in a .slangp file
//   textures = "name1;name2"
//   name1 = path/to/file.png
//   name1_linear = true
//   name1_wrap_mode = "repeat"
//   name1_mipmap = false
// ──────────────────────────────────────────────────────────────────────────────
struct LUTDescriptor
{
    std::string           name;
    std::filesystem::path path;
    bool                  linearFilter = true;
    bool                  mipmaps      = false;
    std::string           wrapMode     = "clamp_to_border"; // "repeat", "clamp_to_edge"
};

// ──────────────────────────────────────────────────────────────────────────────
// One pass in a .slangp pipeline
// ──────────────────────────────────────────────────────────────────────────────
struct PassDescriptor
{
    int                   index;
    std::filesystem::path shaderPath;   // resolved absolute path to .slang
    std::string           alias;        // optional name reference

    // Sampling of the pass's input
    bool                  filterLinear = false;

    // Output scale
    ScaleType             scaleTypeX   = ScaleType::Source;
    ScaleType             scaleTypeY   = ScaleType::Source;
    float                 scaleX       = 1.f;
    float                 scaleY       = 1.f;

    // Framebuffer override (empty = per-shader default)
    std::optional<FramebufferFormat> framebufferFormat;

    // Float wrap-around from mipmap
    bool                  floatFramebuffer = false;
    bool                  srgbFramebuffer  = false;
};

// ──────────────────────────────────────────────────────────────────────────────
// One compiled / parsed .slang source file
// ──────────────────────────────────────────────────────────────────────────────
struct SlangSource
{
    std::filesystem::path  filePath;
    std::string            source;           // raw GLSL/Slang source text
    std::string            passName;         // from #pragma name
    FramebufferFormat      outputFormat = FramebufferFormat::R8G8B8A8_UNORM;
    std::vector<PragmaParam> pragmaParams;   // all #pragma parameter lines
};

// ──────────────────────────────────────────────────────────────────────────────
// Full pipeline as parsed from a .slangp preset file
// ──────────────────────────────────────────────────────────────────────────────
struct SlangPreset
{
    std::filesystem::path      presetPath;
    int                        passCount = 0;
    std::vector<PassDescriptor> passes;
    std::vector<LUTDescriptor>  textures;

    // Flat list of all unique #pragma parameters across all passes (de-duplicated)
    std::vector<PragmaParam>   allParams;

    // Per-pass parsed sources (populated after load)
    std::vector<SlangSource>   sources;
};

} // namespace slangfx
