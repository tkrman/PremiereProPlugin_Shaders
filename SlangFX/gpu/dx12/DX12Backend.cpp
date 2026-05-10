/**
 * DX12Backend.cpp
 *
 * DirectX 12 GPU backend.
 *
 * Pipeline layout:
 *   Root Signature:
 *     [0] 32-bit constants  – FrameUniforms (sizeof/4 DWORDs, max 64 per D3D12 spec)
 *     [1] Descriptor table  – SRV(Source) + SRV(LUT0..N)
 *
 * One full-screen triangle-strip quad, NDC space.
 */

#include "DX12Backend.h"
#ifdef SLANGFX_WINDOWS

// Disable d3dx12 features that require a newer d3d12.h than the installed SDK
#define D3DX12_NO_STATE_OBJECT_HELPERS
#define D3DX12_NO_CHECK_FEATURE_SUPPORT_CLASS
// Work around Windows SDK 10.0.26100.0 typos (ALIGNEMNT vs ALIGNMENT)
#ifndef D3D12_TIGHT_ALIGNMENT_MIN_COMMITTED_RESOURCE_ALIGNMENT
#define D3D12_TIGHT_ALIGNMENT_MIN_COMMITTED_RESOURCE_ALIGNMENT  4096
#endif
#ifndef D3D12_TIGHT_ALIGNMENT_MIN_PLACED_RESOURCE_ALIGNMENT
#define D3D12_TIGHT_ALIGNMENT_MIN_PLACED_RESOURCE_ALIGNMENT     8
#endif
// D3D12_SERIALIZED_ROOT_SIGNATURE_DESC added in newer SDK — stub if missing
#ifndef __ID3D12RootSignature_INTERFACE_DEFINED__
struct D3D12_SERIALIZED_ROOT_SIGNATURE_DESC { void* pSerialized; SIZE_T SizeInBytes; };
#endif
#include "d3dx12.h"
#include <stdexcept>
#include <cassert>
#include <array>
#include <cstring>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")

namespace slangfx {

// ──────────────────────────────────────────────────────────────────────────────
// Full-screen quad vertices  (position.xyzw, uv.xy)
// ──────────────────────────────────────────────────────────────────────────────
struct QuadVertex { float x,y,z,w, u,v; };
static const QuadVertex kQuadVerts[4] = {
    { -1.f,  1.f, 0.f, 1.f,   0.f, 0.f },
    {  1.f,  1.f, 0.f, 1.f,   1.f, 0.f },
    { -1.f, -1.f, 0.f, 1.f,   0.f, 1.f },
    {  1.f, -1.f, 0.f, 1.f,   1.f, 1.f },
};

// ──────────────────────────────────────────────────────────────────────────────
// Constructor / Destructor
// ──────────────────────────────────────────────────────────────────────────────
DX12Backend::DX12Backend()  = default;
DX12Backend::~DX12Backend() { Shutdown(); }

// ──────────────────────────────────────────────────────────────────────────────
// Init
// ──────────────────────────────────────────────────────────────────────────────
std::string DX12Backend::Init(void* /*nativeDevicePtr*/)
{
  try {
    // The pointer from Premiere in CUDA mode is a CUdevice (int), not an
    // ID3D12Device*. Always enumerate DXGI adapters and create our own device.
    ComPtr<IDXGIFactory4> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return "CreateDXGIFactory1 failed";

    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) { adapter.Reset(); continue; }
        hr = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                               IID_PPV_ARGS(&m_device));
        if (SUCCEEDED(hr)) break;
        m_device.Reset();
        adapter.Reset();
    }
    if (!m_device) return "D3D12CreateDevice failed on all adapters";

    // ── Command queue ─────────────────────────────────────────────────────────
    D3D12_COMMAND_QUEUE_DESC qDesc = {};
    qDesc.Type  = D3D12_COMMAND_LIST_TYPE_DIRECT;
    qDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    hr = m_device->CreateCommandQueue(&qDesc, IID_PPV_ARGS(&m_cmdQueue));
    if (FAILED(hr)) return "CreateCommandQueue failed";

    hr = m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                           IID_PPV_ARGS(&m_cmdAlloc));
    if (FAILED(hr)) return "CreateCommandAllocator failed";

    hr = m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                      m_cmdAlloc.Get(), nullptr,
                                      IID_PPV_ARGS(&m_cmdList));
    if (FAILED(hr)) return "CreateCommandList failed";
    m_cmdList->Close(); // will be reset before first use

    // ── Fence ─────────────────────────────────────────────────────────────────
    hr = m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence));
    if (FAILED(hr)) return "CreateFence failed";
    m_fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
    if (!m_fenceEvent) return "CreateEvent failed";

    // ── Descriptor heaps ──────────────────────────────────────────────────────
    D3D12_DESCRIPTOR_HEAP_DESC srvHeapDesc = {};
    srvHeapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srvHeapDesc.NumDescriptors = kSRVHeapSize;
    srvHeapDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = m_device->CreateDescriptorHeap(&srvHeapDesc, IID_PPV_ARGS(&m_srvHeap));
    if (FAILED(hr)) return "CreateDescriptorHeap (SRV) failed";

    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc = {};
    rtvHeapDesc.Type           = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtvHeapDesc.NumDescriptors = kRTVHeapSize;
    rtvHeapDesc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hr = m_device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&m_rtvHeap));
    if (FAILED(hr)) return "CreateDescriptorHeap (RTV) failed";

    m_srvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_rtvDescriptorSize = m_device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    // ── Full-screen quad vertex buffer ────────────────────────────────────────
    UploadBuffer(m_quadVB.GetAddressOf(), kQuadVerts, sizeof(kQuadVerts));
    m_quadVBView.BufferLocation = m_quadVB->GetGPUVirtualAddress();
    m_quadVBView.StrideInBytes  = sizeof(QuadVertex);
    m_quadVBView.SizeInBytes    = sizeof(kQuadVerts);

    m_initialized = true;
    return {};
  }
  catch (...) { return "DX12Backend::Init threw an exception"; }
}

// ──────────────────────────────────────────────────────────────────────────────
// Shutdown
// ──────────────────────────────────────────────────────────────────────────────
void DX12Backend::Shutdown()
{
    if (!m_initialized) return;
    WaitForGPU();
    if (m_fenceEvent) { CloseHandle(m_fenceEvent); m_fenceEvent = nullptr; }
    m_pipelines.clear();
    m_textures.clear();
    m_initialized = false;
}

// ──────────────────────────────────────────────────────────────────────────────
// CreatePipeline
// ──────────────────────────────────────────────────────────────────────────────
GPUPipelineHandle DX12Backend::CreatePipeline(const GPUPipelineDesc& desc)
{
    std::lock_guard<std::mutex> lk(m_mutex);

    DX12Pipeline p;
    p.outputWidth  = desc.outputWidth;
    p.outputHeight = desc.outputHeight;
    p.viewport     = { 0.f, 0.f, (float)desc.outputWidth, (float)desc.outputHeight, 0.f, 1.f };
    p.scissor      = { 0, 0, (LONG)desc.outputWidth, (LONG)desc.outputHeight };

    // Root signature supports up to kMaxLUTs extra SRVs
    p.rootSig = BuildRootSignature(kMaxLUTs);

    // ── PSO ───────────────────────────────────────────────────────────────────
    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc = {};
    psoDesc.pRootSignature = p.rootSig.Get();

    // Vertex shader
    psoDesc.VS.pShaderBytecode = desc.compiledPass->vertex.bytecode.data();
    psoDesc.VS.BytecodeLength  = desc.compiledPass->vertex.bytecode.size();

    // Pixel shader
    psoDesc.PS.pShaderBytecode = desc.compiledPass->fragment.bytecode.data();
    psoDesc.PS.BytecodeLength  = desc.compiledPass->fragment.bytecode.size();

    // Input layout: Position (FLOAT4) + TexCoord (FLOAT2)
    static const D3D12_INPUT_ELEMENT_DESC inputLayout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0,  0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 16, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };
    psoDesc.InputLayout = { inputLayout, 2 };

    psoDesc.PrimitiveTopologyType        = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    psoDesc.NumRenderTargets             = 1;
    psoDesc.RTVFormats[0]                = ToDXGIFormat(desc.outputFormat);
    psoDesc.SampleDesc.Count             = 1;
    psoDesc.SampleMask                   = UINT_MAX;
    psoDesc.RasterizerState              = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    psoDesc.BlendState                   = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    psoDesc.DepthStencilState.DepthEnable = FALSE;

    HRESULT hr = m_device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&p.pso));
    if (FAILED(hr))
        return kInvalidHandle;

    GPUPipelineHandle handle = m_nextPipelineHandle++;
    m_pipelines[handle] = std::move(p);
    return handle;
}

// ──────────────────────────────────────────────────────────────────────────────
// DestroyPipeline
// ──────────────────────────────────────────────────────────────────────────────
void DX12Backend::DestroyPipeline(GPUPipelineHandle handle)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    WaitForGPU();
    m_pipelines.erase(handle);
}

// ──────────────────────────────────────────────────────────────────────────────
// ImportTexture
// ──────────────────────────────────────────────────────────────────────────────
GPUTextureHandle DX12Backend::ImportTexture(void* nativePtr,
                                             uint32_t width, uint32_t height,
                                             FramebufferFormat format)
{
    std::lock_guard<std::mutex> lk(m_mutex);

    DX12Texture tex;
    tex.resource = static_cast<ID3D12Resource*>(nativePtr);
    tex.width    = width;
    tex.height   = height;
    tex.format   = format;
    tex.imported = true;
    AllocSRV(tex);

    GPUTextureHandle handle = m_nextTextureHandle++;
    m_textures[handle] = std::move(tex);
    return handle;
}

// ──────────────────────────────────────────────────────────────────────────────
// CreateRenderTarget
// ──────────────────────────────────────────────────────────────────────────────
GPUTextureHandle DX12Backend::CreateRenderTarget(uint32_t width, uint32_t height,
                                                  FramebufferFormat format)
{
    std::lock_guard<std::mutex> lk(m_mutex);

    D3D12_RESOURCE_DESC resDesc = CD3DX12_RESOURCE_DESC::Tex2D(
        ToDXGIFormat(format), width, height,
        1, 1, 1, 0,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET
    );

    D3D12_CLEAR_VALUE clearVal = {};
    clearVal.Format   = ToDXGIFormat(format);
    clearVal.Color[3] = 1.f;

    ComPtr<ID3D12Resource> res;
    CD3DX12_HEAP_PROPERTIES heapProp(D3D12_HEAP_TYPE_DEFAULT);
    HRESULT hr = m_device->CreateCommittedResource(
        &heapProp, D3D12_HEAP_FLAG_NONE,
        &resDesc, D3D12_RESOURCE_STATE_RENDER_TARGET,
        &clearVal, IID_PPV_ARGS(&res)
    );
    if (FAILED(hr)) return kInvalidHandle;

    DX12Texture tex;
    tex.resource       = std::move(res);
    tex.width          = width;
    tex.height         = height;
    tex.format         = format;
    tex.isRenderTarget = true;
    AllocSRV(tex);
    AllocRTV(tex);

    GPUTextureHandle handle = m_nextTextureHandle++;
    m_textures[handle] = std::move(tex);
    return handle;
}

// ──────────────────────────────────────────────────────────────────────────────
// CreateLUTTexture
// ──────────────────────────────────────────────────────────────────────────────
GPUTextureHandle DX12Backend::CreateLUTTexture(const uint8_t* pixels,
                                                uint32_t width, uint32_t height,
                                                bool /*generateMips*/)
{
    std::lock_guard<std::mutex> lk(m_mutex);

    D3D12_RESOURCE_DESC resDesc = CD3DX12_RESOURCE_DESC::Tex2D(
        DXGI_FORMAT_R8G8B8A8_UNORM, width, height
    );

    ComPtr<ID3D12Resource> res;
    CD3DX12_HEAP_PROPERTIES heapProp(D3D12_HEAP_TYPE_DEFAULT);
    HRESULT hr = m_device->CreateCommittedResource(
        &heapProp, D3D12_HEAP_FLAG_NONE,
        &resDesc, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_PPV_ARGS(&res)
    );
    if (FAILED(hr)) return kInvalidHandle;

    // Upload via staging buffer
    const uint64_t rowPitch   = (uint64_t)width * 4;
    const uint64_t uploadSize = rowPitch * height;

    ComPtr<ID3D12Resource> uploadBuf;
    CD3DX12_HEAP_PROPERTIES uploadHeap(D3D12_HEAP_TYPE_UPLOAD);
    CD3DX12_RESOURCE_DESC uploadDesc = CD3DX12_RESOURCE_DESC::Buffer(uploadSize);
    m_device->CreateCommittedResource(
        &uploadHeap, D3D12_HEAP_FLAG_NONE,
        &uploadDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr, IID_PPV_ARGS(&uploadBuf)
    );

    void* mapped = nullptr;
    uploadBuf->Map(0, nullptr, &mapped);
    memcpy(mapped, pixels, (size_t)uploadSize);
    uploadBuf->Unmap(0, nullptr);

    m_cmdAlloc->Reset();
    m_cmdList->Reset(m_cmdAlloc.Get(), nullptr);

    D3D12_TEXTURE_COPY_LOCATION dst = {};
    dst.pResource        = res.Get();
    dst.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION src = {};
    src.pResource                            = uploadBuf.Get();
    src.Type                                 = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint.Footprint.Format     = DXGI_FORMAT_R8G8B8A8_UNORM;
    src.PlacedFootprint.Footprint.Width      = width;
    src.PlacedFootprint.Footprint.Height     = height;
    src.PlacedFootprint.Footprint.Depth      = 1;
    src.PlacedFootprint.Footprint.RowPitch   = (UINT)rowPitch;

    m_cmdList->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

    CD3DX12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::Transition(
        res.Get(),
        D3D12_RESOURCE_STATE_COPY_DEST,
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
    );
    m_cmdList->ResourceBarrier(1, &barrier);
    m_cmdList->Close();
    ID3D12CommandList* lists[] = { m_cmdList.Get() };
    m_cmdQueue->ExecuteCommandLists(1, lists);
    WaitForGPU();

    DX12Texture tex;
    tex.resource = std::move(res);
    tex.width    = width;
    tex.height   = height;
    tex.format   = FramebufferFormat::R8G8B8A8_UNORM;
    AllocSRV(tex);

    GPUTextureHandle handle = m_nextTextureHandle++;
    m_textures[handle] = std::move(tex);
    return handle;
}

// ──────────────────────────────────────────────────────────────────────────────
// DestroyTexture
// ──────────────────────────────────────────────────────────────────────────────
void DX12Backend::DestroyTexture(GPUTextureHandle handle)
{
    std::lock_guard<std::mutex> lk(m_mutex);
    WaitForGPU();
    m_textures.erase(handle);
}

// ──────────────────────────────────────────────────────────────────────────────
// ExecutePass
// ──────────────────────────────────────────────────────────────────────────────
void DX12Backend::ExecutePass(GPUPipelineHandle          pipelineHandle,
                               GPUTextureHandle           inputHandle,
                               GPUTextureHandle           outputHandle,
                               const FrameUniforms&       uniforms,
                               const std::vector<GPUTextureHandle>& luts)
{
    auto& pipeline = m_pipelines.at(pipelineHandle);
    auto& inputTex = m_textures.at(inputHandle);
    auto& outputTex= m_textures.at(outputHandle);

    m_cmdAlloc->Reset();
    m_cmdList->Reset(m_cmdAlloc.Get(), pipeline.pso.Get());

    // ── Barriers: input → SRV, output → RTV ──────────────────────────────────
    std::array<CD3DX12_RESOURCE_BARRIER, 2> barriers = {
        CD3DX12_RESOURCE_BARRIER::Transition(inputTex.resource.Get(),
            D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
        CD3DX12_RESOURCE_BARRIER::Transition(outputTex.resource.Get(),
            D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_RENDER_TARGET),
    };
    m_cmdList->ResourceBarrier((UINT)barriers.size(), barriers.data());

    // ── Set descriptor heap ───────────────────────────────────────────────────
    ID3D12DescriptorHeap* heaps[] = { m_srvHeap.Get() };
    m_cmdList->SetDescriptorHeaps(1, heaps);

    // ── Root signature ────────────────────────────────────────────────────────
    m_cmdList->SetGraphicsRootSignature(pipeline.rootSig.Get());

    // Root param 0: 32-bit push constants (FrameUniforms)
    static_assert(sizeof(FrameUniforms) <= 256, "FrameUniforms exceeds 256 bytes");
    m_cmdList->SetGraphicsRoot32BitConstants(
        0,
        sizeof(FrameUniforms) / sizeof(uint32_t),
        &uniforms,
        0
    );

    // Root param 1: SRV descriptor table – Source input at slot 0
    m_cmdList->SetGraphicsRootDescriptorTable(1, inputTex.srvGPU);

    // ── Render target ─────────────────────────────────────────────────────────
    m_cmdList->OMSetRenderTargets(1, &outputTex.rtvCPU, FALSE, nullptr);

    float clearColor[4] = { 0.f, 0.f, 0.f, 1.f };
    m_cmdList->ClearRenderTargetView(outputTex.rtvCPU, clearColor, 0, nullptr);

    // ── Viewport & scissor ────────────────────────────────────────────────────
    m_cmdList->RSSetViewports(1, &pipeline.viewport);
    m_cmdList->RSSetScissorRects(1, &pipeline.scissor);

    // ── Draw quad ─────────────────────────────────────────────────────────────
    m_cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_cmdList->IASetVertexBuffers(0, 1, &m_quadVBView);
    m_cmdList->DrawInstanced(4, 1, 0, 0);

    // ── Barriers: restore to COMMON ───────────────────────────────────────────
    std::array<CD3DX12_RESOURCE_BARRIER, 2> postBarriers = {
        CD3DX12_RESOURCE_BARRIER::Transition(inputTex.resource.Get(),
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COMMON),
        CD3DX12_RESOURCE_BARRIER::Transition(outputTex.resource.Get(),
            D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON),
    };
    m_cmdList->ResourceBarrier((UINT)postBarriers.size(), postBarriers.data());

    m_cmdList->Close();
    ID3D12CommandList* lists[] = { m_cmdList.Get() };
    m_cmdQueue->ExecuteCommandLists(1, lists);
}

// ──────────────────────────────────────────────────────────────────────────────
// Flush
// ──────────────────────────────────────────────────────────────────────────────
void DX12Backend::Flush()
{
    WaitForGPU();
}

// ──────────────────────────────────────────────────────────────────────────────
// BuildRootSignature
// ──────────────────────────────────────────────────────────────────────────────
ComPtr<ID3D12RootSignature> DX12Backend::BuildRootSignature(uint32_t numLUTs)
{
    // Param 0: 32-bit constants for FrameUniforms (max 64 DWORDs = 256 bytes)
    CD3DX12_ROOT_PARAMETER1 params[2] = {};
    params[0].InitAsConstants(sizeof(FrameUniforms) / sizeof(uint32_t), 0, 0,
                               D3D12_SHADER_VISIBILITY_ALL);

    // Param 1: Descriptor table – Source (b0) + LUT0..N (b1..bN) as SRVs
    uint32_t numSRVs = 1 + numLUTs;
    std::vector<CD3DX12_DESCRIPTOR_RANGE1> ranges(numSRVs);
    for (uint32_t i = 0; i < numSRVs; ++i)
        ranges[i].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, i, 0);
    params[1].InitAsDescriptorTable((UINT)ranges.size(), ranges.data(),
                                     D3D12_SHADER_VISIBILITY_PIXEL);

    // Static sampler for both linear and point sampling
    std::array<D3D12_STATIC_SAMPLER_DESC, 2> samplers = {};
    // s0 – nearest
    samplers[0].Filter           = D3D12_FILTER_MIN_MAG_MIP_POINT;
    samplers[0].AddressU         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressV         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].AddressW         = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samplers[0].ShaderRegister   = 0;
    samplers[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    // s1 – linear
    samplers[1]                  = samplers[0];
    samplers[1].Filter           = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samplers[1].ShaderRegister   = 1;

    CD3DX12_VERSIONED_ROOT_SIGNATURE_DESC rootSigDesc(
        2, params, (UINT)samplers.size(), samplers.data(),
        D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
    );

    ComPtr<ID3DBlob> blob, errBlob;
    D3DX12SerializeVersionedRootSignature(&rootSigDesc,
        D3D_ROOT_SIGNATURE_VERSION_1_1, &blob, &errBlob);

    ComPtr<ID3D12RootSignature> rootSig;
    m_device->CreateRootSignature(0, blob->GetBufferPointer(),
                                   blob->GetBufferSize(), IID_PPV_ARGS(&rootSig));
    return rootSig;
}

// ──────────────────────────────────────────────────────────────────────────────
// ToDXGIFormat
// ──────────────────────────────────────────────────────────────────────────────
DXGI_FORMAT DX12Backend::ToDXGIFormat(FramebufferFormat fmt)
{
    switch (fmt)
    {
    case FramebufferFormat::R16G16B16A16_SFLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case FramebufferFormat::R32G32B32A32_SFLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
    case FramebufferFormat::R8G8B8A8_SRGB:       return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    case FramebufferFormat::A2B10G10R10_UNORM:    return DXGI_FORMAT_R10G10B10A2_UNORM;
    default:                                       return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

// ──────────────────────────────────────────────────────────────────────────────
// AllocSRV
// ──────────────────────────────────────────────────────────────────────────────
void DX12Backend::AllocSRV(DX12Texture& tex)
{
    uint32_t slot = m_nextSRVSlot++;
    tex.srvCPU = CD3DX12_CPU_DESCRIPTOR_HANDLE(
        m_srvHeap->GetCPUDescriptorHandleForHeapStart(),
        (INT)slot, m_srvDescriptorSize
    );
    tex.srvGPU = CD3DX12_GPU_DESCRIPTOR_HANDLE(
        m_srvHeap->GetGPUDescriptorHandleForHeapStart(),
        (INT)slot, m_srvDescriptorSize
    );
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
    srvDesc.Format                        = ToDXGIFormat(tex.format);
    srvDesc.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping       = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels           = 1;
    m_device->CreateShaderResourceView(tex.resource.Get(), &srvDesc, tex.srvCPU);
}

// ──────────────────────────────────────────────────────────────────────────────
// AllocRTV
// ──────────────────────────────────────────────────────────────────────────────
void DX12Backend::AllocRTV(DX12Texture& tex)
{
    uint32_t slot = m_nextRTVSlot++;
    tex.rtvCPU = CD3DX12_CPU_DESCRIPTOR_HANDLE(
        m_rtvHeap->GetCPUDescriptorHandleForHeapStart(),
        (INT)slot, m_rtvDescriptorSize
    );
    D3D12_RENDER_TARGET_VIEW_DESC rtvDesc = {};
    rtvDesc.Format        = ToDXGIFormat(tex.format);
    rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    m_device->CreateRenderTargetView(tex.resource.Get(), &rtvDesc, tex.rtvCPU);
}

// ──────────────────────────────────────────────────────────────────────────────
// WaitForGPU
// ──────────────────────────────────────────────────────────────────────────────
void DX12Backend::WaitForGPU()
{
    m_fenceValue++;
    m_cmdQueue->Signal(m_fence.Get(), m_fenceValue);
    if (m_fence->GetCompletedValue() < m_fenceValue)
    {
        m_fence->SetEventOnCompletion(m_fenceValue, m_fenceEvent);
        WaitForSingleObjectEx(m_fenceEvent, INFINITE, FALSE);
    }
}

// ──────────────────────────────────────────────────────────────────────────────
// UploadBuffer
// ──────────────────────────────────────────────────────────────────────────────
void DX12Backend::UploadBuffer(ID3D12Resource** outBuf, const void* data, size_t bytes)
{
    CD3DX12_HEAP_PROPERTIES heapProp(D3D12_HEAP_TYPE_UPLOAD);
    CD3DX12_RESOURCE_DESC   bufDesc = CD3DX12_RESOURCE_DESC::Buffer(bytes);

    ComPtr<ID3D12Resource> buf;
    m_device->CreateCommittedResource(
        &heapProp, D3D12_HEAP_FLAG_NONE,
        &bufDesc, D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr, IID_PPV_ARGS(&buf)
    );
    void* mapped = nullptr;
    buf->Map(0, nullptr, &mapped);
    memcpy(mapped, data, bytes);
    buf->Unmap(0, nullptr);
    *outBuf = buf.Detach();
}

// ──────────────────────────────────────────────────────────────────────────────
// Factory
// ──────────────────────────────────────────────────────────────────────────────
std::unique_ptr<GPUBackend> CreateGPUBackend()
{
    return std::make_unique<DX12Backend>();
}

} // namespace slangfx
#endif // SLANGFX_WINDOWS
