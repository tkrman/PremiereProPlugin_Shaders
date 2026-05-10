/**
 * GPUBackend.h
 *
 * Abstract GPU backend interface.
 * Concrete implementations: DX12Backend (Windows) and MetalBackend (macOS).
 *
 * The pipeline manager calls into this interface; it never touches
 * platform-specific GPU APIs directly.
 */

#pragma once
#include "ShaderTypes.h"
#include "SlangCompiler.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace slangfx {

// ──────────────────────────────────────────────────────────────────────────────
// Opaque GPU resource handles (indices into backend resource tables)
// ──────────────────────────────────────────────────────────────────────────────
using GPUTextureHandle  = uint32_t;
using GPUPipelineHandle = uint32_t;
constexpr uint32_t kInvalidHandle = UINT32_MAX;

// ──────────────────────────────────────────────────────────────────────────────
// Description of one GPU pipeline (one shader pass)
// ──────────────────────────────────────────────────────────────────────────────
struct GPUPipelineDesc
{
    const CompiledPass*  compiledPass;
    FramebufferFormat    outputFormat;
    uint32_t             inputWidth;
    uint32_t             inputHeight;
    uint32_t             outputWidth;
    uint32_t             outputHeight;
};

// ──────────────────────────────────────────────────────────────────────────────
// Per-frame uniform data pushed to the GPU each pass
// This mirrors the UBO / push_constant layout expected by slang-shaders.
// ──────────────────────────────────────────────────────────────────────────────
struct FrameUniforms
{
    float  mvp[16];           // Column-major 4x4 MVP (usually identity for full-screen)

    float  sourceWidth;       // Input texture dimensions
    float  sourceHeight;
    float  sourceWidthRcp;
    float  sourceHeightRcp;

    float  outputWidth;       // Output framebuffer dimensions
    float  outputHeight;
    float  outputWidthRcp;
    float  outputHeightRcp;

    float  originalWidth;     // Original video frame dimensions
    float  originalHeight;
    float  originalWidthRcp;
    float  originalHeightRcp;

    float  finalViewportWidth;
    float  finalViewportHeight;
    float  finalViewportWidthRcp;
    float  finalViewportHeightRcp;

    uint32_t frameCount;      // Accumulated frame number (for animated effects)
    uint32_t frameDirection;  // 1 = forward, 0xFFFFFFFF = rewind
    uint32_t currentSubFrame;
    uint32_t totalSubFrames;
    uint32_t rotation;

    // Dynamic #pragma parameter values (max 24 floats to keep FrameUniforms ≤ 256 bytes)
    // Packed in declaration order matching the push_constant struct in the shader.
    float  params[24];
};

// ──────────────────────────────────────────────────────────────────────────────
// Abstract GPU backend
// ──────────────────────────────────────────────────────────────────────────────
class GPUBackend
{
public:
    virtual ~GPUBackend() = default;

    // Called once at plugin startup. Returns error or empty string.
    virtual std::string Init(void* nativeDevicePtr) = 0;
    virtual void        Shutdown() = 0;

    // ── Pipeline management ───────────────────────────────────────────────────

    /** Build (or rebuild) a render pipeline for one shader pass. */
    virtual GPUPipelineHandle CreatePipeline(const GPUPipelineDesc& desc) = 0;

    /** Destroy a previously created pipeline. */
    virtual void DestroyPipeline(GPUPipelineHandle handle) = 0;

    // ── Texture management ────────────────────────────────────────────────────

    /**
     * Import a Premiere-owned frame buffer as a GPU texture.
     * nativeTexturePtr is the platform texture pointer
     * (ID3D12Resource* on DX12, MTLTexture id on Metal).
     */
    virtual GPUTextureHandle ImportTexture(void* nativeTexturePtr,
                                           uint32_t width, uint32_t height,
                                           FramebufferFormat format) = 0;

    /** Create an intermediate offscreen render target for multi-pass. */
    virtual GPUTextureHandle CreateRenderTarget(uint32_t width, uint32_t height,
                                                FramebufferFormat format) = 0;

    /** Load a LUT/texture from raw RGBA8 pixel data. */
    virtual GPUTextureHandle CreateLUTTexture(const uint8_t* pixels,
                                              uint32_t width, uint32_t height,
                                              bool generateMips) = 0;

    virtual void DestroyTexture(GPUTextureHandle handle) = 0;

    // ── Rendering ─────────────────────────────────────────────────────────────

    /**
     * Execute one full-screen pass.
     *   pipeline  – the compiled pass pipeline
     *   input     – source texture for this pass
     *   output    – render target for this pass
     *   uniforms  – frame data (sizes, framecount, pragma params)
     *   luts      – LUT textures bound in declaration order
     */
    virtual void ExecutePass(GPUPipelineHandle          pipeline,
                             GPUTextureHandle           input,
                             GPUTextureHandle           output,
                             const FrameUniforms&       uniforms,
                             const std::vector<GPUTextureHandle>& luts) = 0;

    /** Flush and wait for all GPU work to complete (used after last pass). */
    virtual void Flush() = 0;

    // ── Full-screen quad ──────────────────────────────────────────────────────

    /**
     * Helper: populate the identity MVP matrix in FrameUniforms.
     * Backends may override if projection conventions differ.
     */
    virtual void FillIdentityMVP(FrameUniforms& u)
    {
        // Column-major identity
        float id[16] = {
            1,0,0,0,
            0,1,0,0,
            0,0,1,0,
            0,0,0,1
        };
        for (int i = 0; i < 16; ++i) u.mvp[i] = id[i];
    }
};

// ──────────────────────────────────────────────────────────────────────────────
// Factory
// ──────────────────────────────────────────────────────────────────────────────
std::unique_ptr<GPUBackend> CreateGPUBackend();

} // namespace slangfx
