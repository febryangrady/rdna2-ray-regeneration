# AMD Ray Regeneration on RDNA 2 (`NAVI21` / RX 6900 XT)

Experimental research and working prototype running **AMD FidelityFX Ray Regeneration** (`amd_fidelityfx_denoiser_dx12.dll`, FidelityFX SDK `7539ae8b`, `mld_base_v0_wmma_fp8`) on **AMD RDNA 2** GPUs (tested on **Radeon RX 6900 XT / RADV `NAVI21`**, Linux) — without hardware WMMA (`VK_KHR_cooperative_matrix`) or hardware FP8 (`VK_EXT_shader_float8`).

![Cornell Studio 2x2 Comparison](images/comparison_2x2.png)

> **Note:** No proprietary AMD binaries (`amd_fidelityfx_denoiser_dx12.dll`) are included in this repository. Only open-source patches, shader lowering work, documentation, and the standalone Vulkan test harness are provided.

---

## How It Works

Inside `amd_fidelityfx_denoiser_dx12.dll`, only a single neural denoiser blueprint exists (`mld_base_v0_wmma_fp8`), targeting RDNA 4 16×16×16 FP8→FP32 wave-matrix intrinsics (`AmdExtD3DShaderIntrinsicsWaveMatrix*`). Full shader/graph analysis is in [docs/stage1-shader-analysis.md](docs/stage1-shader-analysis.md).

Out of 396 DXBC blobs in the DLL:
- **24 compute shaders** use FP8 WMMA (1 per U-Net layer, all Wave32 `LocalSize(32,1,1)`, 0 LDS).
- **221 shaders** use scalar FP8 ALU (already emulated in `dxil-spirv`).
- **113 shaders** are standard ALU (prepare / warp / auto-exposure / à-trous / compose).

This project adds three Wave32 software/hardware-assisted lowering paths in `dxil-spirv` ([patches/dxil-spirv-rdna2-wmma.patch](patches/dxil-spirv-rdna2-wmma.patch)):

1. **`SoftF32` (`PENGVIN_RR_MODE=f32`) — Reference Exact-Math FP8 Lowering**
   - Unpacks FP8 E4M3 → FP16 → FP32 and evaluates 16×16×16 matrix multiply-add via subgroup shuffles + `v_fma_f32`.
   - Verified **16,384 / 16,384** outputs matching CPU float64 ground truth on real DLL weights (`0` bad outputs).
2. **`SoftDot2` (`PENGVIN_RR_MODE=dot2`) — Mixed-Precision FP16 Dot2**
   - Uses `VK_VALVE_shader_mixed_float_dot_product` (`v_dot2c_f32_f16`) on RDNA 2.
3. **`SoftInt8` (`PENGVIN_RR_MODE=int8`, default on RDNA 2) — Hardware DP4a INT8 (`v_dot4_i32_i8`)**
   - **Static Weight Pre-Quantization:** When the ~820 KB embedded weight buffer is uploaded, the host bridge allocates a 3 MiB device-local buffer keeping original FP8 weights + interleaved FP32 biases untouched at `[0..1 MiB)`, pre-quantized per-row-16 INT8 weights (`[-127..127]`, 43.5–46.8 dB SNR) at `+1 MiB`, and per-row FP32 scales at `+2 MiB`.
   - **Dynamic Per-Pixel Activation Quantization:** Activations are dynamically quantized across all 16 channels per pixel on load / `Acc→B` transfer (using a single `SubgroupShuffleXor`), preserving HDR dynamic range on bright highlights and precision in dark shadows.
   - **Chained `OpSDot` / `OpSDotAccSat` (`SPV_KHR_integer_dot_product`)** compiles directly to RDNA 2 hardware `v_dot4_i32_i8`.
   - **ACO Spill Elimination:** Marking outer loops containing `SoftWmmaMulAddInt8` with `LoopControlDontUnrollMask` while flat-unrolling the 8-row inner dot loop eliminates VGPR scratch spills in all full-resolution layers (`28.27 ms → 3.79 ms`).

All **358/358** compiled shaders pass `spirv-val --target-env vulkan1.3` and compile cleanly into RADV `NAVI21` `VkPipeline`s across all three modes.

---

## Benchmarks (AMD Radeon RX 6900 XT, RADV `NAVI21`, Linux)

### 1. Real-World Workload — GTA VI via PengVIn
`2560×1440`, FSR4 Quality → Ray Regeneration Reflections internal size **`853×480`** (73 total passes, 24 WMMA passes):

| Mode | Total RR Time | WMMA (24 passes) | Non-WMMA (49 passes) | Speedup vs Stage 2 `f32` |
|---|---:|---:|---:|---:|
| Stage 2 `dot2` (initial unrolled, VGPR spills) | 28.27 ms | 28.00 ms | 0.27 ms | 0.28× |
| Stage 2 `f32` (no-spill FP8 reference) | 7.79 ms | 7.52 ms | 0.27 ms | 1.00× |
| Stage 2 `dot2` (`v_dot2c_f32_f16`) | 7.03 ms | 6.77 ms | 0.27 ms | 1.11× |
| **Stage 3 `int8` (`v_dot4_i32_i8`, default)** | **3.79–3.82 ms** | **3.53–3.54 ms** | **0.26–0.27 ms** | **2.05×** |

- Net GPU frame-time delta vs built-in denoiser: **~+3.0–3.2 ms**.
- Visual fidelity vs Stage 2 exact FP8 `f32` reference on downtown night shot: **50.16 dB PSNR** (`MAE = 0.206 / 255`, `p99 = 2.0 / 255`).

### 2. Standalone Path-Traced Cornell Studio (`960×540`, Both Indirect GI + Specular Reflections)
1 spp × 16 frames compared against 256 spp stratified path-traced Ground Truth (see [demo/](demo/)):

| Render | PSNR vs 256 spp GT | GPU Time (GI + Reflections) | Notes |
|---|---:|---:|---|
| Raw 1 spp Path Tracing (No Denoiser) | 12.96 dB | — | Heavy Monte Carlo noise |
| Classic Spatial Bilateral (No RR) | 21.96 dB | — | Blotchy fireflies & smeared highlights |
| **AMD Ray Regeneration (RX 6900 XT INT8)** | **26.44 dB** | **15.06 ms** | **45.56 dB PSNR vs FP8 ref** (`MAE = 0.595 / 255`) |
| AMD Ray Regeneration (Stage 2 FP8 `f32`) | 26.23 dB | 18.36 ms | Exact-math FP8 reference |

> **Visual note:** On high-curvature glossy spheres (e.g. the center brushed-gold sphere), AMD's denoiser softens reflections slightly relative to 256 spp Ground Truth (`23.59 dB` for exact FP8 vs `23.70 dB` for INT8; INT8 vs FP8 agrees at `42.27 dB`). This softness comes from the denoiser's spatial à-trous passes on high-variance 1 spp curved reflections rather than INT8 quantization.

---

## Repository Structure

```
.
├── patches/
│   ├── 05-rdna2-ray-regeneration.patch   # Opt-in PengVIn local patch (gated behind PENGVIN_RR_RDNA2=1)
│   └── dxil-spirv-rdna2-wmma.patch       # Standalone dxil-spirv patch (commit 53aac418)
├── demo/
│   ├── rt_demo.cpp                       # Standalone Linux Vulkan Cornell Studio path tracer + PE64 DLL loader
│   └── README.md                         # Standalone demo build & run instructions
├── docs/
│   └── stage1-shader-analysis.md         # Complete DLL DXBC/WMMA/weight-layout analysis
└── images/
    ├── comparison_2x2.png                # 2x2 side-by-side comparison
    ├── cornell_raw_1spp.png
    ├── cornell_basic_norr.png
    ├── cornell_rr_int8.png
    ├── cornell_rr_fp8_ref.png
    └── cornell_gt_256spp.png
```

---

## Usage (PengVIn Patch)

1. Drop [patches/05-rdna2-ray-regeneration.patch](patches/05-rdna2-ray-regeneration.patch) into `~/.config/PengVIn/local-patches/` (or apply it to a PengVIn checkout with `git apply`).
2. Rebuild PengVIn (normal runs remain 100% unaffected unless opted in).
3. Launch with `PENGVIN_RR_RDNA2=1`:

```bash
# Default RDNA 2 mode (hardware INT8 v_dot4_i32_i8)
PENGVIN_RR_RDNA2=1 pengvin run --set display.ray_regeneration=true

# Compare against exact-math FP8 software reference modes
PENGVIN_RR_RDNA2=1 PENGVIN_RR_MODE=dot2 pengvin run --set display.ray_regeneration=true
PENGVIN_RR_RDNA2=1 PENGVIN_RR_MODE=f32  pengvin run --set display.ray_regeneration=true

# Print per-pass GPU timestamp profiling every 60 frames
PENGVIN_RR_RDNA2=1 PENGVIN_RR_PROFILE=1 pengvin run --set display.ray_regeneration=true
```
