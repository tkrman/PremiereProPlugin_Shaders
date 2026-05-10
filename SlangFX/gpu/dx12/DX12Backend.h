/**
 * DX12Backend.h
 *
 * DirectX 12 implementation of GPUBackend.
 * Used on Windows with Premiere Pro's DX12 GPU frame processing path.
 */

#pragma once
#ifdef SLANGFX_WINDOWS

#include "GPUBackend.h"
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <unordered_map>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace slangfx {

// ──────────────────────────────────────────────────────────────────────────────
// Internal pipeline state stored per GPUPipelineHandle
// ──────────────────────────────────────────────────────────────────────────────
struct DX12Pipeline
{
    ComPtr<ID3D12PipelineState>   pso;
    ComPtr<ID3D12RootSignature>   rootSig;
    D3D12_VIEWPORT                viewport;
    D3D12_RECT                    scissor;
    uint32_t                      outputWidth;
    uint32_t                      outputHeight;
};

// ──────────────────────────────────────────────────────────────────────────────
// Internal texture stored per GPUTextureHandle
// ──────────────────────────────────────────────────────────────────────────────
struct DX12Texture
{
    ComPtr<ID3D12Resource>        resource;
    D3D12_CPU_DESCRIPTOR_HANDLE   srvCPU {};
    D3D12_GPU_DESCRIPTOR_HANDLE   srvGPU {};
    D3D12_CPU_DESCRIPTOR_HANDLE   rtvCPU {};
    uint32_t                      width  = 0;
    uint32_t                      height = 0;
    FramebufferFormat             format = FramebufferFormat::R8G8B8A8_UNORM;
    bool                          isRenderTarget = false;
    bool                          imported       = false; // Owned by Premiere
};

// ──────────────────────────────────────────────────────────────────────────────
// DX12 constants
// ──────────────────────────────────────────────────────────────────────────────
constexpr uint32_t kSRVHeapSize  = 1024;
constexpr uint32_t kRTVHeapSize  = 128;
constexpr uint32_t kMaxLUTs      = 8;

class DX12Backend final : public GPUBackend
{
public:
    DX12Backend();
    ~DX12Backend() override;

    // GPUBackend interface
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

    void              ExecutePass(GPUPipelineHandle          pipeline,
                                  GPUTextureHandle           input,
                                  GPUTextureHandle           output,
                                  const FrameUniforms&       uniforms,
                                  const std::vector<GPUTextureHandle>& luts) override;
    void              Flush() override;

private:
    // ── Helpers ───────────────────────────────────────────────────────────────
    ComPtr<ID3D12RootSignature> BuildRootSignature(uint32_t numLUTs);
    DXGI_FORMAT                 ToDXGIFormat(FramebufferFormat fmt);
    void                        AllocSRV(DX12Texture& tex);
    void                        AllocRTV(DX12Texture& tex);
    void                        WaitForGPU();
    void                        UploadBuffer(ID3D12Resource** outBuf,
                                             const void* data, size_t bytes);

    // ── Device & command infrastructure ─────────────────────────────────────
    ComPtr<ID3D12Device>              m_device;
    ComPtr<ID3D12CommandQueue>        m_cmdQueue;
    ComPtr<ID3D12CommandAllocator>    m_cmdAlloc;
    ComPtr<ID3D12GraphicsCommandList> m_cmdList;
    ComPtr<ID3D12Fence>               m_fence;
    HANDLE                            m_fenceEvent = nullptr;
    uint64_t                          m_fenceValue = 0;

    // Full-screen quad vertex buffer (4 verts, position + UV)
    ComPtr<ID3D12Resource>            m_quadVB;
    D3D12_VERTEX_BUFFER_VIEW          m_quadVBView {};

    // Descriptor heaps
    ComPtr<ID3D12DescriptorHeap>      m_srvHeap;
    ComPtr<ID3D12DescriptorHeap>      m_rtvHeap;
    uint32_t                          m_srvDescriptorSize = 0;
    uint32_t                          m_rtvDescriptorSize = 0;
    uint32_t                          m_nextSRVSlot = 0;
    uint32_t                          m_nextRTVSlot = 0;

    // Resource tables
    std::unordered_map<GPUPipelineHandle, DX12Pipeline> m_pipelines;
    std::unordered_map<GPUTextureHandle,  DX12Texture>  m_textures;
    GPUPipelineHandle m_nextPipelineHandle = 1;
    GPUTextureHandle  m_nextTextureHandle  = 1;
    std::mutex        m_mutex;

    bool m_initialized = false;
};

} // namespace slangfx
#endif // SLANGFX_WINDOWS
