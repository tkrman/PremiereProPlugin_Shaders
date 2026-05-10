/**
 * MetalBackend.mm
 *
 * Metal GPU backend for macOS.
 * Compiled as Objective-C++ by CMake when targeting macOS.
 *
 * The Slang compiler emits MSL source text.
 * We compile it at runtime via MTLDevice newLibraryWithSource:options:error:.
 *
 * Pipeline layout (matches slang-shaders UBO/push_constant layout):
 *   vertex buffer [0]  – quad positions + UVs
 *   vertex buffer [1]  – FrameUniforms struct (bound as constant buffer)
 *   texture [0]        – Source input
 *   texture [1..N]     – LUT textures
 *   sampler [0]        – point clamp
 *   sampler [1]        – linear clamp
 */

#ifdef SLANGFX_MACOS
#include "MetalBackend.h"

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <cassert>
#include <cstring>

// MTLPixelFormat values used in this file (numeric values from Metal headers)
// Listed here so the file compiles cleanly without importing MTLPixelFormat.h
// in a non-ObjC context.
static constexpr unsigned int kMTLPixelFormatRGBA8Unorm     = 70;
static constexpr unsigned int kMTLPixelFormatRGBA8Unorm_sRGB= 71;
static constexpr unsigned int kMTLPixelFormatRGBA16Float    = 115;
static constexpr unsigned int kMTLPixelFormatRGBA32Float    = 125;
static constexpr unsigned int kMTLPixelFormatRGB10A2Unorm   = 90;

namespace slangfx {

// Full-screen quad vertices: position.xyzw + uv.xy
struct QuadVertex { float x,y,z,w,u,v; };
static const QuadVertex kQuad[4] = {
    { -1.f,  1.f, 0.f, 1.f, 0.f, 0.f },
    {  1.f,  1.f, 0.f, 1.f, 1.f, 0.f },
    { -1.f, -1.f, 0.f, 1.f, 0.f, 1.f },
    {  1.f, -1.f, 0.f, 1.f, 1.f, 1.f },
};

MetalBackend::MetalBackend()  = default;
MetalBackend::~MetalBackend() { Shutdown(); }

// ──────────────────────────────────────────────────────────────────────────────
std::string MetalBackend::Init(void* nativeDevicePtr)
{
    if (!nativeDevicePtr)
        return "MetalBackend: null MTLDevice pointer";

    m_device   = (__bridge id<MTLDevice>)nativeDevicePtr;
    m_cmdQueue = [m_device newCommandQueue];
    if (!m_cmdQueue)
        return "MetalBackend: failed to create command queue";

    m_initialized = true;
    return {};
}

// ──────────────────────────────────────────────────────────────────────────────
void MetalBackend::Shutdown()
{
    if (!m_initialized) return;
    m_pipelines.clear();
    m_textures.clear();
    m_cmdQueue  = nullptr;
    m_device    = nullptr;
    m_initialized = false;
}

// ──────────────────────────────────────────────────────────────────────────────
GPUPipelineHandle MetalBackend::CreatePipeline(const GPUPipelineDesc& desc)
{
    std::lock_guard<std::mutex> lk(m_mutex);

    // ── Compile vertex MSL ────────────────────────────────────────────────────
    auto compileLib = [&](const std::vector<uint8_t>& mslBytes) -> id<MTLLibrary>
    {
        // MSL from Slang is UTF-8 source text
        std::string msl(mslBytes.begin(), mslBytes.end());
        NSString* src = [NSString stringWithUTF8String:msl.c_str()];
        NSError*  err = nil;
        id<MTLLibrary> lib = [m_device newLibraryWithSource:src options:nil error:&err];
        if (!lib)
        {
            NSLog(@"SlangFX Metal compile error: %@", err.localizedDescription);
        }
        return lib;
    };

    id<MTLLibrary> vsLib = compileLib(desc.compiledPass->vertex.bytecode);
    id<MTLLibrary> fsLib = compileLib(desc.compiledPass->fragment.bytecode);
    if (!vsLib || !fsLib)
        return kInvalidHandle;

    id<MTLFunction> vsFunc = [vsLib  newFunctionWithName:@"main0"];
    id<MTLFunction> fsFunc = [fsLib  newFunctionWithName:@"main0"];
    if (!vsFunc || !fsFunc)
        return kInvalidHandle;

    // ── Vertex descriptor ─────────────────────────────────────────────────────
    MTLVertexDescriptor* vtxDesc = [MTLVertexDescriptor new];
    // Attribute 0: position (float4)
    vtxDesc.attributes[0].format      = MTLVertexFormatFloat4;
    vtxDesc.attributes[0].offset      = 0;
    vtxDesc.attributes[0].bufferIndex = 0;
    // Attribute 1: texcoord (float2)
    vtxDesc.attributes[1].format      = MTLVertexFormatFloat2;
    vtxDesc.attributes[1].offset      = 16;
    vtxDesc.attributes[1].bufferIndex = 0;
    vtxDesc.layouts[0].stride         = sizeof(QuadVertex);
    vtxDesc.layouts[0].stepFunction   = MTLVertexStepFunctionPerVertex;

    // ── Render pipeline descriptor ────────────────────────────────────────────
    MTLRenderPipelineDescriptor* psoDesc = [MTLRenderPipelineDescriptor new];
    psoDesc.vertexFunction                 = vsFunc;
    psoDesc.fragmentFunction               = fsFunc;
    psoDesc.vertexDescriptor               = vtxDesc;
    psoDesc.colorAttachments[0].pixelFormat = (MTLPixelFormat)ToMTLPixelFormat(desc.outputFormat);

    NSError* psoErr = nil;
    id<MTLRenderPipelineState> pso =
        [m_device newRenderPipelineStateWithDescriptor:psoDesc error:&psoErr];
    if (!pso)
    {
        NSLog(@"SlangFX PSO error: %@", psoErr.localizedDescription);
        return kInvalidHandle;
    }

    MetalPipeline mp;
    mp.pso          = pso;
    mp.outputWidth  = desc.outputWidth;
    mp.outputHeight = desc.outputHeight;

    GPUPipelineHandle h = m_nextPipelineHandle++;
    m_pipelines[h] = std::move(mp);
    return h;
}

// ──────────────────────────────────────────────────────────────────────────────
void MetalBackend::DestroyPipeline(GPUPipelineHandle handle)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    Flush();
    m_pipelines.erase(handle);
}

// ──────────────────────────────────────────────────────────────────────────────
GPUTextureHandle MetalBackend::ImportTexture(void* nativePtr,
                                              uint32_t width, uint32_t height,
                                              FramebufferFormat format)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    MetalTexture mt;
    mt.texture  = (__bridge id<MTLTexture>)nativePtr;
    mt.width    = width;
    mt.height   = height;
    mt.format   = format;
    mt.imported = true;
    GPUTextureHandle h = m_nextTextureHandle++;
    m_textures[h] = std::move(mt);
    return h;
}

// ──────────────────────────────────────────────────────────────────────────────
GPUTextureHandle MetalBackend::CreateRenderTarget(uint32_t width, uint32_t height,
                                                   FramebufferFormat format)
{
    std::lock_guard<std::mutex> lk(m_mutex);

    MTLTextureDescriptor* desc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:(MTLPixelFormat)ToMTLPixelFormat(format)
                                     width:width
                                    height:height
                                 mipmapped:NO];
    desc.usage          = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    desc.storageMode    = MTLStorageModePrivate;

    id<MTLTexture> tex = [m_device newTextureWithDescriptor:desc];
    if (!tex) return kInvalidHandle;

    MetalTexture mt;
    mt.texture = tex;
    mt.width   = width;
    mt.height  = height;
    mt.format  = format;
    mt.isRT    = true;
    GPUTextureHandle h = m_nextTextureHandle++;
    m_textures[h] = std::move(mt);
    return h;
}

// ──────────────────────────────────────────────────────────────────────────────
GPUTextureHandle MetalBackend::CreateLUTTexture(const uint8_t* pixels,
                                                 uint32_t width, uint32_t height,
                                                 bool /*generateMips*/)
{
    std::lock_guard<std::mutex> lk(m_mutex);

    MTLTextureDescriptor* desc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                     width:width
                                    height:height
                                 mipmapped:NO];
    desc.usage       = MTLTextureUsageShaderRead;
    desc.storageMode = MTLStorageModeManaged;

    id<MTLTexture> tex = [m_device newTextureWithDescriptor:desc];
    if (!tex) return kInvalidHandle;

    MTLRegion region = MTLRegionMake2D(0, 0, width, height);
    [tex replaceRegion:region
           mipmapLevel:0
             withBytes:pixels
           bytesPerRow:width * 4];

    MetalTexture mt;
    mt.texture = tex;
    mt.width   = width;
    mt.height  = height;
    mt.format  = FramebufferFormat::R8G8B8A8_UNORM;
    GPUTextureHandle h = m_nextTextureHandle++;
    m_textures[h] = std::move(mt);
    return h;
}

// ──────────────────────────────────────────────────────────────────────────────
void MetalBackend::DestroyTexture(GPUTextureHandle handle)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    Flush();
    m_textures.erase(handle);
}

// ──────────────────────────────────────────────────────────────────────────────
void MetalBackend::ExecutePass(GPUPipelineHandle           pipelineHandle,
                                GPUTextureHandle            inputHandle,
                                GPUTextureHandle            outputHandle,
                                const FrameUniforms&        uniforms,
                                const std::vector<GPUTextureHandle>& luts)
{
    auto& pipeline = m_pipelines.at(pipelineHandle);
    auto& inputTex = m_textures.at(inputHandle);
    auto& outputTex= m_textures.at(outputHandle);

    // ── Render pass descriptor ────────────────────────────────────────────────
    MTLRenderPassDescriptor* rpDesc = [MTLRenderPassDescriptor renderPassDescriptor];
    rpDesc.colorAttachments[0].texture     = outputTex.texture;
    rpDesc.colorAttachments[0].loadAction  = MTLLoadActionClear;
    rpDesc.colorAttachments[0].storeAction = MTLStoreActionStore;
    rpDesc.colorAttachments[0].clearColor  = MTLClearColorMake(0, 0, 0, 1);

    // ── Command buffer ────────────────────────────────────────────────────────
    id<MTLCommandBuffer> cmdBuf = [m_cmdQueue commandBuffer];
    id<MTLRenderCommandEncoder> enc =
        [cmdBuf renderCommandEncoderWithDescriptor:rpDesc];

    [enc setRenderPipelineState:pipeline.pso];

    // Quad vertex buffer
    const NSUInteger quadSize = sizeof(kQuad);
    id<MTLBuffer> quadBuf = [m_device newBufferWithBytes:kQuad
                                                   length:quadSize
                                                  options:MTLResourceStorageModeShared];
    [enc setVertexBuffer:quadBuf offset:0 atIndex:0];

    // FrameUniforms as vertex/fragment constant buffer (binding 1)
    [enc setVertexBytes:&uniforms  length:sizeof(uniforms) atIndex:1];
    [enc setFragmentBytes:&uniforms length:sizeof(uniforms) atIndex:1];

    // Source texture at index 0
    [enc setFragmentTexture:inputTex.texture atIndex:0];

    // LUT textures starting at index 1
    for (size_t i = 0; i < luts.size(); ++i)
    {
        auto& lut = m_textures.at(luts[i]);
        [enc setFragmentTexture:lut.texture atIndex:(NSUInteger)(i + 1)];
    }

    // Samplers: point at 0, linear at 1
    MTLSamplerDescriptor* spDesc = [MTLSamplerDescriptor new];
    spDesc.minFilter = MTLSamplerMinMagFilterNearest;
    spDesc.magFilter = MTLSamplerMinMagFilterNearest;
    id<MTLSamplerState> samplerPoint = [m_device newSamplerStateWithDescriptor:spDesc];

    spDesc.minFilter = MTLSamplerMinMagFilterLinear;
    spDesc.magFilter = MTLSamplerMinMagFilterLinear;
    id<MTLSamplerState> samplerLinear = [m_device newSamplerStateWithDescriptor:spDesc];

    [enc setFragmentSamplerState:samplerPoint  atIndex:0];
    [enc setFragmentSamplerState:samplerLinear atIndex:1];

    // Viewport
    MTLViewport vp = { 0, 0, (double)pipeline.outputWidth, (double)pipeline.outputHeight, 0, 1 };
    [enc setViewport:vp];

    // Draw quad (triangle strip, 4 verts)
    [enc drawPrimitives:MTLPrimitiveTypeTriangleStrip
            vertexStart:0
            vertexCount:4];

    [enc endEncoding];
    [cmdBuf commit];
}

// ──────────────────────────────────────────────────────────────────────────────
void MetalBackend::Flush()
{
    if (!m_cmdQueue) return;
    id<MTLCommandBuffer> cmdBuf = [m_cmdQueue commandBuffer];
    [cmdBuf commit];
    [cmdBuf waitUntilCompleted];
}

// ──────────────────────────────────────────────────────────────────────────────
unsigned int MetalBackend::ToMTLPixelFormat(FramebufferFormat fmt)
{
    switch (fmt)
    {
    case FramebufferFormat::R16G16B16A16_SFLOAT: return kMTLPixelFormatRGBA16Float;
    case FramebufferFormat::R32G32B32A32_SFLOAT: return kMTLPixelFormatRGBA32Float;
    case FramebufferFormat::R8G8B8A8_SRGB:       return kMTLPixelFormatRGBA8Unorm_sRGB;
    case FramebufferFormat::A2B10G10R10_UNORM:    return kMTLPixelFormatRGB10A2Unorm;
    default:                                       return kMTLPixelFormatRGBA8Unorm;
    }
}

// ──────────────────────────────────────────────────────────────────────────────
// Factory
// ──────────────────────────────────────────────────────────────────────────────
std::unique_ptr<GPUBackend> CreateGPUBackend()
{
    return std::make_unique<MetalBackend>();
}

} // namespace slangfx
#endif // SLANGFX_MACOS
