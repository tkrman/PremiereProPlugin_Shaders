/**
 * MetalBackend.h
 *
 * Metal implementation of GPUBackend (macOS).
 * Uses Objective-C++ (.mm) for Metal API calls.
 */

#pragma once
#ifdef SLANGFX_MACOS

#include "GPUBackend.h"
#include <unordered_map>
#include <mutex>
#include <vector>

// Forward-declare Metal types (avoids pulling in heavy Metal headers in plain C++ TUs)
#ifdef __OBJC__
#   import <Metal/Metal.h>
    typedef id<MTLDevice>              MTLDeviceRef;
    typedef id<MTLCommandQueue>        MTLCommandQueueRef;
    typedef id<MTLRenderPipelineState> MTLRenderPipelineStateRef;
    typedef id<MTLTexture>             MTLTextureRef;
    typedef id<MTLBuffer>              MTLBufferRef;
    typedef id<MTLDepthStencilState>   MTLDepthStencilStateRef;
    typedef id<MTLLibrary>             MTLLibraryRef;
    typedef id<MTLFunction>            MTLFunctionRef;
#else
    typedef void* MTLDeviceRef;
    typedef void* MTLCommandQueueRef;
    typedef void* MTLRenderPipelineStateRef;
    typedef void* MTLTextureRef;
    typedef void* MTLBufferRef;
    typedef void* MTLDepthStencilStateRef;
    typedef void* MTLLibraryRef;
    typedef void* MTLFunctionRef;
#endif

namespace slangfx {

struct MetalPipeline
{
    MTLRenderPipelineStateRef pso        = nullptr;
    uint32_t                  outputWidth  = 0;
    uint32_t                  outputHeight = 0;
};

struct MetalTexture
{
    MTLTextureRef     texture   = nullptr;
    uint32_t          width     = 0;
    uint32_t          height    = 0;
    FramebufferFormat format    = FramebufferFormat::R8G8B8A8_UNORM;
    bool              isRT      = false;
    bool              imported  = false;
};

class MetalBackend final : public GPUBackend
{
public:
    MetalBackend();
    ~MetalBackend() override;

    std::string       Init(void* nativeDevicePtr) override;
    void              Shutdown() override;

    GPUPipelineHandle CreatePipeline(const GPUPipelineDesc& desc) override;
    void              DestroyPipeline(GPUPipelineHandle handle) override;

    GPUTextureHandle  ImportTexture(void* nativeTexturePtr,
                                    uint32_t width, uint32_t height,
                                    FramebufferFormat format) override;
    GPUTextureHandle  CreateRenderTarget(uint32_t width, uint32_t height,
                                         FramebufferFormat format) override;
    GPUTextureHandle  CreateLUTTexture(const uint8_t* pixels,
                                       uint32_t width, uint32_t height,
                                       bool generateMips) override;
    void              DestroyTexture(GPUTextureHandle handle) override;

    void ExecutePass(GPUPipelineHandle          pipeline,
                     GPUTextureHandle           input,
                     GPUTextureHandle           output,
                     const FrameUniforms&       uniforms,
                     const std::vector<GPUTextureHandle>& luts) override;
    void Flush() override;

private:
    unsigned int    ToMTLPixelFormat(FramebufferFormat fmt);

    MTLDeviceRef              m_device       = nullptr;
    MTLCommandQueueRef        m_cmdQueue     = nullptr;

    std::unordered_map<GPUPipelineHandle, MetalPipeline> m_pipelines;
    std::unordered_map<GPUTextureHandle,  MetalTexture>  m_textures;
    GPUPipelineHandle m_nextPipelineHandle = 1;
    GPUTextureHandle  m_nextTextureHandle  = 1;
    std::mutex        m_mutex;
    bool              m_initialized = false;
};

} // namespace slangfx
#endif // SLANGFX_MACOS
