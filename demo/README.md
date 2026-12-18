# Standalone Cornell Studio RT Demo (`rt_demo.cpp`)

A self-contained Linux C++20 + Vulkan 1.3 path-tracing demo that loads `amd_fidelityfx_denoiser_dx12.dll` directly in-process via a minimal x86_64 PE64 loader (setting up a minimal `%gs` TEB/TLS block for MSVC CRT static initialization) and runs **both** `FFX_DENOISER_SIGNAL_INDIRECT_DIFFUSE` and `FFX_DENOISER_SIGNAL_INDIRECT_SPECULAR` on your Vulkan GPU.

## Dependencies

- `g++` (C++20), `cmake`, `ninja`, `vulkan-headers`, `vulkan-icd-loader`
- Patched [`dxil-spirv`](https://github.com/HansKristian-Work/dxil-spirv) (commit `53aac41815f8203dff4e081969438ed5063dbff3`) with `../patches/dxil-spirv-rdna2-wmma.patch` applied
- FidelityFX SDK headers (`api/include/ffx_api.h`, `api/include/ffx_api_types.h`, `denoisers/include/ffx_denoiser.h`)
- PengVIn RR bridge headers (`commands.hpp`, `dx12.hpp`, `pipeline.hpp`, `resources.hpp` with `../patches/05-rdna2-ray-regeneration.patch` applied)
- User-supplied `amd_fidelityfx_denoiser_dx12.dll` from FidelityFX SDK (`7539ae8b`)

## Build & Run

From a build directory containing the patched `dxil-spirv` static libraries, FFX headers, and RR bridge headers:

```bash
LIBS=$(find build/dxil-spirv -name '*.a' | sort)
g++ -O3 -std=c++20 rt_demo.cpp \
  -I. -Idxil-spirv -Idxil-spirv/third_party/SPIRV-Headers/include \
  -Wl,--start-group $LIBS -Wl,--end-group \
  -lvulkan -lpthread -o rt_demo

./rt_demo /path/to/amd_fidelityfx_denoiser_dx12.dll
```

Outputs `cornell_raw_1spp.ppm`, `cornell_basic_norr.ppm`, `cornell_rr_int8.ppm`, `cornell_rr_fp8_ref.ppm`, and `cornell_gt_256spp.ppm` along with PSNR and Vulkan GPU timestamp timings.
