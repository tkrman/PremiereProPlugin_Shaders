/**
 * PipelineManager.h
 *
 * Orchestrates multi-pass shader execution for one rendered frame.
 *
 * Responsibilities:
 *   - Hold compiled passes and GPU pipeline handles
 *   - Manage intermediate framebuffer textures between passes
 *   - Load LUT textures from disk and cache them
 *   - Fill FrameUniforms per pass (sizes, framecount, user params)
 *   - Run all passes in sequence via GPUBackend
 */

#pragma once
#include "ShaderTypes.h"
#include "SlangCompiler.h"
#include "GPUBackend.h"
#include <vector>
#include <unordered_map>
#include <memory>
#include <string>
#include <filesystem>

namespace slangfx {

// ──────────────────────────────────────────────────────────────────────────────
// Current user-facing parameter values (mirrors Premiere's effect params)
// Indexed to match SlangPreset::allParams order.
// ──────────────────────────────────────────────────────────────────────────────
struct ParameterSnapshot
{
    std::vector<float> values;    // one float per PragmaParam in allParams
};

// ──────────────────────────────────────────────────────────────────────────────
// Context passed to RenderFrame
// ──────────────────────────────────────────────────────────────────────────────
struct RenderContext
{
    // Input frame (GPU texture already on-device, provided by Premiere)
    void*    nativeInputTexture  = nullptr;
    uint32_t inputWidth          = 0;
    uint32_t inputHeight         = 0;

    // Output frame (GPU texture already on-device, provided by Premiere)
    void*    nativeOutputTexture = nullptr;
    uint32_t outputWidth         = 0;
    uint32_t outputHeight        = 0;

    // Frame metadata
    uint32_t frameCount          = 0;
    uint32_t frameDirection      = 1;

    // Current parameter values (keyframed, evaluated by Premiere for this frame)
    const ParameterSnapshot* params = nullptr;
};

class PipelineManager
{
public:
    explicit PipelineManager(GPUBackend* backend);
    ~PipelineManager();

    /**
     * Build or rebuild all GPU pipelines from a compiled preset.
     * Called after (re)compile or on first load.
     * Returns error string or empty.
     */
    std::string Build(const SlangPreset& preset,
                      const std::vector<CompiledPass>& compiledPasses);

    /** Destroy all pipelines and intermediate textures. */
    void Destroy();

    /**
     * Execute all shader passes for one video frame.
     * Input/output textures are managed by Premiere (imported via backend).
     * Returns error string or empty.
     */
    std::string RenderFrame(const RenderContext& ctx);

    /** True if pipelines are built and ready. */
    bool IsReady() const { return m_ready; }

private:
    // Compute output resolution for a pass given its scale descriptor
    void ComputePassResolution(const PassDescriptor& pass,
                               uint32_t srcW, uint32_t srcH,
                               uint32_t viewportW, uint32_t viewportH,
                               uint32_t& outW, uint32_t& outH) const;

    // Load all LUT textures declared in the preset
    std::string LoadLUTs(const SlangPreset& preset);

    // Fill the FrameUniforms struct for one pass
    void FillUniforms(FrameUniforms&        out,
                      const PassDescriptor& pass,
                      uint32_t              srcW,  uint32_t srcH,
                      uint32_t              outW,  uint32_t outH,
                      uint32_t              viewW, uint32_t viewH,
                      uint32_t              origW, uint32_t origH,
                      uint32_t              frameCount,
                      uint32_t              frameDirection,
                      const ParameterSnapshot* params,
                      const SlangPreset&    preset) const;

    // Pack the #pragma parameter values into FrameUniforms.params[]
    // following the order the push_constant struct declares them in the shader.
    void PackPragmaParams(FrameUniforms& u,
                          const SlangSource& src,
                          const ParameterSnapshot* snap,
                          const std::vector<PragmaParam>& allParams) const;

    GPUBackend*                    m_backend     = nullptr;
    bool                           m_ready       = false;

    // One entry per pass
    std::vector<GPUPipelineHandle> m_pipelines;

    // Intermediate render targets between passes (size = passCount - 1)
    // Index i holds the output of pass i, which is the input of pass i+1.
    std::vector<GPUTextureHandle>  m_intermediates;

    // LUT textures keyed by LUTDescriptor::name
    std::unordered_map<std::string, GPUTextureHandle> m_luts;

    // Cached preset (needed for pass descriptors during render)
    SlangPreset m_preset;
};

} // namespace slangfx
