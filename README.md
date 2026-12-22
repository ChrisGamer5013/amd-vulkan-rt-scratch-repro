# AMD Windows Vulkan RT scratch reservation repro

Repository: https://github.com/ChrisGamer5013/amd-vulkan-rt-scratch-repro

Standalone Vulkan ray-tracing programs that reproduce an AMD Windows Vulkan
driver issue in which large function-scope local arrays in a procedural
intersection shader cause a multi-GB per-thread scratch reservation at the
first `vkCmdTraceRaysKHR`.

The repros run directly on an unmodified AMD Software: Adrenalin Edition
installation. No additional software layers, application runtimes, or driver
configuration overrides are required.

Tested environment:

- GPU: AMD Radeon RX 7800 XT (RDNA3 / gfx1101), 16 GiB
- AMD Software: Adrenalin Edition 26.11.2
- Display driver: 32.0.32029.2010 (2026-11-18)
- Release: 26.20.29.02-261116a-206168C-AMD-Software-Adrenalin-Edition
- Vulkan driver DLL: amdvlk64.dll 9.2.10.421 (Radeon Vulkan Driver)
- Vulkan API: 1.4.359
- OS: Windows 11 x64 build 26300.10253

## Quick run

From this folder:

```powershell
.\run_repro.ps1
```

Or manually:

```powershell
# Repro A: local array vs storage buffer (raygen, 64x64, many-stage variant)
.\vkrt_test.exe 64 64 many
$env:VKRT_RAYGEN = "syn_ssbo.spv";     .\vkrt_test.exe 64 64 many
$env:VKRT_RAYGEN = "syn_local.spv";    .\vkrt_test.exe 64 64 many
$env:VKRT_RAYGEN = "syn_local32k.spv"; .\vkrt_test.exe 64 64 many
Remove-Item Env:VKRT_RAYGEN

# Repro B: SPIR-V constant-table intersection shader (16x16)
$env:ISEC_SPV = "isec_tiny.spv";   .\isec_test.exe 16 16
$env:ISEC_SPV = "isec_merged.spv"; .\isec_test.exe 16 16
# Optional slow case (>2 min cold compile on RX 7800 XT):
# $env:ISEC_SPV = "isec_orig.spv"; .\isec_test.exe 16 16
Remove-Item Env:ISEC_SPV
```

`vkrt_test.exe` reads shaders relative to its own directory (override with
`VKRT_DIR`). `VKRT_RAYGEN` selects the raygen SPIR-V (default `raygen.spv`).
`isec_test.exe` reads `ISEC_SPV` relative to its own directory when a bare
filename is given; setting `NO_TRACE=1` exits after the stack query without
submitting TraceRays.

## Expected results

`heap1` is `VkPhysicalDeviceMemoryBudgetPropertiesEXT.heapUsage[1]`
(`VK_EXT_memory_budget`). Deltas are `after-submit - before-submit`.

| Run | Stack / feature | heap1 before | heap1 after | Delta |
|---|---:|---:|---:|---:|
| `syn_ssbo.spv` 64x64 | ~0 B local stack | 43,536,384 | 44,584,960 | 1,048,576 B (1 MiB) |
| `syn_local.spv` 64x64 | 8,192 B local stack | 43,536,384 | 547,377,152 | 503,840,768 B = 8192 x 32 x 1922 |
| `syn_local32k.spv` 64x64 | 32,768 B local stack | 43,536,384 | 2,057,326,592 | 2,013,790,208 B = 32768 x 32 x 1922 |
| `isec_tiny.spv` 16x16 | intersection stack 0 B | 43,536,384 | 548,425,728 | 504,889,344 B (incl. 8 KiB raygen) |
| `isec_merged.spv` 16x16 | intersection stack 3,300 B | 47,730,688 | 779,636,736 | 731,906,048 B (incl. 8 KiB raygen) |

For the Isaac Sim 6.2.0 real-world pipeline, see `REPORT.md`: 20 of 178 RT
libraries use `isec_orig.spv` (703,284 B, 39 identical read-only 28x28 uint
local tables), reported intersection stack 114,512 B, main pipeline formula
124,000 B, scratch reservation 7,626,496,000 B (~7.10 GiB).

## Files

| Path | Purpose |
|---|---|
| `vkrt_test.cpp`, `vkrt_test.exe` | Repro A harness: BLAS/TLAS, RT pipeline, 64x64 TraceRays, memory-budget measurement |
| `isec_test.cpp`, `isec_test.exe` | Repro B harness: loads `ISEC_SPV`, creates a procedural hit group, queries `vkGetRayTracingShaderGroupStackSizeKHR`, measures heap delta |
| `raygen.spv`, `miss.spv`, `closesthit.spv` | Base RT shaders |
| `syn_ssbo.spv`, `syn_local.spv`, `syn_local32k.spv` | Synthetic raygen variants (SSBO vs 8 KiB vs 32 KiB local array) |
| `isec_tiny.spv`, `isec_merged.spv`, `isec_orig_merged.spv`, `isec_orig.spv` | Intersection shader baselines / constant-table modules |
| `shaders/` | GLSL sources for the synthetic shaders |
| `src/compile_spv.cpp` | Optional Slang glslang-based SPIR-V compiler helper (prebuilt SPIR-V is included) |
| `run_repro.ps1` | Runs the fast repro set and saves logs under `results/` |
| `results/` | Captured outputs from the tested environment |
| `REPORT.md` | Full report ready for AMD Developer Community / Adrenalin Bug Report Tool |

## Rebuilding the executables

Requires Visual Studio Build Tools C++ and Vulkan headers (`vulkan/vulkan_core.h`).

```bat
cl.exe /nologo /std:c++17 /EHsc /O2 /I"<path-to-vulkan-headers>" vkrt_test.cpp /Fe:vkrt_test.exe
cl.exe /nologo /std:c++17 /EHsc /O2 /I"<path-to-vulkan-headers>" isec_test.cpp /Fe:isec_test.exe
```

The prebuilt executables are self-contained and dynamically link only against
`vulkan-1.dll` and standard Windows runtime libraries.
