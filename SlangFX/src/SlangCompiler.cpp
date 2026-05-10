/**
 * SlangCompiler.cpp
 *
 * Compiles .slang source text using the Slang compiler C++ API.
 *
 * Slang handles the #pragma stage vertex / fragment split natively:
 *   - We add the entire source as one translation unit.
 *   - We declare two entry points: "main" with stage vertex and fragment.
 *   - Slang performs dead-code elimination per entry point automatically.
 *
 * Reference: https://github.com/shader-slang/slang
 */

#include "SlangCompiler.h"
#include <cassert>
#include <sstream>

namespace slangfx {

// ──────────────────────────────────────────────────────────────────────────────
// Constructor / Destructor
// ──────────────────────────────────────────────────────────────────────────────
SlangCompiler::SlangCompiler()  = default;
SlangCompiler::~SlangCompiler() = default;

// ──────────────────────────────────────────────────────────────────────────────
// Init
// ──────────────────────────────────────────────────────────────────────────────
std::string SlangCompiler::Init(CompileTarget target)
{
    m_target = target;

    // Create the global session (one per process)
    SlangResult res = slang::createGlobalSession(m_globalSession.writeRef());
    if (SLANG_FAILED(res))
        return "Failed to create Slang global session";

    // Per-plugin session – we use GLSL dialect (Vulkan GLSL) as source
    slang::SessionDesc sessionDesc = {};

    // ── Target code gen ───────────────────────────────────────────────────────
    slang::TargetDesc targetDesc = {};
    switch (target)
    {
    case CompileTarget::DXIL:
        targetDesc.format  = SLANG_DXIL;
        targetDesc.profile = m_globalSession->findProfile("sm_6_0");
        break;
    case CompileTarget::MSL:
        targetDesc.format  = SLANG_METAL;
        targetDesc.profile = m_globalSession->findProfile("metal");
        break;
    case CompileTarget::SPIRV:
        targetDesc.format  = SLANG_SPIRV;
        targetDesc.profile = m_globalSession->findProfile("glsl_460");
        break;
    }

    sessionDesc.targets     = &targetDesc;
    sessionDesc.targetCount = 1;

    // Default matrix layout: column-major (matches GLSL conventions used in slang-shaders)
    sessionDesc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;

    res = m_globalSession->createSession(sessionDesc, m_session.writeRef());
    if (SLANG_FAILED(res))
        return "Failed to create Slang session";

    return {};
}

// ──────────────────────────────────────────────────────────────────────────────
// CompilePreset
// ──────────────────────────────────────────────────────────────────────────────
std::string SlangCompiler::CompilePreset(const SlangPreset& preset,
                                         std::vector<CompiledPass>& outPasses)
{
    outPasses.resize(preset.sources.size());
    for (size_t i = 0; i < preset.sources.size(); ++i)
    {
        outPasses[i] = Compile(preset.sources[i]);
        if (!outPasses[i].valid())
        {
            std::string err = "Pass " + std::to_string(i) + " compile error: ";
            if (!outPasses[i].vertex.errors.empty())
                err += "[VS] " + outPasses[i].vertex.errors;
            if (!outPasses[i].fragment.errors.empty())
                err += "[FS] " + outPasses[i].fragment.errors;
            return err;
        }
    }
    return {};
}

// ──────────────────────────────────────────────────────────────────────────────
// Compile – one SlangSource → vertex + fragment bytecode
// ──────────────────────────────────────────────────────────────────────────────
CompiledPass SlangCompiler::Compile(const SlangSource& src)
{
    CompiledPass result;
    if (!m_session)
    {
        result.vertex.errors = result.fragment.errors = "Slang session not initialized";
        return result;
    }

    // ── Create a compile request ───────────────────────────────────────────────
    Slang::ComPtr<slang::ICompileRequest> req;
    SlangResult res = m_session->createCompileRequest(req.writeRef());
    if (SLANG_FAILED(res))
    {
        result.vertex.errors = result.fragment.errors = "Failed to create compile request";
        return result;
    }

    // ── Add translation unit (the .slang source) ──────────────────────────────
    int tuIndex = req->addTranslationUnit(SLANG_SOURCE_LANGUAGE_GLSL, nullptr);
    req->addTranslationUnitSourceString(
        tuIndex,
        src.filePath.string().c_str(),
        src.source.c_str()
    );

    // ── Define the two entry points ───────────────────────────────────────────
    // Slang-shaders use  #pragma stage vertex / fragment  to split within one file.
    // Both entry points are named "main" but Slang disambiguates via stage.
    int vsEntryIndex = req->addEntryPoint(tuIndex, "main", SLANG_STAGE_VERTEX);
    int fsEntryIndex = req->addEntryPoint(tuIndex, "main", SLANG_STAGE_FRAGMENT);

    // ── Preprocessor defines ─────────────────────────────────────────────────
    // Slang-shaders expect gl_PerVertex to be defined when targeting DXIL
    if (m_target == CompileTarget::DXIL)
        req->addPreprocessorDefine("SLANGFX_DXIL", "1");
    else if (m_target == CompileTarget::MSL)
        req->addPreprocessorDefine("SLANGFX_MSL", "1");

    // ── Compile ───────────────────────────────────────────────────────────────
    res = req->compile();

    // Collect diagnostics regardless of success/failure
    const char* diagnostics = req->getDiagnosticOutput();
    std::string diagStr = diagnostics ? diagnostics : "";

    if (SLANG_FAILED(res))
    {
        result.vertex.errors   = diagStr;
        result.fragment.errors = diagStr;
        return result;
    }

    // ── Extract vertex bytecode ───────────────────────────────────────────────
    result.vertex = CompileStage(req, tuIndex, vsEntryIndex, "vertex");

    // ── Extract fragment bytecode ─────────────────────────────────────────────
    result.fragment = CompileStage(req, tuIndex, fsEntryIndex, "fragment");

    return result;
}

// ──────────────────────────────────────────────────────────────────────────────
// CompileStage – extract bytecode blob for one entry point
// ──────────────────────────────────────────────────────────────────────────────
CompiledStage SlangCompiler::CompileStage(slang::ICompileRequest* req,
                                           int                     /*translationUnitIndex*/,
                                           int                     entryPointIndex,
                                           const std::string&      /*stageLabel*/)
{
    CompiledStage stage;
    stage.entryPoint = "main";

    // Get the compiled code blob for this entry point
    Slang::ComPtr<ISlangBlob> codeBlob;
    SlangResult res = req->getEntryPointCodeBlob(entryPointIndex, 0, codeBlob.writeRef());
    if (SLANG_FAILED(res) || !codeBlob)
    {
        stage.errors = "Failed to retrieve bytecode for entry point";
        return stage;
    }

    const uint8_t* data = static_cast<const uint8_t*>(codeBlob->getBufferPointer());
    size_t         size = codeBlob->getBufferSize();
    stage.bytecode.assign(data, data + size);

    return stage;
}

} // namespace slangfx
