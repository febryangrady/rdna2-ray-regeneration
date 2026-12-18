# Stage 1 — Shader & Graph Analysis (`amd_fidelityfx_denoiser_dx12.dll`)

## 1. Shader Inventory (396 DXBC Blobs, 93 Pass Names)
Extracted all **396 DXBC containers** (7.49 MB of the 8.99 MB DLL) and translated them through PengVIn's `dxil-spirv` configuration (`pipeline.hpp`):

| Category | Count | Details | RDNA 2 Requirement |
|---|---:|---|---|
| **WMMA (`CooperativeMatrixKHR` + FP8)** | **24** | 1 shader per U-Net layer (`mld_base_v0_wmma_fp8_{in,down,bt,up,final}*`). Every shader is `LocalSize(32,1,1)` (Wave32), 0 LDS, 3 bindings (weights SSBO, activations SSBO, constants UBO). | **Needs Stage 2 software WMMA lowering** (and Stage 3 INT8 `dot4`) |
| **Scalar FP8 ALU (no WMMA)** | **221** | Pre/post-processing permutations: `PreFilter3x3`, `Warp`, `BakeMasks`, `FinalizeUnet`, `Atrous0..3` (38 unused multi-signal permutations fail PengVIn's 32-descriptor remapper; 0 of those 38 use AGS/WMMA). | **Already handled** by `dxil-spirv`'s `!wmma_fp8` software FP8↔FP16/F32 helpers (`ScalarFP8toFP16` / `ScalarFP16toFP8`) |
| **Plain ALU (no WMMA, no FP8)** | **113** | All AO/Shadow passes (`mld_ao_v0_*`, `mld_dlv_v0_*`, `mld_so_v0_*`), `AutoExposureEx`, `BlurExposureX/Y`, `PreFilterX/Y`, `ComposeRaw`, and all 34 `*_clear`/`*_clear_x` padding passes. | **Runs natively on RDNA 2** |

> **Key takeaway:** Only **24 shaders** use WMMA, and Shadows (`mld_ao_v0_*`) uses **zero** WMMA or FP8.

---

## 2. Exact Cooperative Matrix Usage Across All 24 WMMA Shaders
Auditing all 24 WMMA shaders reveals an exceptionally clean, uniform pattern:

- **Exactly 3 matrix types** (all Wave32, `16×16` = 256 elements = **8 elements/lane**):
  1. `MatrixA` (`fp8e4m3`, `use=0`): Always loaded `RowMajor` from read-only weights SSBO (`Binding 0`), stride ∈ `{16, 32, 48, 64, 96, 128, 256}` bytes.
  2. `MatrixB` (`fp8e4m3`, `use=1`): Always loaded & stored `ColumnMajor` from/to activations SSBO (`Binding 1`), stride ∈ `{16, 32, 48, 64, 96, 128}` bytes.
  3. `MatrixAcc` (`f32`, `use=2`): Always loaded `ColumnMajor` with **stride = 0** (broadcasting a 16-element `f32` bias vector across all 16 columns).
- **Allowed operations:**
  - `OpCooperativeMatrixLoadKHR` (SSBO only — **no LDS loads**)
  - `OpCooperativeMatrixStoreKHR` (SSBO only — **no LDS stores**)
  - `OpCooperativeMatrixMulAddKHR` (`D[f32] = A[fp8] × B[fp8] + C[f32]`, `16×16×16`)
  - `OpCooperativeMatrixLengthKHR` (always 8 in Wave32)
  - Element-wise extract/insert on `MatrixAcc` (ReLU `max(x, 0)` and residual `+` add)
  - `CoopMatTransfer` (`Acc[f32] ↔ B[fp8]`) + `CoopMatSaturationFixup` (inf clamping)
  - **Zero** `WaveMatrixFill`, **zero** `WaveMatrixElementWiseArith`, **zero** `A↔B` transposes!

---

## 3. U-Net Architecture, Weights & Compute Cost Breakdown
- **Embedded weight blob**: Found at DLL file offset `0x783fb0`, total size **~820 KB** (`0..819,776` bytes) — fits entirely inside RDNA 2's L2/Infinity Cache! Weights are FP8 E4M3 (e.g., `in_0` conv1: range `[-3.0, +2.25]`, `std=0.292`), biases are FP32.
- **5-level ConvNeXt-style U-Net** (3×3 grouped spatial conv + 1×1 expand `C→2C` + ReLU + 1×1 project `2C→C` + residual):

| Pyramid Level | Resolution (vs RR size) | Channels | WMMA Passes | Share of Total WMMA FLOPs |
|---|---|---:|---|---:|
| **Level 0 (Full)** | `1×` (`1280×720` @ 1440p Refl) | 16 | `in_0`, `in_1`, `in_2`, `down_0_enc`, `up_3`, `final_0` (6) | **~62%** |
| **Level 1 (Half)** | `1/2×` (`1/4` pixels) | 32 | `down_0`, `down_1_enc`, `up_2`, `up_3_enc` (4) | **~18%** |
| **Level 2 (Quarter)** | `1/4×` (`1/16` pixels) | 48 | `down_1`, `down_2_enc`, `up_1`, `up_2_enc` (4) | **~8%** |
| **Level 3 (1/8)** | `1/8×` (`1/64` pixels) | 64 | `down_2`, `down_3_enc`, `up_0`, `up_1_enc` (4) | **~4%** |
| **Level 4 (1/16 Bottleneck)** | `1/16×` (`1/256` pixels) | 128 | `down_3`, `bt_enc_0..3`, `up_0_enc` (6) | **~8%** |

- **Compute budget estimate** for Reflections at `1280×720` (~921k pixels, ~6.5M `16×16×16` matmuls ≈ **~53 GFLOPs**):
  - RX 6900 XT peak: ~23.5 TFLOPs FP32 / ~47 TFLOPs FP16 / ~94 TOPS INT8 DP4a → theoretical compute floor ~2.2 ms (FP32) / ~1.1 ms (FP16) / ~0.56 ms (INT8).
  - Diffuse runs at quarter-res (`640×360` @ 1440p) → 4× cheaper.
