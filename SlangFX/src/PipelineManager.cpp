/**
 * PipelineManager.cpp
 *
 * Drives multi-pass shader execution per video frame.
 */

#include "PipelineManager.h"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <cmath>

// For PNG loading of LUT textures (header-only library)
// Place stb_image.h in include/ and define the implementation in exactly one .cpp
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

namespace slangfx {

// ──────────────────────────────────────────────────────────────────────────────
PipelineManager::PipelineManager(GPUBackend* backend)
    : m_backend(backend)
{
    assert(backend);
}

PipelineManager::~PipelineManager()
{
    Destroy();
}

// ──────────────────────────────────────────────────────────────────────────────
// Build
// ──────────────────────────────────────────────────────────────────────────────
std::string PipelineManager::Build(const SlangPreset&              preset,
                                    const std::vector<CompiledPass>& compiledPasses)
{
    Destroy();
    m_preset = preset;

    if (compiledPasses.size() != preset.passes.size())
        return "Compiled pass count mismatch";

    // ── Load LUT textures ─────────────────────────────────────────────────────
    std::string err = LoadLUTs(preset);
    if (!err.empty()) return err;

    // ── Build GPU pipelines ───────────────────────────────────────────────────
    // We don't know the exact output resolution at build time (depends on frame).
    // Use placeholder 1920×1080 – pipelines that depend on size will be rebuilt
    // at first RenderFrame if dimensions differ. For DX12/Metal, the viewport
    // is stored in the pipeline; we update it dynamically via pass-specific
    // intermediate textures whose sizes are computed per frame.
    // 
    // NOTE: On most modern GPUs the viewport is set via command list state,
    //       NOT baked into the PSO, so this is safe to do once.

    constexpr uint32_t placeholderW = 1920, placeholderH = 1080;

    m_pipelines.resize(preset.passes.size(), kInvalidHandle);
    for (size_t i = 0; i < preset.passes.size(); ++i)
    {
        GPUPipelineDesc desc {};
        desc.compiledPass  = &compiledPasses[i];
        desc.outputFormat  = preset.passes[i].framebufferFormat.value_or(FramebufferFormat::R8G8B8A8_UNORM);
        desc.inputWidth    = placeholderW;
        desc.inputHeight   = placeholderH;
        desc.outputWidth   = placeholderW;
        desc.outputHeight  = placeholderH;

        m_pipelines[i] = m_backend->CreatePipeline(desc);
        if (m_pipelines[i] == kInvalidHandle)
            return "Failed to create GPU pipeline for pass " + std::to_string(i);
    }

    m_ready = true;
    return {};
}

// ──────────────────────────────────────────────────────────────────────────────
// Destroy
// ──────────────────────────────────────────────────────────────────────────────
void PipelineManager::Destroy()
{
    m_backend->Flush();

    for (auto h : m_pipelines)
        if (h != kInvalidHandle) m_backend->DestroyPipeline(h);
    m_pipelines.clear();

    for (auto h : m_intermediates)
        if (h != kInvalidHandle) m_backend->DestroyTexture(h);
    m_intermediates.clear();

    for (auto& [name, h] : m_luts)
        m_backend->DestroyTexture(h);
    m_luts.clear();

    m_ready = false;
}

// ──────────────────────────────────────────────────────────────────────────────
// RenderFrame
// ──────────────────────────────────────────────────────────────────────────────
std::string PipelineManager::RenderFrame(const RenderContext& ctx)
{
    if (!m_ready)
        return "PipelineManager not built";

    const uint32_t origW    = ctx.inputWidth;
    const uint32_t origH    = ctx.inputHeight;
    const uint32_t viewW    = ctx.outputWidth;
    const uint32_t viewH    = ctx.outputHeight;
    const int      numPasses= (int)m_preset.passes.size();

    // ── Import input/output frame textures from Premiere ──────────────────────
    GPUTextureHandle inputHandle  = m_backend->ImportTexture(
        ctx.nativeInputTexture, origW, origH,
        FramebufferFormat::R8G8B8A8_UNORM   // Premiere provides BGRA; cast as needed
    );
    GPUTextureHandle outputHandle = m_backend->ImportTexture(
        ctx.nativeOutputTexture, viewW, viewH,
        FramebufferFormat::R8G8B8A8_UNORM
    );

    // ── Build/resize intermediate render targets as needed ────────────────────
    std::vector<uint32_t> passW(numPasses), passH(numPasses);
    uint32_t prevW = origW, prevH = origH;
    for (int i = 0; i < numPasses; ++i)
    {
        ComputePassResolution(m_preset.passes[i], prevW, prevH, viewW, viewH,
                              passW[i], passH[i]);
        prevW = passW[i];
        prevH = passH[i];
    }

    // Recreate intermediates if count or sizes changed
    bool needRebuildIntermediates = (m_intermediates.size() != (size_t)std::max(0, numPasses - 1));
    if (!needRebuildIntermediates)
    {
        // TODO: compare sizes (would require caching last sizes)
        // For now, recreate if any dimension changed from prev frame
    }

    if (needRebuildIntermediates || m_intermediates.empty())
    {
        for (auto h : m_intermediates)
            m_backend->DestroyTexture(h);
        m_intermediates.clear();

        for (int i = 0; i < numPasses - 1; ++i)
        {
            auto fmt = m_preset.passes[i].framebufferFormat.value_or(FramebufferFormat::R8G8B8A8_UNORM);
            GPUTextureHandle h = m_backend->CreateRenderTarget(passW[i], passH[i], fmt);
            if (h == kInvalidHandle)
            {
                m_backend->DestroyTexture(inputHandle);
                m_backend->DestroyTexture(outputHandle);
                return "Failed to create intermediate render target for pass " + std::to_string(i);
            }
            m_intermediates.push_back(h);
        }
    }

    // ── Build ordered LUT handle list ─────────────────────────────────────────
    std::vector<GPUTextureHandle> lutHandles;
    for (auto& lut : m_preset.textures)
    {
        auto it = m_luts.find(lut.name);
        if (it != m_luts.end())
            lutHandles.push_back(it->second);
    }

    // ── Execute passes ────────────────────────────────────────────────────────
    for (int i = 0; i < numPasses; ++i)
    {
        GPUTextureHandle src = (i == 0) ? inputHandle  : m_intermediates[i - 1];
        GPUTextureHandle dst = (i == numPasses - 1) ? outputHandle : m_intermediates[i];

        uint32_t srcW = (i == 0) ? origW : passW[i - 1];
        uint32_t srcH = (i == 0) ? origH : passH[i - 1];

        FrameUniforms u {};
        m_backend->FillIdentityMVP(u);
        FillUniforms(u,
                     m_preset.passes[i],
                     srcW, srcH,
                     passW[i], passH[i],
                     viewW, viewH,
                     origW, origH,
                     ctx.frameCount, ctx.frameDirection,
                     ctx.params, m_preset);

        m_backend->ExecutePass(m_pipelines[i], src, dst, u, lutHandles);
    }

    m_backend->Flush();

    // ── Release imported frame handles (Premiere owns the memory) ────────────
    m_backend->DestroyTexture(inputHandle);
    m_backend->DestroyTexture(outputHandle);

    return {};
}

// ──────────────────────────────────────────────────────────────────────────────
// ComputePassResolution
// ──────────────────────────────────────────────────────────────────────────────
void PipelineManager::ComputePassResolution(const PassDescriptor& pass,
                                             uint32_t srcW,  uint32_t srcH,
                                             uint32_t viewW, uint32_t viewH,
                                             uint32_t& outW, uint32_t& outH) const
{
    auto resolve = [](ScaleType type, float scale,
                      uint32_t src, uint32_t viewport) -> uint32_t
    {
        uint32_t result = 0;
        switch (type)
        {
        case ScaleType::Source:   result = (uint32_t)std::max(1.f, src      * scale); break;
        case ScaleType::Viewport: result = (uint32_t)std::max(1.f, viewport * scale); break;
        case ScaleType::Absolute: result = (uint32_t)std::max(1.f, scale);            break;
        }
        return result;
    };

    outW = resolve(pass.scaleTypeX, pass.scaleX, srcW, viewW);
    outH = resolve(pass.scaleTypeY, pass.scaleY, srcH, viewH);
}

// ──────────────────────────────────────────────────────────────────────────────
// FillUniforms
// ──────────────────────────────────────────────────────────────────────────────
void PipelineManager::FillUniforms(FrameUniforms&        u,
                                    const PassDescriptor& /*pass*/,
                                    uint32_t srcW,   uint32_t srcH,
                                    uint32_t outW,   uint32_t outH,
                                    uint32_t viewW,  uint32_t viewH,
                                    uint32_t origW,  uint32_t origH,
                                    uint32_t frameCount,
                                    uint32_t frameDirection,
                                    const ParameterSnapshot* params,
                                    const SlangPreset& preset) const
{
    auto rcp = [](float v) { return v > 0.f ? 1.f / v : 0.f; };

    u.sourceWidth          = (float)srcW;
    u.sourceHeight         = (float)srcH;
    u.sourceWidthRcp       = rcp((float)srcW);
    u.sourceHeightRcp      = rcp((float)srcH);

    u.outputWidth          = (float)outW;
    u.outputHeight         = (float)outH;
    u.outputWidthRcp       = rcp((float)outW);
    u.outputHeightRcp      = rcp((float)outH);

    u.originalWidth        = (float)origW;
    u.originalHeight       = (float)origH;
    u.originalWidthRcp     = rcp((float)origW);
    u.originalHeightRcp    = rcp((float)origH);

    u.finalViewportWidth   = (float)viewW;
    u.finalViewportHeight  = (float)viewH;
    u.finalViewportWidthRcp= rcp((float)viewW);
    u.finalViewportHeightRcp=rcp((float)viewH);

    u.frameCount           = frameCount;
    u.frameDirection       = frameDirection;
    u.currentSubFrame      = 0;
    u.totalSubFrames       = 1;
    u.rotation             = 0;

    // Pack #pragma parameter values
    if (params && !preset.allParams.empty())
    {
        int slot = 0;
        for (size_t i = 0; i < preset.allParams.size() && slot < 64; ++i, ++slot)
        {
            float val = (i < params->values.size()) ? params->values[i]
                                                     : preset.allParams[i].defaultValue;
            u.params[slot] = val;
        }
    }
}

// ──────────────────────────────────────────────────────────────────────────────
// LoadLUTs
// ──────────────────────────────────────────────────────────────────────────────
std::string PipelineManager::LoadLUTs(const SlangPreset& preset)
{
    for (auto& lut : preset.textures)
    {
        if (lut.path.empty())
            continue; // name declared but path not set – skip silently

        int w, h, channels;
        unsigned char* pixels = stbi_load(
            lut.path.string().c_str(), &w, &h, &channels, 4 // force RGBA
        );
        if (!pixels)
            return "Failed to load LUT texture: " + lut.path.string() +
                   " (" + stbi_failure_reason() + ")";

        GPUTextureHandle handle = m_backend->CreateLUTTexture(
            pixels, (uint32_t)w, (uint32_t)h, lut.mipmaps
        );
        stbi_image_free(pixels);

        if (handle == kInvalidHandle)
            return "Failed to upload LUT texture: " + lut.name;

        m_luts[lut.name] = handle;
    }
    return {};
}

} // namespace slangfx
