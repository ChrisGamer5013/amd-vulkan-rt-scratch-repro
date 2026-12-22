# AMD Windows Vulkan RT: multi-GB scratch reservation from local arrays in an intersection shader

**Status:** Ready to submit to AMD (AMD Developer Community, Game Development
category, or AMD Software Adrenalin Bug Report Tool)
**Date:** 2026-12-22
**Repro repository:** https://github.com/ChrisGamer5013/amd-vulkan-rt-scratch-repro
**Attachment:** `reports/amd_vram_scratch_repro/` (`amd_vram_scratch_repro.zip`)

---

## 1. Summary

On an unmodified AMD Windows Vulkan driver (Adrenalin 26.11.2), a ray-tracing
pipeline that contains a procedural intersection shader with large
function-scope local arrays reserves a multi-GB per-thread scratch area at the
first `vkCmdTraceRaysKHR` submission. The reservation is driven by the
worst-case per-thread stack size reported by
`vkGetRayTracingShaderGroupStackSizeKHR`, multiplied by the GPU's wave slots
(`stack_bytes * 32 lanes * 1922 wave slots` on Radeon RX 7800 XT).

Two standalone synthetic Vulkan repros are attached. Both run directly on an
unmodified AMD Software: Adrenalin Edition 26.11.2 installation, with no
driver configuration overrides (`AMD_CONFIG_DIR` and `AMD_DEBUG_DIR` unset)
and no third-party Vulkan layers:

1. A raygen shader with a dynamic-indexed local array (`float tmp[2048]` /
   `float tmp[8192]`) reserves exactly `stack_bytes * 32 * 1922` bytes of
   driver memory, while the same work using a storage buffer reserves only
   ~1 MiB.
2. A real-world-style intersection shader (`isec_orig.spv`, 703,284 bytes)
   contains 39 byte-for-byte identical read-only `28 x 28` `uint` local lookup
   tables (3,136 bytes each). The driver reports a 114,512-byte intersection
   stack. Merging the 39 identical arrays into one table (`isec_merged.spv`,
   329,676 bytes; or the lightweight `isec_orig_merged.spv`, 702,676 bytes)
   reduces the reported intersection stack to 3,300 bytes.

In Isaac Sim 6.2.0, 20 of 178 RT pipeline libraries contain this intersection
shader. The main pipeline stack is 124,000 bytes, which accounts for
`124,000 * 32 * 1922 = 7,626,496,000` bytes (~7.10 GiB) of driver scratch
memory and the observed ~7.75 GB heap jump on the first viewport frame. The
procedural shaders are not executed in the empty warehouse viewport, but the
reservation is made anyway.

---

## 2. Environment

| Item | Value |
|---|---|
| GPU | AMD Radeon RX 7800 XT (RDNA3, `gfx1101`), 16 GiB |
| AMD Software | AMD Software: Adrenalin Edition **26.11.2** |
| Windows display driver | **32.0.32029.2010** (2026-11-18) |
| Adrenalin release string | `26.20.29.02-261116a-206168C-AMD-Software-Adrenalin-Edition` |
| Vulkan driver DLL | `amdvlk64.dll` file version **9.2.10.421** (`Radeon Vulkan Driver`, DriverStore `amdvlk.inf_amd64_09bfca2c73bb290a`) |
| Vulkan API version | 1.4.359 |
| OS | Windows 11 x64, build **26300.10253** |
| Driver configuration | Default; `AMD_CONFIG_DIR` and `AMD_DEBUG_DIR` unset, no registry overrides |

The synthetic repros are plain Win32/Vulkan executables linked only against
`vulkan-1.dll`. They enumerate the AMD physical device directly and create
their own instance/device.

---

## 3. Impact

- First `vkCmdTraceRaysKHR` submit in Isaac Sim 6.2.0 warehouse allocates
  ~7.75 GB of dedicated GPU memory (heap 1 usage 0.968 GiB -> 8.479 GiB),
  even with an empty viewport and no procedural hit shaders executed.
- On a 16 GiB card this leaves only ~6-8 GiB for the actual scene, textures,
  render targets, PhysX and CUDA/HIP workloads, and pushes total usage to
  ~12.1 GB in Adrenalin.
- Without the 114,512-byte intersection class, the main pipeline formula
  drops from 124,000 bytes to 10,672 bytes, and the scratch reservation drops
  from 7.63 GB to 656 MB (~626 MiB).
- With the 39 identical tables reduced to one, the intersection stack is
  3,300 bytes and the expected main pipeline scratch reservation is
  12,788 * 32 * 1922 = 786,513,152 bytes (~750 MiB).

---

## 4. Synthetic repro A: local array vs storage buffer (raygen)

Build: `vkrt_test.exe` (source `vkrt_test.cpp`). It creates a 16-vertex BLAS,
a 1-instance TLAS, a ray-tracing pipeline, SBT, records a 64x64
`vkCmdTraceRaysKHR`, and reads
`VK_EXT_memory_budget` (`VkPhysicalDeviceMemoryBudgetPropertiesEXT.heapUsage[1]`)
before and after `vkQueueSubmit`.

Shader selection is done with `VKRT_RAYGEN=<file>.spv`; the default is
`raygen.spv`. The three test shaders are:

- `syn_local.spv`: dynamic-indexed `float tmp[2048]` (8 KiB local array).
- `syn_local32k.spv`: dynamic-indexed `float tmp[8192]` (32 KiB local array).
- `syn_ssbo.spv`: identical arithmetic reading/writing the output storage
  buffer instead of a local array.

Measured on the environment above (16x16/64x64 as noted, `many` pipeline
variant, `heap1` usage in bytes):

| Shader | Stack per thread | heap1 before | heap1 after | Delta | Formula check |
|---|---:|---:|---:|---:|---|
| `syn_ssbo.spv` | ~0 | 43,536,384 | 44,584,960 | **1,048,576 B** (~1 MiB) | ~zero scratch reservation |
| `syn_local.spv` (8 KiB) | 8,192 B | 43,536,384 | 547,377,152 | **503,840,768 B** | 8,192 * 32 * 1,922 = 503,840,768 |
| `syn_local32k.spv` (32 KiB) | 32,768 B | 43,536,384 | 2,057,326,592 | **2,013,790,208 B** | 32,768 * 32 * 1,922 = 2,013,790,208 |
| default `raygen.spv` (8 KiB) | 8,192 B | 43,536,384 | 547,377,152 | **503,840,768 B** | same |

Reproduce:

```powershell
cd reports\amd_vram_scratch_repro
.\vkrt_test.exe 64 64 many
$env:VKRT_RAYGEN = "syn_ssbo.spv";     .\vkrt_test.exe 64 64 many
$env:VKRT_RAYGEN = "syn_local.spv";    .\vkrt_test.exe 64 64 many
$env:VKRT_RAYGEN = "syn_local32k.spv"; .\vkrt_test.exe 64 64 many
```

Raw logs are in `reports/amd_vram_scratch_repro/results/vkrt_*.txt`.

---

## 5. Synthetic repro B: SPIR-V constant-table intersection shader

Build: `isec_test.exe` (source `isec_test.cpp`, derived from `vkrt_test.cpp`).
It loads an intersection shader from `ISEC_SPV=<file>.spv`, creates a
4-stage/4-group pipeline with a procedural hit group (intersection +
closest-hit), queries `vkGetRayTracingShaderGroupStackSizeKHR`, then submits a
16x16 `vkCmdTraceRaysKHR` and measures the `heap1` delta.

### 5.1 SPIR-V modules

| File | Size | Description |
|---|---:|---|
| `isec_orig.spv` | 703,284 B | Original intersection-stage SPIR-V (entry `IntersectionKHR`); 39 byte-identical read-only `28 x 28` `uint` local arrays (784 values each, 3,136 B each, 101 unique `uint` constants); read-only via `OpAccessChain` + `OpLoad`; zero stores through the access chains. SHA-256 `f8fe46c32e452caef507125ad4499001ebc80a810c2279593c25ad9fb82c5e49`. |
| `isec_merged.spv` | 329,676 B | SPIRV-Tools optimized + identical constant-table arrays merged to one. |
| `isec_orig_merged.spv` | 702,676 B | Lightweight binary SPIR-V pass only: 39 identical read-only arrays redirected to one shared array, no other optimization. |
| `isec_tiny.spv` | 684 B | Minimal intersection shader (`reportIntersectionEXT`) baseline. |

All modules are also published in the repro repository:
https://github.com/ChrisGamer5013/amd-vulkan-rt-scratch-repro

### 5.2 Measured stack and memory

`isec_test.exe 16 16` on the environment above:

| `ISEC_SPV` | Reported group 3 intersection stack | heap1 before | heap1 after | Delta |
|---|---:|---:|---:|---:|
| `isec_tiny.spv` | 0 B | 43,536,384 | 548,425,728 | 504,889,344 B (dominated by the harness's 8 KiB raygen stack) |
| `isec_merged.spv` | **3,300 B** | 47,730,688 | 779,636,736 | **731,906,048 B** |
| `isec_orig.spv` | **114,512 B** (measured in Isaac Sim RT pipeline; 20 libraries) | n/a | n/a | first TraceRays jump ~7.75 GB |

`isec_orig_merged.spv` (lightweight 39 -> 1 table merge only, no other
optimization) is included for driver-team inspection; its cold pipeline
compile exceeded 9 minutes in the single-thread synthetic harness on RX 7800
XT, so no completed synthetic stack measurement is reported for it. The
same 39 -> 1 table merge reduced the reported intersection stack to 3,300 B
in the optimized `isec_merged.spv` run above. `isec_orig.spv` itself also has
a long cold compile; the 114,512 B value above was measured from the Isaac
Sim RT pipeline on the same driver.

The `isec_merged.spv` run also reports `STACK group=0 gen=8192` for the
harness raygen shader (8 KiB local array), so the 731,906,048 B delta is the
combined raygen + procedural hit-group scratch reservation; the intersection
stack itself is 3,300 B instead of 114,512 B.

### 5.3 Isaac Sim 6.2.0 pipeline measurements

- 178 RT pipeline libraries; 20 libraries have `maxIsec = 114,512 B`
  (all use the same 703,284-byte `isec_orig.spv` module; they differ only in
  closest-hit/any-hit modules with small stacks: chit 340 B, any-hit 592 B,
  miss 1,776 B, raygen 3,568 B).
- Main pipeline formula: `3568 + max(340, 1776, 114512 + 592) + 3 * 1776 = 124,000 B`.
- Scratch reservation: `124,000 * 32 * 1,922 = 7,626,496,000 B` (~7.10 GiB),
  matching the observed ~7.75 GB heap jump.
- Without the 114,512 B intersection class: `3568 + max(340, 1776, 992 + 592) + 3 * 1776 = 10,672 B`;
  scratch `10,672 * 32 * 1,922 = 656,370,688 B` (~626 MiB).
- With the 39 -> 1 table merge (`isec_merged.spv`): `3568 + max(340, 1776, 3300 + 592) + 3 * 1776 = 12,788 B`;
  expected scratch `12,788 * 32 * 1,922 = 786,513,152 B` (~750 MiB).

---

## 6. Request to AMD

The local arrays are genuine shader storage in the SPIR-V, but in this case
39 copies are byte-for-byte identical read-only lookup tables produced by
inlining. The Windows Vulkan pipeline compiler reports a 114,512-byte
intersection stack for the module, and the driver reserves worst-case scratch
memory for all waves at the first trace, even when the procedural hit group is
never executed.

Please consider one or more of:

1. Deduplicating byte-identical read-only function-scope constant-table
   arrays during SPIR-V compilation, or folding them into one shared constant
   table, so the stack drops to ~3,300 B.
2. Avoiding reservation of scratch memory for procedural hit groups that are
   not referenced by the bound pipeline/SBT, or allowing the application to
   opt out of worst-case scratch reservation.
3. Confirming whether a supported driver setting can bound the scratch
   reservation without recompiling the pipeline.

The synthetic repros and all SPIR-V modules are attached. Both run directly
on an unmodified AMD Software: Adrenalin Edition 26.11.2 installation and do
not require any third-party layers or runtimes.

---

## 7. Attachments

`reports/amd_vram_scratch_repro/` (also zipped as
`reports/amd_vram_scratch_repro.zip`):

- `vkrt_test.exe`, `vkrt_test.cpp` — synthetic local-array vs SSBO harness.
- `isec_test.exe`, `isec_test.cpp` — intersection-stack/constant-table harness.
- `raygen.spv`, `syn_local.spv`, `syn_local32k.spv`, `syn_ssbo.spv`,
  `miss.spv`, `closesthit.spv`, `isec_tiny.spv`, `isec_merged.spv`,
  `isec_orig_merged.spv`, `isec_orig.spv`.
- `shaders/` — GLSL sources for all synthetic shaders.
- `src/compile_spv.cpp` — optional shader compiler helper (requires
  `slang-glslang.dll`; prebuilt SPIR-V files are included, so not needed to
  reproduce).
- `run_repro.ps1` — runs the fast repro set and prints memory deltas.
- `results/` — captured outputs from the runs above.
- `SHA256SUMS.txt` — hashes of all attached files.
