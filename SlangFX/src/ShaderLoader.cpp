/**
 * ShaderLoader.cpp
 *
 * Parses .slangp preset files and .slang shader source files.
 * No GPU resources are created here.
 */

#include "ShaderLoader.h"
#include <fstream>
#include <sstream>
#include <regex>
#include <algorithm>
#include <cassert>
#include <thread>
#include <atomic>
#include <mutex>
#include <chrono>
#include <unordered_set>

#ifdef SLANGFX_WINDOWS
#   include <windows.h>
#endif

namespace slangfx {

// ──────────────────────────────────────────────────────────────────────────────
// FramebufferFormat helpers
// ──────────────────────────────────────────────────────────────────────────────
FramebufferFormat ParseFramebufferFormat(const std::string& tok)
{
    if (tok == "R16G16B16A16_SFLOAT")       return FramebufferFormat::R16G16B16A16_SFLOAT;
    if (tok == "R32G32B32A32_SFLOAT")       return FramebufferFormat::R32G32B32A32_SFLOAT;
    if (tok == "R8G8B8A8_SRGB")             return FramebufferFormat::R8G8B8A8_SRGB;
    if (tok == "A2B10G10R10_UNORM_PACK32")  return FramebufferFormat::A2B10G10R10_UNORM;
    return FramebufferFormat::R8G8B8A8_UNORM;
}

const char* FramebufferFormatName(FramebufferFormat fmt)
{
    switch (fmt)
    {
    case FramebufferFormat::R16G16B16A16_SFLOAT:  return "R16G16B16A16_SFLOAT";
    case FramebufferFormat::R32G32B32A32_SFLOAT:  return "R32G32B32A32_SFLOAT";
    case FramebufferFormat::R8G8B8A8_SRGB:        return "R8G8B8A8_SRGB";
    case FramebufferFormat::A2B10G10R10_UNORM:     return "A2B10G10R10_UNORM";
    default:                                        return "R8G8B8A8_UNORM";
    }
}

// ──────────────────────────────────────────────────────────────────────────────
// File watcher (background thread, polls mtime)
// ──────────────────────────────────────────────────────────────────────────────
struct ShaderLoader::WatcherImpl
{
    std::atomic<bool>                 running { false };
    std::thread                       thread;
    std::mutex                        mtx;
    std::vector<std::filesystem::path> watchPaths;
    std::unordered_map<std::string, std::filesystem::file_time_type> mtimes;
    ReloadCallback                    callback;

    void Start(const std::vector<std::filesystem::path>& paths, ReloadCallback cb)
    {
        Stop();
        {
            std::lock_guard<std::mutex> lk(mtx);
            watchPaths = paths;
            callback   = std::move(cb);
            mtimes.clear();
            for (auto& p : watchPaths)
            {
                std::error_code ec;
                mtimes[p.string()] = std::filesystem::last_write_time(p, ec);
            }
        }
        running = true;
        thread  = std::thread([this]() { Poll(); });
    }

    void Stop()
    {
        running = false;
        if (thread.joinable()) thread.join();
    }

    void Poll()
    {
        while (running)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            std::lock_guard<std::mutex> lk(mtx);
            for (auto& p : watchPaths)
            {
                std::error_code ec;
                auto newTime = std::filesystem::last_write_time(p, ec);
                if (ec) continue;
                auto& recorded = mtimes[p.string()];
                if (newTime != recorded)
                {
                    recorded = newTime;
                    if (callback) callback(p);
                }
            }
        }
    }

    ~WatcherImpl() { Stop(); }
};

// ──────────────────────────────────────────────────────────────────────────────
// Constructor / Destructor
// ──────────────────────────────────────────────────────────────────────────────
ShaderLoader::ShaderLoader()
    : m_watcher(std::make_unique<WatcherImpl>())
{}

ShaderLoader::~ShaderLoader() = default;

// ──────────────────────────────────────────────────────────────────────────────
// Public: Load
// ──────────────────────────────────────────────────────────────────────────────
std::string ShaderLoader::Load(const std::filesystem::path& path, SlangPreset& outPreset)
{
    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
        return "File not found: " + path.string();

    std::string ext = path.extension().string();
    // Normalize extension to lowercase
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);

    if (ext == ".slangp")
        return ParsePreset(path, outPreset);

    if (ext == ".slang")
    {
        // Treat a single .slang as a one-pass preset
        outPreset.presetPath = path;
        outPreset.passCount  = 1;
        outPreset.passes.resize(1);
        outPreset.passes[0].index      = 0;
        outPreset.passes[0].shaderPath = path;
        outPreset.sources.resize(1);
        std::string err = ParseShaderSource(path, outPreset.sources[0]);
        if (!err.empty()) return err;
        outPreset.allParams = outPreset.sources[0].pragmaParams;
        return {};
    }

    return "Unsupported file extension: " + ext;
}

// ──────────────────────────────────────────────────────────────────────────────
// Public: Reload
// ──────────────────────────────────────────────────────────────────────────────
std::string ShaderLoader::Reload(SlangPreset& preset)
{
    for (size_t i = 0; i < preset.passes.size(); ++i)
    {
        if (i >= preset.sources.size())
            preset.sources.resize(preset.passes.size());
        std::string err = ParseShaderSource(preset.passes[i].shaderPath, preset.sources[i]);
        if (!err.empty()) return err;
    }

    // Re-merge allParams (preserve existing values if param id matches)
    std::unordered_map<std::string, PragmaParam> existing;
    for (auto& p : preset.allParams) existing[p.id] = p;

    preset.allParams.clear();
    std::unordered_set<std::string> seen;
    for (auto& src : preset.sources)
    {
        for (auto& p : src.pragmaParams)
        {
            if (seen.count(p.id)) continue;
            seen.insert(p.id);
            auto it = existing.find(p.id);
            // Preserve default from existing if user may have modified it
            preset.allParams.push_back(it != existing.end() ? it->second : p);
        }
    }
    return {};
}

// ──────────────────────────────────────────────────────────────────────────────
// Public: WatchPreset
// ──────────────────────────────────────────────────────────────────────────────
void ShaderLoader::WatchPreset(const SlangPreset& preset, ReloadCallback callback)
{
    std::vector<std::filesystem::path> paths;
    paths.push_back(preset.presetPath);
    for (auto& pass : preset.passes)
        paths.push_back(pass.shaderPath);
    m_watcher->Start(paths, std::move(callback));
}

void ShaderLoader::StopWatching()
{
    m_watcher->Stop();
}

// ──────────────────────────────────────────────────────────────────────────────
// Private: ParsePreset  (.slangp file)
// ──────────────────────────────────────────────────────────────────────────────
std::string ShaderLoader::ParsePreset(const std::filesystem::path& presetPath, SlangPreset& out)
{
    out.presetPath = presetPath;
    std::filesystem::path baseDir = presetPath.parent_path();

    std::ifstream file(presetPath);
    if (!file.is_open())
        return "Cannot open preset file: " + presetPath.string();

    // Key-value map of the entire file
    std::unordered_map<std::string, std::string> kv;

    std::string line;
    while (std::getline(file, line))
    {
        // Strip comments
        auto hashPos = line.find('#');
        if (hashPos != std::string::npos)
            line = line.substr(0, hashPos);

        auto eq = line.find('=');
        if (eq == std::string::npos) continue;

        std::string key   = line.substr(0, eq);
        std::string value = line.substr(eq + 1);

        // Trim whitespace
        auto trim = [](std::string& s) {
            s.erase(0, s.find_first_not_of(" \t\r\n"));
            s.erase(s.find_last_not_of(" \t\r\n") + 1);
        };
        trim(key);
        trim(value);
        kv[key] = TrimAndUnquote(value);
    }

    // shaders = N
    auto it = kv.find("shaders");
    if (it == kv.end())
        return "Preset missing 'shaders' key: " + presetPath.string();

    out.passCount = std::stoi(it->second);
    out.passes.resize(out.passCount);
    out.sources.resize(out.passCount);

    // ── Parse each pass ──────────────────────────────────────────────────────
    for (int i = 0; i < out.passCount; ++i)
    {
        auto& pass = out.passes[i];
        pass.index = i;

        std::string idx = std::to_string(i);

        // shader path (required)
        auto shaderIt = kv.find("shader" + idx);
        if (shaderIt == kv.end())
            return "Preset missing shader" + idx + " key";

        std::filesystem::path relPath(shaderIt->second);
        // Use forward-slash paths from the preset file, resolve relative to preset dir
        pass.shaderPath = std::filesystem::weakly_canonical(baseDir / relPath);

        // alias
        auto aliasIt = kv.find("alias" + idx);
        if (aliasIt != kv.end()) pass.alias = aliasIt->second;

        // filter_linear
        auto flIt = kv.find("filter_linear" + idx);
        if (flIt != kv.end())
            pass.filterLinear = (flIt->second == "true" || flIt->second == "1");

        // scale_type (shorthand for scale_type_x and scale_type_y)
        auto parseScale = [&](const std::string& key) -> ScaleType {
            auto sit = kv.find(key);
            return (sit != kv.end()) ? ParseScaleType(sit->second) : ScaleType::Source;
        };
        auto parseScaleVal = [&](const std::string& key) -> float {
            auto sit = kv.find(key);
            return (sit != kv.end()) ? std::stof(sit->second) : 1.f;
        };

        std::string stKey = "scale_type" + idx;
        if (kv.count(stKey)) {
            pass.scaleTypeX = pass.scaleTypeY = ParseScaleType(kv[stKey]);
        }
        if (kv.count("scale_type_x" + idx)) pass.scaleTypeX = parseScale("scale_type_x" + idx);
        if (kv.count("scale_type_y" + idx)) pass.scaleTypeY = parseScale("scale_type_y" + idx);

        std::string scKey = "scale" + idx;
        if (kv.count(scKey)) {
            pass.scaleX = pass.scaleY = std::stof(kv[scKey]);
        }
        if (kv.count("scale_x" + idx)) pass.scaleX = parseScaleVal("scale_x" + idx);
        if (kv.count("scale_y" + idx)) pass.scaleY = parseScaleVal("scale_y" + idx);

        // float_framebuffer / srgb_framebuffer
        auto ffIt = kv.find("float_framebuffer" + idx);
        if (ffIt != kv.end())
            pass.floatFramebuffer = (ffIt->second == "true" || ffIt->second == "1");

        auto sfIt = kv.find("srgb_framebuffer" + idx);
        if (sfIt != kv.end())
            pass.srgbFramebuffer = (sfIt->second == "true" || sfIt->second == "1");

        // Derive output format from float/srgb flags
        if (pass.floatFramebuffer)
            pass.framebufferFormat = FramebufferFormat::R16G16B16A16_SFLOAT;
        else if (pass.srgbFramebuffer)
            pass.framebufferFormat = FramebufferFormat::R8G8B8A8_SRGB;

        // ── Parse the .slang source for this pass ─────────────────────────────
        std::string err = ParseShaderSource(pass.shaderPath, out.sources[i]);
        if (!err.empty()) return err;

        // Override framebuffer format from #pragma format in source
        if (!pass.framebufferFormat.has_value())
            pass.framebufferFormat = out.sources[i].outputFormat;
    }

    // ── Parse LUT textures ────────────────────────────────────────────────────
    auto texIt = kv.find("textures");
    if (texIt != kv.end())
    {
        // textures = "name1;name2;name3"
        std::stringstream ss(texIt->second);
        std::string name;
        while (std::getline(ss, name, ';'))
        {
            if (name.empty()) continue;
            LUTDescriptor lut;
            lut.name = name;

            auto pIt = kv.find(name);
            if (pIt != kv.end())
                lut.path = std::filesystem::weakly_canonical(baseDir / std::filesystem::path(pIt->second));

            auto linIt = kv.find(name + "_linear");
            if (linIt != kv.end())
                lut.linearFilter = (linIt->second == "true" || linIt->second == "1");

            auto wrapIt = kv.find(name + "_wrap_mode");
            if (wrapIt != kv.end())
                lut.wrapMode = wrapIt->second;

            auto mmIt = kv.find(name + "_mipmap");
            if (mmIt != kv.end())
                lut.mipmaps = (mmIt->second == "true" || mmIt->second == "1");

            out.textures.push_back(std::move(lut));
        }
    }

    // ── Build flat allParams list (de-duplicate by id) ────────────────────────
    std::unordered_set<std::string> seen;
    for (auto& src : out.sources)
    {
        for (auto& p : src.pragmaParams)
        {
            if (seen.count(p.id)) continue;
            seen.insert(p.id);
            out.allParams.push_back(p);
        }
    }

    return {};
}

// ──────────────────────────────────────────────────────────────────────────────
// Private: ParseShaderSource  (.slang file)
// ──────────────────────────────────────────────────────────────────────────────
std::string ShaderLoader::ParseShaderSource(const std::filesystem::path& shaderPath, SlangSource& out)
{
    out.filePath = shaderPath;

    std::ifstream file(shaderPath);
    if (!file.is_open())
        return "Cannot open shader: " + shaderPath.string();

    std::ostringstream ss;
    ss << file.rdbuf();
    out.source = ss.str();

    out.pragmaParams.clear();
    ParsePragmaParams(out.source, out.pragmaParams);
    ParsePragmaFormat(out.source, out.outputFormat);
    ParsePragmaName(out.source, out.passName);

    return {};
}

// ──────────────────────────────────────────────────────────────────────────────
// Private: ParsePragmaParams
//
// Parses lines of the form:
//   #pragma parameter ID "Label" DEFAULT MIN MAX STEP
// ──────────────────────────────────────────────────────────────────────────────
void ShaderLoader::ParsePragmaParams(const std::string& source, std::vector<PragmaParam>& params)
{
    // Regex: #pragma parameter  <id>  "<label>"  <default>  <min>  <max>  <step>
    // The step value is optional (some shaders omit it).
    static const std::regex re(
        R"regex(#pragma\s+parameter\s+(\w+)\s+"([^"]*)"\s+([\d.\-+e]+)\s+([\d.\-+e]+)\s+([\d.\-+e]+)(?:\s+([\d.\-+e]+))?)regex"
    );

    std::sregex_iterator it(source.begin(), source.end(), re);
    std::sregex_iterator end;
    for (; it != end; ++it)
    {
        auto& m = *it;
        PragmaParam p;
        p.id           = m[1].str();
        p.label        = m[2].str();
        p.defaultValue = std::stof(m[3].str());
        p.minValue     = std::stof(m[4].str());
        p.maxValue     = std::stof(m[5].str());
        p.stepValue    = m[6].matched ? std::stof(m[6].str()) : 0.001f;
        params.push_back(p);
    }
}

// ──────────────────────────────────────────────────────────────────────────────
// Private: ParsePragmaFormat
// ──────────────────────────────────────────────────────────────────────────────
void ShaderLoader::ParsePragmaFormat(const std::string& source, FramebufferFormat& fmt)
{
    static const std::regex re(R"(#pragma\s+format\s+(\w+))");
    std::smatch m;
    if (std::regex_search(source, m, re))
        fmt = ParseFramebufferFormat(m[1].str());
    else
        fmt = FramebufferFormat::R8G8B8A8_UNORM;
}

// ──────────────────────────────────────────────────────────────────────────────
// Private: ParsePragmaName
// ──────────────────────────────────────────────────────────────────────────────
void ShaderLoader::ParsePragmaName(const std::string& source, std::string& name)
{
    static const std::regex re(R"(#pragma\s+name\s+(\w+))");
    std::smatch m;
    if (std::regex_search(source, m, re))
        name = m[1].str();
}

// ──────────────────────────────────────────────────────────────────────────────
// Private: ParseScaleType
// ──────────────────────────────────────────────────────────────────────────────
ScaleType ShaderLoader::ParseScaleType(const std::string& val)
{
    if (val == "viewport") return ScaleType::Viewport;
    if (val == "absolute") return ScaleType::Absolute;
    return ScaleType::Source;
}

// ──────────────────────────────────────────────────────────────────────────────
// Private: TrimAndUnquote
// ──────────────────────────────────────────────────────────────────────────────
std::string ShaderLoader::TrimAndUnquote(const std::string& s)
{
    std::string r = s;
    r.erase(0, r.find_first_not_of(" \t\r\n\""));
    r.erase(r.find_last_not_of(" \t\r\n\"") + 1);
    return r;
}

} // namespace slangfx
