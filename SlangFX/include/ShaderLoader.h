/**
 * ShaderLoader.h / .cpp  (header)
 *
 * Responsible for:
 *   1. Resolving .slang and .slangp paths
 *   2. Parsing .slangp preset files into SlangPreset structs
 *   3. Parsing .slang source files to extract #pragma parameter blocks
 *   4. File watching for hot-reload support
 */

#pragma once
#include "ShaderTypes.h"
#include <filesystem>
#include <functional>
#include <memory>
#include <system_error>

namespace slangfx {

// Callback invoked on the main thread when a watched file changes.
using ReloadCallback = std::function<void(const std::filesystem::path& changedPath)>;

class ShaderLoader
{
public:
    ShaderLoader();
    ~ShaderLoader();

    // ── Load ──────────────────────────────────────────────────────────────────

    /**
     * Load a .slangp preset or single .slang file.
     * Returns an error string on failure, empty string on success.
     */
    std::string Load(const std::filesystem::path& path, SlangPreset& outPreset);

    /**
     * Reload only the source text of all passes in an already-loaded preset.
     * Useful for hot-reload: preserves parameter state, only re-reads files.
     */
    std::string Reload(SlangPreset& preset);

    // ── File Watching ─────────────────────────────────────────────────────────

    /**
     * Start watching all files in the preset for changes.
     * The callback is invoked on a background thread – synchronize accordingly.
     */
    void WatchPreset(const SlangPreset& preset, ReloadCallback callback);

    /** Stop all file watches. */
    void StopWatching();

private:
    // ── .slangp parser ────────────────────────────────────────────────────────
    std::string ParsePreset(const std::filesystem::path& presetPath, SlangPreset& out);

    // ── .slang parser ─────────────────────────────────────────────────────────
    std::string ParseShaderSource(const std::filesystem::path& shaderPath, SlangSource& out);
    void        ParsePragmaParams(const std::string& source, std::vector<PragmaParam>& params);
    void        ParsePragmaFormat(const std::string& source, FramebufferFormat& fmt);
    void        ParsePragmaName(const std::string& source, std::string& name);

    // ── Helpers ───────────────────────────────────────────────────────────────
    ScaleType   ParseScaleType(const std::string& val);
    std::string TrimAndUnquote(const std::string& s);

    // ── File watcher implementation ───────────────────────────────────────────
    struct WatcherImpl;
    std::unique_ptr<WatcherImpl> m_watcher;
};

} // namespace slangfx
