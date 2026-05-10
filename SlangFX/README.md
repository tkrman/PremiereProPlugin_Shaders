# SlangFX – Premiere Pro Slang Shader Plugin

A production-ready Adobe Premiere Pro effect plugin that loads, compiles, and runs
[libretro slang-shaders](https://github.com/libretro/slang-shaders) at full GPU speed.
Supports multi-pass `.slangp` presets, auto-generated keyframeable parameters,
DirectX 12 (Windows), and Metal (macOS).

---

## Architecture Overview

```
SlangFX/
├── CMakeLists.txt            CMake build system
├── CMakePresets.json         Presets for Windows/macOS debug+release
├── include/
│   ├── SlangFX_Plugin.h      Platform detection, SDK includes, constants
│   ├── ShaderTypes.h         In-memory data structures (no GPU resources)
│   ├── ShaderLoader.h        .slang / .slangp parser, file watcher
│   ├── SlangCompiler.h       Slang compiler wrapper (DXIL / MSL output)
│   ├── GPUBackend.h          Abstract GPU backend interface
│   ├── PipelineManager.h     Multi-pass orchestrator
│   └── stb_image.h           Single-header PNG loader for LUT textures
├── src/
│   ├── SlangFX_Main.cpp      Premiere SDK entry point (EffectMain)
│   ├── ShaderLoader.cpp      Preset & shader source parser
│   ├── SlangCompiler.cpp     Slang session + compile request
│   └── PipelineManager.cpp   Per-frame multi-pass execution
├── gpu/
│   ├── dx12/
│   │   ├── DX12Backend.h/.cpp  DirectX 12 pipeline, textures, draw calls
│   └── metal/
│       ├── MetalBackend.h
│       └── MetalBackend.mm     Metal pipeline, MTLTexture, MTLCommandBuffer
└── resources/
    ├── SlangFX.r             PiPL resource file (Windows)
    └── Info.plist.in         macOS bundle plist
```

### Data flow for one rendered frame

```
Premiere frame buffer (GPU texture)
        │
        ▼
 PipelineManager::RenderFrame()
        │
        ├─ Pass 0: GPUBackend::ExecutePass(pipeline[0], input, intermediate[0], uniforms, luts)
        ├─ Pass 1: GPUBackend::ExecutePass(pipeline[1], intermediate[0], intermediate[1], ...)
        └─ Pass N: GPUBackend::ExecutePass(pipeline[N], intermediate[N-1], outputFrame, ...)
        │
        ▼
Premiere output frame buffer (GPU texture)
```

---

## Prerequisites

### All platforms
| Dependency | Version | Where to get |
|---|---|---|
| Adobe Premiere Pro SDK | 2023 or later | [Adobe Developer Console](https://developer.adobe.com/premiere-pro/) |
| Slang compiler SDK | 2024.1+ | [GitHub Releases](https://github.com/shader-slang/slang/releases) |
| CMake | 3.24+ | https://cmake.org |
| stb_image.h | any | [nothings/stb](https://github.com/nothings/stb) – copy to `include/` |

### Windows
| Dependency | Version |
|---|---|
| Visual Studio 2022 | 17.x with "Desktop development with C++" workload |
| Windows SDK | 10.0.20348+ (ships with VS 2022) |
| DirectX 12 headers | Included in Windows SDK |

### macOS
| Dependency | Version |
|---|---|
| Xcode | 15+ |
| macOS Deployment Target | 12.0+ |
| Metal | Included in macOS SDK |

---

## Build Instructions

### Step 1 – Acquire the Adobe Premiere Pro SDK

1. Sign in at https://developer.adobe.com
2. Download **Premiere Pro SDK** (2023 or newer)
3. Extract to a known path, e.g.:
   - Windows: `C:\AdobeSDK\Premiere`
   - macOS:   `/opt/AdobeSDK/Premiere`

The SDK directory must contain a `Headers/` subdirectory with files like
`PrSDKEffect.h`, `PrSDKGPUImageProcessingSuite.h`, etc.

### Step 2 – Acquire the Slang SDK

1. Go to https://github.com/shader-slang/slang/releases
2. Download the latest release for your platform:
   - Windows: `slang-2024.x.x-windows-x86_64.zip`
   - macOS:   `slang-2024.x.x-macos-aarch64.zip` (Apple Silicon) or `x86_64`
3. Extract to:
   - Windows: `C:\slang`
   - macOS:   `/opt/slang`

The directory must contain:
```
slang/
├── include/
│   ├── slang.h
│   └── slang-com-ptr.h
├── lib/
│   ├── slang.lib        (Windows)
│   └── libslang.dylib   (macOS)
└── bin/
    └── slang.dll        (Windows)
```

### Step 3 – Add stb_image.h

```bash
# Download stb_image.h from https://github.com/nothings/stb
# Place it at:
SlangFX/include/stb_image.h
```

### Step 4 – Configure and build (Windows)

```powershell
cd SlangFX

# Option A: Use presets (edit CMakePresets.json paths first)
cmake --preset windows-release
cmake --build --preset windows-release

# Option B: Manual configure
cmake -B build/win -G "Visual Studio 17 2022" -A x64 `
    -DPREMIERE_SDK_ROOT="C:/AdobeSDK/Premiere" `
    -DSLANG_SDK_ROOT="C:/slang" `
    -DCMAKE_BUILD_TYPE=Release

cmake --build build/win --config Release
```

Output: `build/win/Release/SlangFX.prm` + `slang.dll`

### Step 5 – Configure and build (macOS)

```bash
cd SlangFX

# Option A: Use presets (edit CMakePresets.json paths first)
cmake --preset macos-release
cmake --build --preset macos-release

# Option B: Manual configure
cmake -B build/mac -G Xcode \
    -DPREMIERE_SDK_ROOT=/opt/AdobeSDK/Premiere \
    -DSLANG_SDK_ROOT=/opt/slang \
    -DCMAKE_OSX_ARCHITECTURES="arm64;x86_64" \
    -DCMAKE_OSX_DEPLOYMENT_TARGET=12.0

cmake --build build/mac --config Release
```

Output: `build/mac/Release/SlangFX.plugin`

### Step 6 – Compile the PiPL resource (Windows only)

The Premiere SDK ships a tool `cnvtpipl.exe` that converts the `.r` PiPL file to a
Windows `.rc` resource. You must include the resulting `.rc` in your Visual Studio
project (or add a pre-build step in CMake).

```powershell
# From the SDK's Examples directory:
cnvtpipl.exe resources/SlangFX.r resources/SlangFX_PiPL.rc
```

Then add `resources/SlangFX_PiPL.rc` to the CMakeLists target:
```cmake
target_sources(SlangFX PRIVATE resources/SlangFX_PiPL.rc)
```

### Step 7 – Install the plugin

**Windows:**
```powershell
# Run as administrator
cmake --install build/win --config Release
# Copies SlangFX.prm + slang.dll to:
# C:\Program Files\Adobe\Common\Plug-ins\7.0\MediaCore\
```

**macOS:**
```bash
sudo cmake --install build/mac --config Release
# Copies SlangFX.plugin + libslang.dylib to:
# /Library/Application Support/Adobe/Common/Plug-ins/7.0/MediaCore/
```

---

## Using the Plugin

1. Open Adobe Premiere Pro and create a new sequence.
2. In the **Effects** panel, search for **"SlangFX"** under the `SlangFX` category.
3. Drag the effect onto a clip.
4. In **Effect Controls**, click the **Shader** file picker.
5. Navigate to any `.slang` or `.slangp` file and select it.
6. Parameters from `#pragma parameter` lines automatically appear in Effect Controls.
7. All parameters support **keyframing** – click the stopwatch icon next to any parameter.
8. Edit the `.slang` file and click **Reload Shader** to hot-reload without restarting Premiere.

---

## Parameter Mapping Reference

Every `#pragma parameter` line in a `.slang` file becomes a Premiere Pro parameter:

| Slang pragma | Premiere control type | Keyframeable |
|---|---|---|
| `#pragma parameter X "Label" 0.5 0.0 1.0 0.01` | Float slider | Yes |
| `#pragma parameter X "Toggle" 0.0 0.0 1.0 1.0` | Checkbox | Yes |
| `#pragma parameter X "Int Val" 3.0 0.0 10.0 1.0` | Integer slider | Yes |

**Example `.slang` pragma block:**
```glsl
layout(push_constant) uniform Push
{
    float hardScan;
    float warpX;
    float shadowMask;
} params;

#pragma parameter hardScan  "Scanline Hardness" -8.0 -20.0  0.0 1.0
#pragma parameter warpX     "Screen Warp X"      0.031  0.0  0.125 0.01
#pragma parameter shadowMask "Shadow Mask Type"  3.0   0.0  4.0  1.0
```

These three parameters will appear in the Effect Controls panel with the given labels,
ranges, and defaults. All are keyframeable.

---

## Multi-Pass Preset Reference (`.slangp`)

```ini
shaders = 3

shader0 = ../stock.slang
alias0  = Reference

shader1 = shaders/my_pass1.slang
alias1  = BloomPass
filter_linear1 = true
scale_type1    = source
scale1         = 1.0

shader2 = shaders/my_pass2.slang
filter_linear2 = true
scale_type2    = viewport
float_framebuffer2 = true
```

| Key | Values | Effect |
|---|---|---|
| `shader{N}` | Relative path | Path to `.slang` file |
| `alias{N}` | String | Name alias for this pass |
| `filter_linear{N}` | `true`/`false` | Bilinear (true) or nearest (false) input sampling |
| `scale_type{N}` | `source`, `viewport`, `absolute` | How scale values are interpreted |
| `scale{N}` | Float | Scale factor (uniform for X and Y) |
| `scale_x{N}`, `scale_y{N}` | Float | Per-axis scale factors |
| `float_framebuffer{N}` | `true`/`false` | Use 16-bit float framebuffer for this pass |
| `srgb_framebuffer{N}` | `true`/`false` | Use sRGB framebuffer for this pass |
| `textures` | `"name1;name2"` | Declare LUT texture names |
| `name1` | Path | Path to PNG file for LUT |
| `name1_linear` | `true`/`false` | Linear filter for LUT |
| `name1_mipmap` | `true`/`false` | Generate mipmaps for LUT |
| `name1_wrap_mode` | `repeat`, `clamp_to_edge` | Wrap mode for LUT |

---

## GPU Uniform Layout

All slang-shaders receive the following built-in uniforms automatically:

```glsl
// From the UBO (std140, set=0, binding=0):
layout(std140, set = 0, binding = 0) uniform UBO {
    mat4 MVP;               // Column-major identity matrix
    vec4 SourceSize;        // .xy = input size, .zw = 1/size
    vec4 OriginalSize;      // .xy = original video frame size
    vec4 OutputSize;        // .xy = this pass output size
    vec4 FinalViewportSize; // .xy = final output viewport size
    uint FrameCount;        // Accumulated frame number
    uint FrameDirection;    // 1=forward, -1=rewind
} global;

// From push_constant (fast path):
layout(push_constant) uniform Push {
    // Declare your #pragma parameter variables here
    float myParam1;
    float myParam2;
    // ...
} params;
```

---

## Hot Reload

SlangFX polls shader files every 500ms in a background thread. When any file in the
preset (`.slangp` or any `.slang` pass) changes on disk, the plugin:

1. Re-reads all source files
2. Recompiles via Slang
3. Rebuilds GPU pipelines
4. Continues rendering with the new shader — no Premiere restart needed

This cycle completes in under 500ms for most shaders.

---

## Troubleshooting

### Plugin doesn't appear in the Effects panel

- Verify the `.prm` / `.plugin` file is in the MediaCore plug-ins directory.
- On Windows: also verify `slang.dll` is in the same directory.
- Check Premiere's **Help → About Plug-ins** for load errors.
- Make sure you compiled the PiPL resource (Windows). Missing PiPL = plugin is silently ignored.

### "Slang session not initialized"

- `SLANG_SDK_ROOT` was not set correctly or `slang.lib`/`libslang.dylib` is missing.
- Verify by running: `slangc --version` from the SDK's `bin/` directory.

### Compile error on a specific shader

- The error message in Premiere's **Effect Controls** will include the Slang diagnostic.
- Common cause: shader uses Vulkan-specific extensions not available in DXIL/MSL target.
- Fix: wrap platform-specific code in `#ifdef SLANGFX_DXIL` / `#ifdef SLANGFX_MSL`.

### "Failed to create GPU pipeline"

- Usually a root signature mismatch or unsupported DXIL feature level.
- Ensure Windows SDK 10.0.20348+ and a DX12 Feature Level 12.0+ GPU.
- Upgrade to SM 6.0 profile or higher in `SlangCompiler::Init`.

### Black output / passthrough only

- The shader compiled successfully but no `#version 450` GLSL is present.
- Slang-shaders require `#version 450` at the top of the file.
- Check the shader was actually assigned to `shader0` (and not only via `shader1`+).

### Keyframe values not updating

- Ensure parameters are not marked `PF_ParamFlag_CANNOT_TIME_VARY` in your build.
- The default in this plugin is to allow all parameters to be time-varied.

### macOS: "cannot load dylib" or SIGSEGV at startup

- `libslang.dylib` must be code-signed and in the plugin bundle's `Frameworks/` directory
  or in a system search path.
- Add a `RPATH` to the bundle: `-Wl,-rpath,@loader_path/../Frameworks`
- Or copy `libslang.dylib` to `/usr/local/lib/`.

### LUT textures not loading

- Paths in `.slangp` are relative to the preset file's directory.
- `stb_image.h` is required in `include/` — make sure it was copied before building.
- Supported formats: PNG, JPG, BMP, TGA. Most LUTs are PNG.

---

## Extending the Plugin

### Adding new parameter types

1. Detect the type in `ShaderLoader::ParsePragmaParams` via the step value and range.
2. Add a new branch in `BuildDynamicParams` in `SlangFX_Main.cpp`.
3. Read the value in `OnGPURenderFrame`'s parameter collection loop.

### Adding a Vulkan/SPIRV backend

1. Add `CompileTarget::SPIRV` support in `SlangCompiler::Init`.
2. Implement a `VulkanBackend` class inheriting from `GPUBackend`.
3. Add platform detection in the factory function `CreateGPUBackend()`.

### Supporting pass-to-pass texture aliases

The `alias{N}` field in `.slangp` is already parsed into `PassDescriptor::alias`.
To expose previous passes as named textures to later passes, extend `PipelineManager`
to bind `m_intermediates[i]` as additional SRVs matching the alias names.

---

## License

MIT License. See [LICENSE](../LICENSE).

The slang-shaders in `slang-shaders-master/` are from the libretro project
and licensed under their respective individual licenses.
