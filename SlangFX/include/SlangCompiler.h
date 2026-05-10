/**
 * SlangCompiler.h
 *
 * Wraps the Slang compiler API to compile .slang GLSL-dialect source
 * into GPU-specific bytecode:
 *   - DXIL  (DirectX 12, Windows)
 *   - MSL   (Metal,  macOS)
 *
 * Each .slang file encodes both vertex and fragment stages separated
 * by  #pragma stage vertex / #pragma stage fragment.
 * We compile them individually via Slang's entry-point selection.
 */

#pragma once
#include "ShaderTypes.h"
#include <slang.h>
#include <slang-com-ptr.h>
#include <vector>
#include <string>

namespace slangfx {

// ──────────────────────────────────────────────────────────────────────────────
// Result of compiling one stage (vertex or fragment) for one pass
// ──────────────────────────────────────────────────────────────────────────────
struct CompiledStage
{
    std::vector<uint8_t> bytecode;   // DXIL or MSL source (MSL is text)
    std::string          entryPoint; // e.g. "main"
    std::string          errors;     // non-empty = compile failed
    bool                 valid() const { return errors.empty() && !bytecode.empty(); }
};

// ──────────────────────────────────────────────────────────────────────────────
// Compiled output for one full pass (vertex + fragment pair)
// ──────────────────────────────────────────────────────────────────────────────
struct CompiledPass
{
    CompiledStage vertex;
    CompiledStage fragment;
    bool valid() const { return vertex.valid() && fragment.valid(); }
};

// ──────────────────────────────────────────────────────────────────────────────
// Compilation target
// ──────────────────────────────────────────────────────────────────────────────
enum class CompileTarget
{
    DXIL,   // DirectX 12 / Windows
    MSL,    // Metal / macOS
    SPIRV,  // Vulkan (future use)
};

class SlangCompiler
{
public:
    SlangCompiler();
    ~SlangCompiler();

    /**
     * Initialise the global Slang session.
     * Call once at plugin startup. Returns error string on failure.
     */
    std::string Init(CompileTarget target);

    /**
     * Compile one SlangSource (vertex + fragment stages) for the given target.
     * Uses the source text already loaded by ShaderLoader.
     */
    CompiledPass Compile(const SlangSource& src);

    /**
     * Recompile all passes of a preset. Writes results into outPasses
     * which must be pre-sized to match preset.passes.size().
     * Returns first error string encountered, or empty string.
     */
    std::string CompilePreset(const SlangPreset& preset,
                              std::vector<CompiledPass>& outPasses);

    CompileTarget GetTarget() const { return m_target; }

private:
    CompiledStage CompileStage(slang::ICompileRequest* req,
                               int                     translationUnitIndex,
                               int                     entryPointIndex,
                               const std::string&      stageLabel);

    CompileTarget                         m_target = CompileTarget::DXIL;
    Slang::ComPtr<slang::IGlobalSession>  m_globalSession;
    Slang::ComPtr<slang::ISession>        m_session;
    SlangSourceLanguage                   m_sourceLanguage = SLANG_SOURCE_LANGUAGE_GLSL;
};

} // namespace slangfx
