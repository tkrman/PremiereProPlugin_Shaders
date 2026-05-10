/**
 * SlangFX_Main.cpp
 *
 * Premiere Pro / After Effects GPU Effect plugin using Slang shaders.
 *
 * Architecture:
 *   - CPU side  : Standard AE-style effect entry (EntryPointFunc)
 *                 handles GlobalSetup, ParamsSetup, and CPU render fallback.
 *   - GPU side  : PrGPUFilterBase subclass handles GPU rendering via Slang.
 *
 * The GPU filter match-name must equal the PiPL match-name so Premiere
 * links the two together (see resources/SlangFX.r).
 */

#define PF_TABLE_BITS   12
#define PF_TABLE_SZ_16  4096
#define PF_DEEP_COLOR_AWARE 1

#include "SlangFX_Plugin.h"
#include "ShaderLoader.h"
#include "SlangCompiler.h"
#include "PipelineManager.h"
#include "PrSDKGPUDeviceSuite.h"

#ifdef SLANGFX_WINDOWS
#   include "DX12Backend.h"
#endif
#ifdef SLANGFX_MACOS
#   include "MetalBackend.h"
#endif

#ifdef SLANGFX_WINDOWS
#include <delayimp.h>
// Delay-load failure hook: when Windows can't find slang.dll through the normal
// search path, load it from the same directory as SlangFX.prm.
// This runs AFTER the DLL is loaded (not in DllMain), so there's no loader lock issue.
static FARPROC WINAPI SlangDelayLoadHook(unsigned dliNotify, PDelayLoadInfo pdli)
{
    if ((dliNotify == dliNotePreLoadLibrary || dliNotify == dliFailLoadLib) &&
        pdli->szDll && _stricmp(pdli->szDll, "slang.dll") == 0)
    {
        HMODULE hSelf = nullptr;
        GetModuleHandleExA(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            (LPCSTR)&SlangDelayLoadHook, &hSelf);
        if (hSelf)
        {
            char path[MAX_PATH];
            GetModuleFileNameA(hSelf, path, MAX_PATH);
            char* slash = strrchr(path, '\\');
            if (slash) strcpy_s(slash + 1, MAX_PATH - (DWORD)(slash + 1 - path), "slang.dll");
            HMODULE h = LoadLibraryA(path);
            if (h) return reinterpret_cast<FARPROC>(h);
        }
    }
    return nullptr;
}
extern "C" const PfnDliHook __pfnDliNotifyHook2  = SlangDelayLoadHook;
extern "C" const PfnDliHook __pfnDliFailureHook2 = SlangDelayLoadHook;
#endif

// Parameter IDs (index into params[] array)
enum {
    SLANGFX_INPUT       = 0,    // Auto-provided input layer
    SLANGFX_SHADER_PATH = 1,    // Float slider used as integer "path index" placeholder
    SLANGFX_RELOAD      = 2,    // Reload button
    SLANGFX_PASS_COUNT  = 3,    // Read-only pass count
    SLANGFX_DYN_BASE    = 4,    // Dynamic #pragma params start here
    SLANGFX_NUM_FIXED   = 4
};

// ─────────────────────────────────────────────────────────────────────────────
// CPU-side selector handlers
// ─────────────────────────────────────────────────────────────────────────────

static PF_Err GlobalSetup(PF_InData* in_data, PF_OutData* out_data,
                           PF_ParamDef* [], PF_LayerDef* )
{
    out_data->my_version = PF_VERSION(1, 0, 0, PF_Stage_DEVELOP, 0);

    out_data->out_flags =
        PF_OutFlag_DEEP_COLOR_AWARE |
        PF_OutFlag_PIX_INDEPENDENT  |
        PF_OutFlag_USE_OUTPUT_EXTENT;

    out_data->out_flags2 =
        PF_OutFlag2_SUPPORTS_GPU_RENDER_F32 |
        PF_OutFlag2_FLOAT_COLOR_AWARE       |
        PF_OutFlag2_DOESNT_NEED_EMPTY_PIXELS;

    if (in_data->appl_id == 'PrMr')
    {
        AEFX_SuiteScoper<PF_PixelFormatSuite1> pixFmt(
            in_data, kPFPixelFormatSuite, kPFPixelFormatSuiteVersion1, out_data);
        (*pixFmt->ClearSupportedPixelFormats)(in_data->effect_ref);
        (*pixFmt->AddSupportedPixelFormat)(in_data->effect_ref,
            PrPixelFormat_VUYA_4444_32f);
        (*pixFmt->AddSupportedPixelFormat)(in_data->effect_ref,
            PrPixelFormat_BGRA_4444_32f);
    }

    return PF_Err_NONE;
}

static PF_Err ParamsSetup(PF_InData* in_data, PF_OutData* out_data,
                           PF_ParamDef* [], PF_LayerDef* )
{
    PF_ParamDef def;

    // Shader path index (placeholder; real path set via separate UI or string param)
    AEFX_CLR_STRUCT(def);
    PF_ADD_FLOAT_SLIDERX("Shader Path Index",
        0, 9999, 0, 9999, 0,
        PF_Precision_INTEGER, PF_ValueDisplayFlag_NONE,
        PF_ParamFlag_CANNOT_TIME_VARY | PF_ParamFlag_SUPERVISE,
        SLANGFX_SHADER_PATH);

    // Reload button
    AEFX_CLR_STRUCT(def);
    PF_ADD_BUTTON("Reload Shader", "Reload", 0, PF_ParamFlag_SUPERVISE,
        SLANGFX_RELOAD);

    // Pass count (info only)
    AEFX_CLR_STRUCT(def);
    PF_ADD_FLOAT_SLIDERX("Passes",
        0, 32, 0, 32, 1,
        PF_Precision_INTEGER, PF_ValueDisplayFlag_NONE,
        PF_ParamFlag_CANNOT_TIME_VARY,
        SLANGFX_PASS_COUNT);

    out_data->num_params = SLANGFX_NUM_FIXED;

    return PF_Err_NONE;
}

static PF_Err Render(PF_InData* in_data, PF_OutData* out_data,
                      PF_ParamDef* params[], PF_LayerDef* output)
{
    PF_Err err = PF_COPY(&params[SLANGFX_INPUT]->u.ld, output, NULL, NULL);
    PF_SPRINTF(out_data->return_msg,
        "SlangFX: GPU render required. CPU is passthrough only.");
    return err;
}

// ─────────────────────────────────────────────────────────────────────────────
// Main AE/Premiere CPU-side dispatch
// ─────────────────────────────────────────────────────────────────────────────
extern "C" DllExport PF_Err EntryPointFunc(
    PF_Cmd       cmd,
    PF_InData*   in_data,
    PF_OutData*  out_data,
    PF_ParamDef* params[],
    PF_LayerDef* output,
    void*        /*extra*/)
{
    PF_Err err = PF_Err_NONE;

    switch (cmd)
    {
    case PF_Cmd_ABOUT:
        PF_SPRINTF(out_data->return_msg,
            "SlangFX v1.0\nGPU shader effect using Slang.\n"
            "Supports .slang and .slangp files with #pragma parameters.");
        break;

    case PF_Cmd_GLOBAL_SETUP:
        err = GlobalSetup(in_data, out_data, params, output);
        break;

    case PF_Cmd_PARAMS_SETUP:
        err = ParamsSetup(in_data, out_data, params, output);
        break;

    case PF_Cmd_RENDER:
        err = Render(in_data, out_data, params, output);
        break;

    default:
        break;
    }

    return err;
}

// ─────────────────────────────────────────────────────────────────────────────
// GPU-side filter: PrGPUFilterBase subclass
// ─────────────────────────────────────────────────────────────────────────────

// CUDA runtime APIs loaded dynamically — no CUDA SDK headers required
typedef unsigned long long CUdeviceptr_t;
typedef int                CUresult_t;
typedef CUresult_t (WINAPI* pfn_cuMemcpyDtoH)(void*, CUdeviceptr_t, size_t);
typedef CUresult_t (WINAPI* pfn_cuMemcpyHtoD)(CUdeviceptr_t, const void*, size_t);

class SlangFXGPUFilter : public PrGPUFilterBase
{
public:
    std::unique_ptr<slangfx::GPUBackend>       mGPUBackend;
    std::unique_ptr<slangfx::SlangCompiler>    mCompiler;
    std::unique_ptr<slangfx::ShaderLoader>     mLoader;
    std::unique_ptr<slangfx::PipelineManager>  mPipeline;

    slangfx::SlangPreset               mPreset;
    std::vector<slangfx::CompiledPass> mCompiledPasses;
    std::string                        mCurrentPath;
    bool                               mReady = false;

    // CUDA interop (populated when Premiere uses CUDA renderer)
    HMODULE          mCudaLib  = nullptr;
    pfn_cuMemcpyDtoH mCuDtoH   = nullptr;
    pfn_cuMemcpyHtoD mCuHtoD   = nullptr;
    bool             mIsCUDA   = false;
    std::vector<uint8_t> mHostInBuf;
    std::vector<uint8_t> mHostOutBuf;

    static csSDK_int32 PluginCount() { return 1; }

    static PrSDKString MatchName(piSuitesPtr, csSDK_int32)
    {
        return PrSDKString(); // empty = use PiPL match name
    }

    prSuiteError Initialize(PrGPUFilterInstance* ioInstance) override
    {
        try { PrGPUFilterBase::Initialize(ioInstance); }
        catch (...) { return suiteError_Fail; }

        // Detect CUDA context — load transfer APIs from nvcuda.dll
        if (mDeviceInfo.outDeviceFramework == PrGPUDeviceFramework_CUDA)
        {
            mIsCUDA = true;
            mCudaLib = LoadLibraryA("nvcuda.dll");
            if (mCudaLib)
            {
                mCuDtoH = (pfn_cuMemcpyDtoH)GetProcAddress(mCudaLib, "cuMemcpyDtoH_v2");
                mCuHtoD = (pfn_cuMemcpyHtoD)GetProcAddress(mCudaLib, "cuMemcpyHtoD_v2");
            }
            // Don't fail here — defer GPU backend init to first Render()
        }

        // Defer heavy D3D12/Slang init to first Render() call to avoid
        // crashing in Premiere's sandboxed CreateInstance context.
        return suiteError_NoError;
    }

    bool EnsureBackend()
    {
        if (mGPUBackend) return true;
        try
        {
#ifdef SLANGFX_WINDOWS
            mGPUBackend = std::make_unique<slangfx::DX12Backend>();
#else
            mGPUBackend = std::make_unique<slangfx::MetalBackend>();
#endif
            std::string initErr = mGPUBackend->Init(nullptr);
            if (!initErr.empty()) { mGPUBackend.reset(); return false; }

            mCompiler = std::make_unique<slangfx::SlangCompiler>();
#ifdef SLANGFX_WINDOWS
            std::string compErr = mCompiler->Init(slangfx::CompileTarget::DXIL);
#else
            std::string compErr = mCompiler->Init(slangfx::CompileTarget::MSL);
#endif
            if (!compErr.empty()) { mGPUBackend.reset(); return false; }

            mLoader   = std::make_unique<slangfx::ShaderLoader>();
            mPipeline = std::make_unique<slangfx::PipelineManager>(mGPUBackend.get());
            return true;
        }
        catch (...) { mGPUBackend.reset(); return false; }
    }

    prSuiteError LoadShader(const std::string& path)
    {
        if (path.empty()) return suiteError_NoError;
        mReady = false;
        mPipeline->Destroy();

        if (!mLoader->Load(path, mPreset).empty()) return suiteError_Fail;
        if (!mCompiler->CompilePreset(mPreset, mCompiledPasses).empty()) return suiteError_Fail;
        if (!mPipeline->Build(mPreset, mCompiledPasses).empty()) return suiteError_Fail;

        mCurrentPath = path;
        mReady = true;
        return suiteError_NoError;
    }

    prSuiteError Render(
        const PrGPUFilterRenderParams* inRenderParams,
        const PPixHand*                inFrames,
        csSDK_size_t                   inFrameCount,
        PPixHand*                      outFrame) override
    {
        if (!mReady || !EnsureBackend())
            return suiteError_NoError; // passthrough

        slangfx::ParameterSnapshot snap;
        snap.values.resize(mPreset.allParams.size());

        for (size_t i = 0; i < mPreset.allParams.size(); ++i)
        {
            csSDK_int32 idx = static_cast<csSDK_int32>(i) + SLANGFX_DYN_BASE - 1;
            PrParam val = GetParam(idx, inRenderParams->inClipTime);
            snap.values[i] = val.mFloat32;
        }

        char* inGPUPtr  = nullptr;
        char* outGPUPtr = nullptr;
        prRect inBounds {}, outBounds {};
        csSDK_int32 inRowBytes = 0, outRowBytes = 0;

        if (inFrameCount > 0 && inFrames)
        {
            mPPixSuite->GetPixels(inFrames[0], PrPPixBufferAccess_ReadOnly, &inGPUPtr);
            mPPixSuite->GetBounds(inFrames[0], &inBounds);
            mPPixSuite->GetRowBytes(inFrames[0], &inRowBytes);
        }
        mPPixSuite->GetPixels(*outFrame, PrPPixBufferAccess_ReadWrite, &outGPUPtr);
        mPPixSuite->GetBounds(*outFrame, &outBounds);
        mPPixSuite->GetRowBytes(*outFrame, &outRowBytes);

        uint32_t inW  = (uint32_t)(inBounds.right  - inBounds.left);
        uint32_t inH  = (uint32_t)(inBounds.bottom - inBounds.top);
        uint32_t outW = (uint32_t)(outBounds.right  - outBounds.left);
        uint32_t outH = (uint32_t)(outBounds.bottom - outBounds.top);

        // For CUDA frames: copy device→host, run D3D12, copy host→device
        void* inPtr  = inGPUPtr;
        void* outPtr = outGPUPtr;
        if (mIsCUDA && mCuDtoH && mCuHtoD)
        {
            size_t inSize  = (size_t)inRowBytes  * inH;
            size_t outSize = (size_t)outRowBytes * outH;
            mHostInBuf.resize(inSize);
            mHostOutBuf.resize(outSize);
            if (inSize  > 0) mCuDtoH(mHostInBuf.data(),  (CUdeviceptr_t)(uintptr_t)inGPUPtr,  inSize);
            if (outSize > 0) mCuDtoH(mHostOutBuf.data(), (CUdeviceptr_t)(uintptr_t)outGPUPtr, outSize);
            inPtr  = mHostInBuf.data();
            outPtr = mHostOutBuf.data();
        }

        slangfx::RenderContext ctx{};
        ctx.nativeInputTexture  = inPtr;
        ctx.inputWidth          = inW;
        ctx.inputHeight         = inH;
        ctx.nativeOutputTexture = outPtr;
        ctx.outputWidth         = outW;
        ctx.outputHeight        = outH;
        ctx.params              = &snap;

        std::string renderErr = mPipeline->RenderFrame(ctx);

        // Copy result back to CUDA device memory
        if (mIsCUDA && mCuHtoD && !renderErr.empty() == false)
        {
            size_t outSize = (size_t)outRowBytes * outH;
            if (outSize > 0) mCuHtoD((CUdeviceptr_t)(uintptr_t)outGPUPtr, mHostOutBuf.data(), outSize);
        }

        return renderErr.empty() ? suiteError_NoError : suiteError_Fail;
    }
};

// Generates the xGPUFilterEntry export required by Premiere
DECLARE_GPUFILTER_ENTRY(PrGPUFilterModule<SlangFXGPUFilter>)
