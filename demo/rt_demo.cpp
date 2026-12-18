#include "commands.hpp"
#include <algorithm>
#include <asm/prctl.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#define __declspec(x)
#include "denoisers/include/ffx_denoiser.h"
#undef __declspec

// ============================================================================
// Minimal Linux x86_64 PE64 Loader for amd_fidelityfx_denoiser_dx12.dll
// ============================================================================
namespace peload {

static int g_d3d12_token = 1;
static int g_amdxc_token = 2;

static void *WIN stub_malloc(size_t n) { return std::malloc(n); }
static void *WIN stub_calloc(size_t a, size_t b) { return std::calloc(a, b); }
static void WIN stub_free(void *p) { std::free(p); }
static void *WIN stub_memcpy(void *d, const void *s, size_t n) { return std::memcpy(d, s, n); }
static void *WIN stub_memmove(void *d, const void *s, size_t n) { return std::memmove(d, s, n); }
static void *WIN stub_memset(void *d, int v, size_t n) { return std::memset(d, v, n); }
static int WIN stub_memcmp(const void *a, const void *b, size_t n) { return std::memcmp(a, b, n); }
static float WIN stub_tanf(float x) { return std::tan(x); }
static int WIN stub_zero() { return 0; }
static int WIN stub_one() { return 1; }

static void WIN stub_initterm(void (**a)(), void (**b)()) {
    for (auto p = a; p < b; ++p)
        if (*p) ((void(WIN *)())(*p))();
}
static int WIN stub_initterm_e(int (**a)(), int (**b)()) {
    for (auto p = a; p < b; ++p)
        if (*p) {
            int r = ((int(WIN *)())(*p))();
            if (r) return r;
        }
    return 0;
}
static int WIN stub_getenv_s(size_t *ret, char *buf, size_t sz, const char *name) {
    const char *v = std::getenv(name ? name : "");
    if (!v) {
        if (ret) *ret = 0;
        if (buf && sz) buf[0] = 0;
        return 0;
    }
    size_t len = std::strlen(v) + 1;
    if (ret) *ret = len;
    if (buf && sz >= len) std::memcpy(buf, v, len);
    return 0;
}
static int WIN stub_strncpy_s(char *dst, size_t dsz, const char *src, size_t cnt) {
    if (!dst || !dsz) return 22;
    size_t n = 0;
    if (src) {
        size_t slen = std::strlen(src);
        n = (cnt == (size_t)-1) ? slen : std::min(slen, cnt);
        if (n >= dsz) n = dsz - 1;
        std::memcpy(dst, src, n);
    }
    dst[n] = 0;
    return 0;
}
static int WIN stub_wcscpy_s(uint16_t *dst, size_t dsz, const uint16_t *src) {
    if (!dst || !dsz) return 22;
    size_t i = 0;
    if (src) while (src[i] && i + 1 < dsz) { dst[i] = src[i]; ++i; }
    dst[i] = 0;
    return 0;
}
static int WIN stub_wcstombs_s(size_t *out, char *dst, size_t dsz, const uint16_t *src, size_t maxc) {
    size_t i = 0;
    if (src) while (src[i] && (maxc == (size_t)-1 || i < maxc)) { if (dst && i + 1 < dsz) dst[i] = char(src[i] & 0x7f); ++i; }
    if (dst && dsz) dst[std::min(i, dsz - 1)] = 0;
    if (out) *out = i + 1;
    return 0;
}
static int WIN stub_mb_to_wc(uint32_t, uint32_t, const char *src, int srclen, uint16_t *dst, int dstlen) {
    if (!src) return 0;
    int len = srclen < 0 ? int(std::strlen(src)) + 1 : srclen;
    if (!dst || dstlen == 0) return len;
    int n = std::min(len, dstlen);
    for (int i = 0; i < n; ++i) dst[i] = uint8_t(src[i]);
    return n;
}
static int WIN stub_wc_to_mb(uint32_t, uint32_t, const uint16_t *src, int srclen, char *dst, int dstlen, const char *, int *) {
    if (!src) return 0;
    int len = 0;
    if (srclen < 0) { while (src[len]) ++len; ++len; } else len = srclen;
    if (!dst || dstlen == 0) return len;
    int n = std::min(len, dstlen);
    for (int i = 0; i < n; ++i) dst[i] = char(src[i] & 0x7f);
    return n;
}
static int16_t WIN stub_fdclass(float x) { return std::isnan(x) ? 2 : std::isinf(x) ? 1 : x == 0.0f ? 0 : -1; }
static int16_t WIN stub_dclass(double x) { return std::isnan(x) ? 2 : std::isinf(x) ? 1 : x == 0.0 ? 0 : -1; }
static int WIN stub_fdsign(float x) { return std::signbit(x) ? 1 : 0; }
static int WIN stub_dsign(double x) { return std::signbit(x) ? 1 : 0; }

static void *WIN stub_GetModuleHandleA(const char *name) {
    if (!name) return nullptr;
    if (strcasecmp(name, "d3d12.dll") == 0) return &g_d3d12_token;
    if (strcasecmp(name, "amdxc64.dll") == 0) return &g_amdxc_token;
    return nullptr;
}
static void *WIN stub_GetModuleHandleW(const uint16_t *name) {
    if (!name) return nullptr;
    std::string s;
    for (int i = 0; name[i]; ++i) s.push_back(char(name[i] & 0x7f));
    return stub_GetModuleHandleA(s.c_str());
}
static void *WIN stub_GetProcAddress(void *mod, const char *sym) {
    if (!sym || uintptr_t(sym) < 65536) return nullptr;
    if (mod == &g_amdxc_token && std::strcmp(sym, "AmdExtD3DCreateInterface") == 0)
        return reinterpret_cast<void *>(rr::amdInterface);
    if (mod == &g_d3d12_token && std::strcmp(sym, "D3D12SerializeRootSignature") == 0)
        return reinterpret_cast<void *>(rr::serialize);
    return nullptr;
}
static void WIN stub_QueryPerf(int64_t *out) { if (out) *out = 1000000; }
static void *WIN stub_callnewh(size_t) { return nullptr; }
static void WIN stub_throw_err() { std::fprintf(stderr, "[PE] fatal stub\n"); std::abort(); }

struct LoadedDll {
    uint8_t *base{};
    size_t size{};
    std::unordered_map<std::string, void *> exports;
};

static void *resolveImport(const std::string &name) {
    if (name == "CreateDXGIFactory2") return reinterpret_cast<void *>(rr::factory);
    if (name == "GetModuleHandleA") return reinterpret_cast<void *>(stub_GetModuleHandleA);
    if (name == "GetModuleHandleW") return reinterpret_cast<void *>(stub_GetModuleHandleW);
    if (name == "GetProcAddress") return reinterpret_cast<void *>(stub_GetProcAddress);
    if (name == "malloc") return reinterpret_cast<void *>(stub_malloc);
    if (name == "calloc") return reinterpret_cast<void *>(stub_calloc);
    if (name == "free") return reinterpret_cast<void *>(stub_free);
    if (name == "memcpy") return reinterpret_cast<void *>(stub_memcpy);
    if (name == "memmove") return reinterpret_cast<void *>(stub_memmove);
    if (name == "memset") return reinterpret_cast<void *>(stub_memset);
    if (name == "memcmp") return reinterpret_cast<void *>(stub_memcmp);
    if (name == "tanf") return reinterpret_cast<void *>(stub_tanf);
    if (name == "_initterm") return reinterpret_cast<void *>(stub_initterm);
    if (name == "_initterm_e") return reinterpret_cast<void *>(stub_initterm_e);
    if (name == "getenv_s") return reinterpret_cast<void *>(stub_getenv_s);
    if (name == "strncpy_s") return reinterpret_cast<void *>(stub_strncpy_s);
    if (name == "wcscpy_s") return reinterpret_cast<void *>(stub_wcscpy_s);
    if (name == "wcstombs_s") return reinterpret_cast<void *>(stub_wcstombs_s);
    if (name == "MultiByteToWideChar") return reinterpret_cast<void *>(stub_mb_to_wc);
    if (name == "WideCharToMultiByte") return reinterpret_cast<void *>(stub_wc_to_mb);
    if (name == "_fdclass") return reinterpret_cast<void *>(stub_fdclass);
    if (name == "_dclass" || name == "_ldclass") return reinterpret_cast<void *>(stub_dclass);
    if (name == "_fdsign") return reinterpret_cast<void *>(stub_fdsign);
    if (name == "_dsign" || name == "_ldsign") return reinterpret_cast<void *>(stub_dsign);
    if (name == "QueryPerformanceCounter") return reinterpret_cast<void *>(stub_QueryPerf);
    if (name == "_callnewh") return reinterpret_cast<void *>(stub_callnewh);
    if (name == "_CxxThrowException" || name == "__std_terminate" || name == "_purecall" ||
        name == "_invoke_watson" || name.find("_Xbad_alloc") != std::string::npos ||
        name.find("_Xlength_error") != std::string::npos || name.find("_Throw_Cpp_error") != std::string::npos)
        return reinterpret_cast<void *>(stub_throw_err);
    if (name == "DisableThreadLibraryCalls" || name == "IsProcessorFeaturePresent")
        return reinterpret_cast<void *>(stub_one);
    return reinterpret_cast<void *>(stub_zero);
}

static LoadedDll load(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("Cannot open DLL: " + path);
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(f)), {});

    auto u16 = [&](size_t o) { uint16_t v; std::memcpy(&v, raw.data() + o, 2); return v; };
    auto u32 = [&](size_t o) { uint32_t v; std::memcpy(&v, raw.data() + o, 4); return v; };
    auto u64 = [&](size_t o) { uint64_t v; std::memcpy(&v, raw.data() + o, 8); return v; };

    uint32_t pe = u32(0x3c);
    uint16_t numSec = u16(pe + 6);
    uint16_t optSz = u16(pe + 20);
    uint32_t opt = pe + 24;
    uint64_t prefBase = u64(opt + 24);
    uint32_t imgSize = u32(opt + 56);
    uint32_t hdrSize = u32(opt + 60);
    uint32_t entryRva = u32(opt + 16);

    void *mem = mmap(reinterpret_cast<void *>(prefBase), imgSize, PROT_READ | PROT_WRITE | PROT_EXEC,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED)
        mem = mmap(nullptr, imgSize, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) throw std::runtime_error("mmap failed");
    uint8_t *base = static_cast<uint8_t *>(mem);
    std::memcpy(base, raw.data(), hdrSize);

    uint32_t secOff = opt + optSz;
    for (uint16_t i = 0; i < numSec; ++i) {
        uint32_t o = secOff + i * 40;
        uint32_t va = u32(o + 12), rsz = u32(o + 16), rptr = u32(o + 20);
        if (rsz && rptr + rsz <= raw.size()) std::memcpy(base + va, raw.data() + rptr, rsz);
    }

    int64_t delta = int64_t(uintptr_t(base)) - int64_t(prefBase);
    uint32_t relRva = u32(opt + 112 + 5 * 8), relSz = u32(opt + 112 + 5 * 8 + 4);
    if (delta != 0 && relRva && relSz) {
        uint8_t *p = base + relRva, *end = p + relSz;
        while (p < end) {
            uint32_t pageRva, blkSz;
            std::memcpy(&pageRva, p, 4);
            std::memcpy(&blkSz, p + 4, 4);
            if (blkSz < 8) break;
            for (uint32_t i = 0; i < (blkSz - 8) / 2; ++i) {
                uint16_t e;
                std::memcpy(&e, p + 8 + i * 2, 2);
                if ((e >> 12) == 10) *reinterpret_cast<uint64_t *>(base + pageRva + (e & 0xfff)) += delta;
            }
            p += blkSz;
        }
    }

    uint32_t impRva = u32(opt + 112 + 1 * 8);
    if (impRva) {
        for (uint32_t off = impRva;; off += 20) {
            uint32_t ilt, nameRva, iat;
            std::memcpy(&ilt, base + off, 4);
            std::memcpy(&nameRva, base + off + 12, 4);
            std::memcpy(&iat, base + off + 16, 4);
            if (!nameRva) break;
            uint64_t *src = reinterpret_cast<uint64_t *>(base + (ilt ? ilt : iat));
            uint64_t *dst = reinterpret_cast<uint64_t *>(base + iat);
            for (; *src; ++src, ++dst) {
                if (*src & (1ULL << 63)) *dst = reinterpret_cast<uintptr_t>(stub_zero);
                else *dst = reinterpret_cast<uintptr_t>(resolveImport(reinterpret_cast<const char *>(base + (*src) + 2)));
            }
        }
    }

    alignas(4096) static uint8_t g_teb[4096]{};
    alignas(4096) static uint8_t g_tls_slot[4096]{};
    static void *g_tls_ptrs[64]{g_tls_slot};
    uint32_t tlsRva = u32(opt + 112 + 9 * 8);
    if (tlsRva) {
        uint64_t tlsStart, tlsEnd, tlsIdxAddr;
        std::memcpy(&tlsStart, base + tlsRva + 0, 8);
        std::memcpy(&tlsEnd, base + tlsRva + 8, 8);
        std::memcpy(&tlsIdxAddr, base + tlsRva + 16, 8);
        if (tlsEnd > tlsStart && tlsEnd - tlsStart <= sizeof(g_tls_slot))
            std::memcpy(g_tls_slot, reinterpret_cast<const void *>(tlsStart), tlsEnd - tlsStart);
        if (tlsIdxAddr) *reinterpret_cast<uint32_t *>(tlsIdxAddr) = 0;
    }
    uint64_t teb_addr = reinterpret_cast<uintptr_t>(g_teb);
    uint64_t stack_hi = reinterpret_cast<uintptr_t>(&entryRva) + 65536;
    uint64_t stack_lo = reinterpret_cast<uintptr_t>(&entryRva) - 1048576;
    uint64_t tls_arr = reinterpret_cast<uintptr_t>(g_tls_ptrs);
    std::memcpy(g_teb + 0x08, &stack_hi, 8);
    std::memcpy(g_teb + 0x10, &stack_lo, 8);
    std::memcpy(g_teb + 0x30, &teb_addr, 8);
    std::memcpy(g_teb + 0x58, &tls_arr, 8);
    syscall(SYS_arch_prctl, ARCH_SET_GS, teb_addr);

    if (entryRva) reinterpret_cast<int(WIN *)(void *, uint32_t, void *)>(base + entryRva)(base, 1, nullptr);

    LoadedDll out{base, imgSize, {}};
    uint32_t expRva = u32(opt + 112);
    if (expRva) {
        uint32_t numNames, fnRva, nmRva, ordRva;
        std::memcpy(&numNames, base + expRva + 24, 4);
        std::memcpy(&fnRva, base + expRva + 28, 4);
        std::memcpy(&nmRva, base + expRva + 32, 4);
        std::memcpy(&ordRva, base + expRva + 36, 4);
        auto *fns = reinterpret_cast<uint32_t *>(base + fnRva);
        auto *nms = reinterpret_cast<uint32_t *>(base + nmRva);
        auto *ords = reinterpret_cast<uint16_t *>(base + ordRva);
        for (uint32_t i = 0; i < numNames; ++i)
            out.exports[reinterpret_cast<const char *>(base + nms[i])] = base + fns[ords[i]];
    }
    return out;
}

} // namespace peload

// ============================================================================
// Classic Cornell Box + Glossy PBR Objects — Full Path-Traced GI + Reflections
// ============================================================================
struct Vec3 {
    float x, y, z;
    Vec3 operator+(Vec3 o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec3 operator-(Vec3 o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator*(Vec3 o) const { return {x * o.x, y * o.y, z * o.z}; }
    Vec3 operator/(float s) const { return {x / s, y / s, z / s}; }
};
static inline Vec3 operator*(float s, Vec3 v) { return v * s; }
static inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline Vec3 cross(Vec3 a, Vec3 b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static inline float length(Vec3 v) { return std::sqrt(dot(v, v)); }
static inline Vec3 normalize(Vec3 v) { float l = length(v); return l > 1e-8f ? v / l : Vec3{0, 1, 0}; }
static inline Vec3 reflect(Vec3 i, Vec3 n) { return i - 2.0f * dot(i, n) * n; }
static inline float clampf(float x, float a, float b) { return std::max(a, std::min(b, x)); }

static inline uint32_t pcg(uint32_t &s) {
    s = s * 747796405u + 2891336453u;
    uint32_t w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}
static inline float randf(uint32_t &s) { return float(pcg(s)) * (1.0f / 4294967296.0f); }

static inline void octEncode(Vec3 n, float &ox, float &oy) {
    float s = std::fabs(n.x) + std::fabs(n.y) + std::fabs(n.z);
    float x = n.x / s, y = n.y / s;
    if (n.z < 0.0f) {
        float nx = (1.0f - std::fabs(y)) * (x >= 0.0f ? 1.0f : -1.0f);
        float ny = (1.0f - std::fabs(x)) * (y >= 0.0f ? 1.0f : -1.0f);
        x = nx; y = ny;
    }
    ox = x * 0.5f + 0.5f;
    oy = y * 0.5f + 0.5f;
}

static uint16_t f32ToF16(float f) {
    uint32_t x;
    std::memcpy(&x, &f, 4);
    uint32_t sign = (x >> 16) & 0x8000u;
    int exp = int((x >> 23) & 0xff) - 127 + 15;
    uint32_t mant = x & 0x7fffffu;
    if (exp <= 0) {
        if (exp < -10) return uint16_t(sign);
        mant |= 0x800000u;
        return uint16_t(sign | (mant >> (14 - exp)));
    }
    if (exp >= 31) return uint16_t(sign | 0x7bffu);
    return uint16_t(sign | (exp << 10) | (mant >> 13));
}
static float f16ToF32(uint16_t h) {
    uint32_t sign = (uint32_t(h & 0x8000u)) << 16;
    uint32_t exp = (h >> 10) & 0x1fu;
    uint32_t mant = h & 0x3ffu;
    uint32_t out;
    if (exp == 0) {
        if (mant == 0) out = sign;
        else {
            exp = 1;
            while (!(mant & 0x400u)) { mant <<= 1; exp--; }
            mant &= 0x3ffu;
            out = sign | ((exp + 127 - 15) << 23) | (mant << 13);
        }
    } else if (exp == 31) out = sign | 0x7f800000u | (mant << 13);
    else out = sign | ((exp + 127 - 15) << 23) | (mant << 13);
    float f;
    std::memcpy(&f, &out, 4);
    return f;
}

struct Hit {
    float t = 1e20f;
    Vec3 p{}, n{};
    Vec3 diffuse{0, 0, 0};
    Vec3 specF0{0.04f, 0.04f, 0.04f};
    Vec3 emission{0, 0, 0};
    float roughness = 0.5f;
    bool hit = false;
};

struct Box {
    Vec3 bmin, bmax;
    Vec3 diffuse, specF0;
    float roughness;
    float rotY; // radians around Y centered at box center
};

static bool intersectBox(Vec3 ro, Vec3 rd, const Box &bx, Hit &best) {
    Vec3 c = (bx.bmin + bx.bmax) * 0.5f;
    Vec3 half = (bx.bmax - bx.bmin) * 0.5f;
    float cs = std::cos(-bx.rotY), sn = std::sin(-bx.rotY);
    auto rot = [&](Vec3 v) -> Vec3 { return {v.x * cs - v.z * sn, v.y, v.x * sn + v.z * cs}; };
    auto unrot = [&](Vec3 v) -> Vec3 { return {v.x * cs + v.z * sn, v.y, -v.x * sn + v.z * cs}; };
    Vec3 rlo = rot(ro - c), rld = rot(rd);
    float tmin = 1e-4f, tmax = best.t;
    Vec3 nmin{0, 1, 0};
    for (int a = 0; a < 3; ++a) {
        float o = a == 0 ? rlo.x : a == 1 ? rlo.y : rlo.z;
        float d = a == 0 ? rld.x : a == 1 ? rld.y : rld.z;
        float h = a == 0 ? half.x : a == 1 ? half.y : half.z;
        if (std::fabs(d) < 1e-7f) {
            if (o < -h || o > h) return false;
        } else {
            float t1 = (-h - o) / d, t2 = (h - o) / d;
            float sgn = -1.0f;
            if (t1 > t2) { std::swap(t1, t2); sgn = 1.0f; }
            if (t1 > tmin) {
                tmin = t1;
                nmin = {a == 0 ? sgn : 0.0f, a == 1 ? sgn : 0.0f, a == 2 ? sgn : 0.0f};
            }
            tmax = std::min(tmax, t2);
            if (tmin > tmax) return false;
        }
    }
    best.hit = true; best.t = tmin; best.p = ro + rd * tmin;
    best.n = normalize(unrot(nmin));
    best.diffuse = bx.diffuse; best.specF0 = bx.specF0; best.roughness = bx.roughness; best.emission = {0, 0, 0};
    return true;
}

struct Sphere {
    Vec3 c;
    float r;
    Vec3 diffuse, specF0, emission;
    float roughness;
};

// Classic Cornell Box architecture (tall white matte block + glossy dark block + PBR spheres + glossy stone floor)
static const Box kBoxes[] = {
    // Tall matte white/plaster Cornell monolith (left-back, catches rich red GI color bleed!)
    {{-2.05f, 0.0f, -1.65f}, {-0.75f, 2.25f, -0.35f}, {0.72f, 0.70f, 0.67f}, {0.04f, 0.04f, 0.04f}, 0.78f, 0.30f},
    // Short satin obsidian pedestal (right-front, glossy roughness 0.22)
    {{ 0.65f, 0.0f, -0.15f}, { 1.85f, 1.00f,  1.05f}, {0.06f, 0.065f, 0.08f}, {0.32f, 0.34f, 0.38f}, 0.22f, -0.28f},
};

static const Sphere kSpheres[] = {
    // Hero center brushed gold sphere (roughness 0.24 -> classic noisy glossy reflections!)
    {{-0.15f, 0.72f,  0.55f}, 0.72f, {0.03f, 0.02f, 0.005f}, {0.92f, 0.68f, 0.26f}, {0, 0, 0}, 0.24f},
    // Satin cobalt/silver sphere resting on top of the obsidian pedestal (roughness 0.30)
    {{ 1.25f, 1.54f,  0.45f}, 0.54f, {0.04f, 0.08f, 0.14f},  {0.68f, 0.80f, 0.96f}, {0, 0, 0}, 0.30f},
    // Matte ceramic ivory sphere on front-left floor (shows GI bounce from red wall + floor!)
    {{-1.45f, 0.48f,  1.15f}, 0.48f, {0.76f, 0.74f, 0.70f},  {0.08f, 0.08f, 0.08f}, {0, 0, 0}, 0.42f},
};

static Hit traceScene(Vec3 ro, Vec3 rd) {
    Hit best;
    // Floor y = 0 (satin checkered stone floor: glossy r=0.18 on dark tiles, r=0.30 on light tiles)
    if (rd.y < -1e-5f) {
        float t = -ro.y / rd.y;
        if (t > 1e-4f && t < best.t) {
            Vec3 p = ro + rd * t;
            if (std::fabs(p.x) <= 3.01f && p.z >= -2.51f && p.z <= 5.01f) {
                best.hit = true; best.t = t; best.p = p; best.n = {0, 1, 0};
                int cx = int(std::floor(p.x * 1.0f)), cz = int(std::floor(p.z * 1.0f));
                bool dark = ((cx + cz) & 1) == 0;
                best.diffuse = dark ? Vec3{0.10f, 0.105f, 0.12f} : Vec3{0.52f, 0.50f, 0.47f};
                best.specF0 = dark ? Vec3{0.42f, 0.43f, 0.46f} : Vec3{0.18f, 0.18f, 0.19f};
                best.roughness = dark ? 0.18f : 0.30f;
                best.emission = {0, 0, 0};
            }
        }
    }
    // Ceiling y = 3.5 (with classic Cornell overhead rectangular area light!)
    if (rd.y > 1e-5f) {
        float t = (3.5f - ro.y) / rd.y;
        if (t > 1e-4f && t < best.t) {
            Vec3 p = ro + rd * t;
            if (std::fabs(p.x) <= 3.01f && p.z >= -2.51f && p.z <= 5.01f) {
                best.hit = true; best.t = t; best.p = p; best.n = {0, -1, 0};
                bool light = std::fabs(p.x) < 1.05f && p.z > -0.85f && p.z < 1.05f;
                best.diffuse = {0.65f, 0.64f, 0.62f};
                best.specF0 = {0.04f, 0.04f, 0.04f};
                best.roughness = 0.85f;
                best.emission = light ? Vec3{5.5f, 5.2f, 4.7f} : Vec3{0, 0, 0};
            }
        }
    }
    // Back wall z = -2.5 (matte/satin warm gray plaster with subtle glossy vertical strip panels)
    if (rd.z < -1e-5f) {
        float t = (-2.5f - ro.z) / rd.z;
        if (t > 1e-4f && t < best.t) {
            Vec3 p = ro + rd * t;
            if (std::fabs(p.x) <= 3.01f && p.y >= -0.01f && p.y <= 3.51f) {
                best.hit = true; best.t = t; best.p = p; best.n = {0, 0, 1};
                bool panel = std::fabs(p.x) < 2.2f && p.y > 0.3f && p.y < 2.8f && ((int(std::floor(p.x * 1.5f)) & 1) == 0);
                best.diffuse = panel ? Vec3{0.46f, 0.45f, 0.44f} : Vec3{0.58f, 0.57f, 0.55f};
                best.specF0 = panel ? Vec3{0.25f, 0.25f, 0.27f} : Vec3{0.06f, 0.06f, 0.06f};
                best.roughness = panel ? 0.24f : 0.75f;
                best.emission = {0, 0, 0};
            }
        }
    }
    // Left wall x = -3.0 (classic Cornell red + warm amber light strip)
    if (rd.x < -1e-5f) {
        float t = (-3.0f - ro.x) / rd.x;
        if (t > 1e-4f && t < best.t) {
            Vec3 p = ro + rd * t;
            if (p.y >= -0.01f && p.y <= 3.51f && p.z >= -2.51f && p.z <= 5.01f) {
                best.hit = true; best.t = t; best.p = p; best.n = {1, 0, 0};
                bool strip = std::fabs(p.y - 2.1f) < 0.14f && p.z > -1.4f && p.z < 1.5f;
                best.diffuse = {0.65f, 0.11f, 0.09f};
                best.specF0 = {0.08f, 0.05f, 0.05f};
                best.roughness = 0.65f;
                best.emission = strip ? Vec3{5.0f, 1.8f, 0.5f} : Vec3{0, 0, 0};
            }
        }
    }
    // Right wall x = +3.0 (classic Cornell emerald/teal + cool cyan light strip)
    if (rd.x > 1e-5f) {
        float t = (3.0f - ro.x) / rd.x;
        if (t > 1e-4f && t < best.t) {
            Vec3 p = ro + rd * t;
            if (p.y >= -0.01f && p.y <= 3.51f && p.z >= -2.51f && p.z <= 5.01f) {
                best.hit = true; best.t = t; best.p = p; best.n = {-1, 0, 0};
                bool strip = std::fabs(p.y - 2.1f) < 0.14f && p.z > -1.4f && p.z < 1.5f;
                best.diffuse = {0.09f, 0.45f, 0.38f};
                best.specF0 = {0.05f, 0.08f, 0.08f};
                best.roughness = 0.65f;
                best.emission = strip ? Vec3{0.5f, 3.8f, 5.0f} : Vec3{0, 0, 0};
            }
        }
    }
    // Front wall behind camera z = 5.0
    if (rd.z > 1e-5f) {
        float t = (5.0f - ro.z) / rd.z;
        if (t > 1e-4f && t < best.t) {
            Vec3 p = ro + rd * t;
            if (std::fabs(p.x) <= 3.01f && p.y >= -0.01f && p.y <= 3.51f) {
                best.hit = true; best.t = t; best.p = p; best.n = {0, 0, -1};
                best.diffuse = {0.25f, 0.25f, 0.27f};
                best.specF0 = {0.04f, 0.04f, 0.04f};
                best.roughness = 0.8f;
                best.emission = {0, 0, 0};
            }
        }
    }
    for (const auto &bx : kBoxes) intersectBox(ro, rd, bx, best);
    for (const auto &sp : kSpheres) {
        Vec3 oc = ro - sp.c;
        float b = dot(oc, rd);
        float c = dot(oc, oc) - sp.r * sp.r;
        float disc = b * b - c;
        if (disc > 0.0f) {
            float t = -b - std::sqrt(disc);
            if (t > 1e-4f && t < best.t) {
                best.hit = true; best.t = t; best.p = ro + rd * t;
                best.n = normalize(best.p - sp.c);
                best.diffuse = sp.diffuse; best.specF0 = sp.specF0;
                best.emission = sp.emission; best.roughness = sp.roughness;
            }
        }
    }
    return best;
}

static bool occluded(Vec3 p, Vec3 lpos) {
    Vec3 d = lpos - p;
    float dist = length(d);
    Hit h = traceScene(p, d / dist);
    return h.hit && h.t < dist - 0.02f;
}

// Soft direct lighting via 4-tap stratified area light sample (clean direct term)
static Vec3 evalDirectLight(const Hit &h) {
    Vec3 sum = h.emission;
    // Overhead area light (2x2 softbox)
    for (int iy = 0; iy < 2; ++iy) {
        for (int ix = 0; ix < 2; ++ix) {
            Vec3 lp{-0.6f + 1.2f * ix, 3.45f, -0.45f + 1.0f * iy};
            Vec3 toL = lp - h.p;
            float d2 = dot(toL, toL), d = std::sqrt(d2);
            Vec3 wi = toL / d;
            float ndl = std::max(0.0f, dot(h.n, wi));
            float ldot = std::max(0.0f, -wi.y);
            if (ndl > 0.0f && ldot > 0.0f && !occluded(h.p + h.n * 1e-3f, lp)) {
                float atten = ldot / (0.8f + 0.35f * d2);
                sum = sum + h.diffuse * Vec3{1.55f, 1.48f, 1.35f} * (ndl * atten * 0.25f);
            }
        }
    }
    return sum;
}

static Vec3 sampleCosineHemisphere(Vec3 N, float u1, float u2) {
    float r = std::sqrt(u1);
    float phi = 6.2831853f * u2;
    float x = r * std::cos(phi), y = r * std::sin(phi);
    float z = std::sqrt(std::max(0.0f, 1.0f - u1));
    Vec3 up = std::fabs(N.y) < 0.999f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
    Vec3 T = normalize(cross(up, N));
    Vec3 B = cross(N, T);
    return normalize(T * x + B * y + N * z);
}

static Vec3 sampleGGX(Vec3 N, Vec3 V, float rough, float u1, float u2) {
    float a = std::max(0.002f, rough * rough);
    float phi = 6.2831853f * u1;
    float cosTheta = std::sqrt((1.0f - u2) / (1.0f + (a * a - 1.0f) * u2));
    float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
    Vec3 up = std::fabs(N.y) < 0.999f ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
    Vec3 T = normalize(cross(up, N));
    Vec3 B = cross(N, T);
    Vec3 H = normalize(T * (sinTheta * std::cos(phi)) + B * (sinTheta * std::sin(phi)) + N * cosTheta);
    return reflect(-V, H);
}

static Vec3 fresnelSchlick(Vec3 F0, float cosTheta) {
    float f = std::pow(clampf(1.0f - cosTheta, 0.0f, 1.0f), 5.0f);
    return {F0.x + (1.0f - F0.x) * f, F0.y + (1.0f - F0.y) * f, F0.z + (1.0f - F0.z) * f};
}

// Secondary hit radiance (direct + 1 fast bounce approximation so Cornell GI color bleed is rich & realistic)
static Vec3 evalBounceRadiance(Vec3 ro, Vec3 rd, float &hitDist) {
    Hit h = traceScene(ro, rd);
    if (!h.hit) { hitDist = 25.0f; return {0.02f, 0.02f, 0.03f}; }
    hitDist = h.t;
    Vec3 col = evalDirectLight(h);
    // Add subtle 2nd-bounce ambient fill from room walls so shadows aren't pitch black
    col = col + h.diffuse * Vec3{0.14f, 0.13f, 0.13f};
    return col;
}

static uint8_t toSrgb(float x) {
    x = std::max(0.0f, x);
    float a = 2.51f, b = 0.03f, c = 2.43f, d = 0.59f, e = 0.14f;
    x = clampf((x * (a * x + b)) / (x * (c * x + d) + e), 0.0f, 1.0f);
    x = std::pow(x, 1.0f / 2.2f);
    return uint8_t(clampf(std::round(x * 255.0f), 0.0f, 255.0f));
}

static void savePPM(const std::string &path, int W, int H, const std::vector<Vec3> &img) {
    std::ofstream f(path, std::ios::binary);
    f << "P6\n" << W << " " << H << "\n255\n";
    std::vector<uint8_t> buf(W * H * 3);
    for (int i = 0; i < W * H; ++i) {
        buf[3 * i + 0] = toSrgb(img[i].x);
        buf[3 * i + 1] = toSrgb(img[i].y);
        buf[3 * i + 2] = toSrgb(img[i].z);
    }
    f.write(reinterpret_cast<const char *>(buf.data()), buf.size());
}

// Classic non-ML bilateral edge-aware denoiser baseline ("No RR")
static std::vector<Vec3> basicBilateral(int W, int H, const std::vector<Vec3> &noisy,
                                        const std::vector<float> &depth,
                                        const std::vector<Vec3> &normal, int R, float sigS) {
    std::vector<Vec3> out(W * H);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            int idx = y * W + x;
            float z0 = depth[idx];
            Vec3 n0 = normal[idx];
            Vec3 acc{0, 0, 0};
            float wsum = 0.0f;
            for (int dy = -R; dy <= R; ++dy) {
                int yy = std::clamp(y + dy, 0, H - 1);
                for (int dx = -R; dx <= R; ++dx) {
                    int xx = std::clamp(x + dx, 0, W - 1);
                    int j = yy * W + xx;
                    float dz = std::fabs(depth[j] - z0) / std::max(z0, 0.1f);
                    float wn = std::pow(std::max(0.0f, dot(n0, normal[j])), 32.0f);
                    float wz = std::exp(-dz * 25.0f);
                    float ws = std::exp(-(dx * dx + dy * dy) / (2.0f * sigS * sigS));
                    float w = wn * wz * ws;
                    acc = acc + noisy[j] * w;
                    wsum += w;
                }
            }
            out[idx] = wsum > 1e-6f ? (acc / wsum) : noisy[idx];
        }
    }
    return out;
}

static double computePSNR(const std::vector<Vec3> &a, const std::vector<Vec3> &b) {
    double mse = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        double dr = double(toSrgb(a[i].x)) - double(toSrgb(b[i].x));
        double dg = double(toSrgb(a[i].y)) - double(toSrgb(b[i].y));
        double db = double(toSrgb(a[i].z)) - double(toSrgb(b[i].z));
        mse += (dr * dr + dg * dg + db * db) / 3.0;
    }
    mse /= double(a.size());
    return mse > 1e-9 ? 10.0 * std::log10(255.0 * 255.0 / mse) : 99.0;
}

struct StagingBuf {
    VkDevice dev; VkBuffer buf{}; VkDeviceMemory mem{}; void *ptr{}; size_t sz{};
    StagingBuf(VkDevice d, const VkPhysicalDeviceMemoryProperties &mp, size_t s) : dev(d), sz(s) {
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, s,
                              VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VK_SHARING_MODE_EXCLUSIVE};
        rr::check(vkCreateBuffer(d, &ci, nullptr, &buf), "staging buf");
        VkMemoryRequirements mr{}; vkGetBufferMemoryRequirements(d, buf, &mr);
        uint32_t idx = 0;
        while (idx < mp.memoryTypeCount &&
               (!(mr.memoryTypeBits & (1u << idx)) ||
                (mp.memoryTypes[idx].propertyFlags &
                 (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) !=
                    (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)))
            ++idx;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, idx};
        rr::check(vkAllocateMemory(d, &ai, nullptr, &mem), "staging mem");
        rr::check(vkBindBufferMemory(d, buf, mem, 0), "staging bind");
        rr::check(vkMapMemory(d, mem, 0, s, 0, &ptr), "staging map");
    }
    ~StagingBuf() { vkUnmapMemory(dev, mem); vkDestroyBuffer(dev, buf, nullptr); vkFreeMemory(dev, mem, nullptr); }
};

struct RROutput {
    std::vector<Vec3> diff, spec;
    double ms{};
};

static RROutput runRRFull(
    VkPhysicalDevice gpu, VkDevice vk, VkQueue queue, VkCommandPool pool,
    const VkPhysicalDeviceMemoryProperties &mp,
    const peload::LoadedDll &dll,
    int W, int H, int numFrames,
    const std::vector<float> &depth,
    const std::vector<Vec3> &normal,
    const std::vector<float> &rough,
    const std::vector<Vec3> &diffAlb,
    const std::vector<Vec3> &specAlb,
    const std::vector<std::vector<Vec3>> &noisyDiff,
    const std::vector<std::vector<float>> &hitDiff,
    const std::vector<std::vector<Vec3>> &noisySpec,
    const std::vector<std::vector<float>> &hitSpec,
    const float viewMat[16], const float projMat[16]) {

    auto ffxCreate = reinterpret_cast<uint32_t(WIN *)(ffxContext *, ffxApiHeader *, void *)>(dll.exports.at("ffxCreateContext"));
    auto ffxDestroy = reinterpret_cast<uint32_t(WIN *)(ffxContext *, void *)>(dll.exports.at("ffxDestroyContext"));
    auto ffxDispatch = reinterpret_cast<uint32_t(WIN *)(ffxContext *, ffxApiHeader *)>(dll.exports.at("ffxDispatch"));

    rr::Device device(gpu, vk);
    auto makeImg = [&](uint32_t dxgi) {
        return device.allocate({3, 0, uint64_t(W), uint32_t(H), 1, 1, dxgi, 1, 0, 0, 4});
    };
    rr::Resource *rDepth = makeImg(41);
    rr::Resource *rMotion = makeImg(10);
    rr::Resource *rNormals = makeImg(10);
    rr::Resource *rDiffAlb = makeImg(10);
    rr::Resource *rSpecAlb = makeImg(10);
    rr::Resource *rNoisyDiff = makeImg(10);
    rr::Resource *rFiltDiff = makeImg(10);
    rr::Resource *rNoisySpec = makeImg(10);
    rr::Resource *rFiltSpec = makeImg(10);

    struct Backend { ffxApiHeader header; rr::Device *device; } backend{{2, nullptr}, &device};
    ffxCreateContextDescDenoiser cdesc{{FFX_API_CREATE_CONTEXT_DESC_TYPE_DENOISER, &backend.header},
                                       FFX_DENOISER_VERSION,
                                       {uint32_t(W), uint32_t(H)},
                                       FFX_DENOISER_SIGNAL_INDIRECT_DIFFUSE | FFX_DENOISER_SIGNAL_INDIRECT_SPECULAR,
                                       0, 0};
    ffxContext ctx{};
    uint32_t rc = ffxCreate(&ctx, &cdesc.header, nullptr);
    if (!device.error.empty()) throw std::runtime_error(std::string("ffxCreate err: ") + device.error.text);
    if (rc) throw std::runtime_error("ffxCreate failed: " + std::to_string(rc));

    auto tex = [&](rr::Resource *r, bool write = false) {
        FfxApiResource t{};
        t.resource = r;
        t.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
        t.description.format = (r == rDepth) ? FFX_API_SURFACE_FORMAT_R32_FLOAT : FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
        t.description.width = W; t.description.height = H;
        t.description.depth = t.description.mipCount = 1;
        t.description.usage = FFX_API_RESOURCE_USAGE_UAV;
        t.state = write ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_COMPUTE_READ;
        return t;
    };

    StagingBuf stDepth(vk, mp, W * H * 4);
    StagingBuf stMotion(vk, mp, W * H * 8);
    StagingBuf stNorm(vk, mp, W * H * 8);
    StagingBuf stDiffAlb(vk, mp, W * H * 8);
    StagingBuf stSpecAlb(vk, mp, W * H * 8);
    StagingBuf stND(vk, mp, W * H * 8), stNS(vk, mp, W * H * 8);
    StagingBuf stOD(vk, mp, W * H * 8), stOS(vk, mp, W * H * 8);

    std::memcpy(stDepth.ptr, depth.data(), W * H * 4);
    std::memset(stMotion.ptr, 0, W * H * 8);
    {
        auto *nm = static_cast<uint16_t *>(stNorm.ptr);
        auto *da = static_cast<uint16_t *>(stDiffAlb.ptr);
        auto *sa = static_cast<uint16_t *>(stSpecAlb.ptr);
        for (int i = 0; i < W * H; ++i) {
            float ox, oy;
            octEncode(normal[i], ox, oy);
            nm[4 * i + 0] = f32ToF16(ox);
            nm[4 * i + 1] = f32ToF16(oy);
            nm[4 * i + 2] = f32ToF16(rough[i]);
            nm[4 * i + 3] = f32ToF16(0.0f);
            da[4 * i + 0] = f32ToF16(diffAlb[i].x);
            da[4 * i + 1] = f32ToF16(diffAlb[i].y);
            da[4 * i + 2] = f32ToF16(diffAlb[i].z);
            da[4 * i + 3] = f32ToF16(1.0f);
            sa[4 * i + 0] = f32ToF16(specAlb[i].x);
            sa[4 * i + 1] = f32ToF16(specAlb[i].y);
            sa[4 * i + 2] = f32ToF16(specAlb[i].z);
            sa[4 * i + 3] = f32ToF16(1.0f);
        }
    }

    VkCommandBuffer cmd{};
    VkCommandBufferAllocateInfo cbai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                     VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    rr::check(vkAllocateCommandBuffers(vk, &cbai, &cmd), "alloc cmd");

    VkQueryPool qpool{};
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, 2, 0};
    rr::check(vkCreateQueryPool(vk, &qci, nullptr, &qpool), "qpool");
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu, &props);

    auto copyBufToImg = [&](VkBuffer src, VkImage dst) {
        VkBufferImageCopy r{};
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageExtent = {uint32_t(W), uint32_t(H), 1};
        vkCmdCopyBufferToImage(cmd, src, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    };

    double lastMs = 0.0;
    for (int f = 0; f < numFrames; ++f) {
        auto *nd = static_cast<uint16_t *>(stND.ptr);
        auto *ns = static_cast<uint16_t *>(stNS.ptr);
        for (int i = 0; i < W * H; ++i) {
            nd[4 * i + 0] = f32ToF16(noisyDiff[f][i].x);
            nd[4 * i + 1] = f32ToF16(noisyDiff[f][i].y);
            nd[4 * i + 2] = f32ToF16(noisyDiff[f][i].z);
            nd[4 * i + 3] = f32ToF16(hitDiff[f][i]);
            ns[4 * i + 0] = f32ToF16(noisySpec[f][i].x);
            ns[4 * i + 1] = f32ToF16(noisySpec[f][i].y);
            ns[4 * i + 2] = f32ToF16(noisySpec[f][i].z);
            ns[4 * i + 3] = f32ToF16(hitSpec[f][i]);
        }

        auto &commands = device.list.commands;
        device.list.pass = nullptr; device.list.root = nullptr;
        commands.uniforms = nullptr; commands.copies.clear(); commands.dispatches.clear();
        commands.begin = UINT64_MAX; commands.end = 0;

        FfxApiDenoiserSignal sigS{tex(rNoisySpec), tex(rFiltSpec, true), 0};
        FfxApiDenoiserSignal sigD{tex(rNoisyDiff), tex(rFiltDiff, true), 0};
        ffxDispatchDescDenoiserIndirectSpecular spec{{FFX_API_DISPATCH_DESC_TYPE_DENOISER_INDIRECT_SPECULAR, nullptr}, sigS};
        ffxDispatchDescDenoiserIndirectDiffuse diff{{FFX_API_DISPATCH_DESC_TYPE_DENOISER_INDIRECT_DIFFUSE, &spec.header}, sigD};
        ffxDispatchDescDenoiser ddesc{};
        ddesc.header = {FFX_API_DISPATCH_DESC_TYPE_DENOISER, &diff.header};
        ddesc.commandList = &device.list;
        ddesc.linearDepth = tex(rDepth);
        ddesc.motionVectors = tex(rMotion);
        ddesc.normals = tex(rNormals);
        ddesc.diffuseAlbedo = tex(rDiffAlb);
        ddesc.specularAlbedo = tex(rSpecAlb);
        ddesc.motionVectorScale = {1.0f, 1.0f, 1.0f};
        ddesc.jitterOffsets = {0.0f, 0.0f};
        ddesc.cameraPositionDelta = {0.0f, 0.0f, 0.0f};
        std::memcpy(&ddesc.view, viewMat, 64);
        std::memcpy(&ddesc.projection, projMat, 64);
        ddesc.linearDepthBounds = {0.01f, 1000.0f};
        ddesc.renderSize = {uint32_t(W), uint32_t(H)};
        ddesc.frameIndex = uint32_t(f);
        ddesc.flags = FFX_DENOISER_DISPATCH_NON_ENCODED_ALBEDO | (f == 0 ? FFX_DENOISER_DISPATCH_RESET : 0u);

        rc = ffxDispatch(&ctx, &ddesc.header);
        if (!device.error.empty()) throw std::runtime_error(std::string("ffxDispatch err: ") + device.error.text);
        if (rc) throw std::runtime_error("ffxDispatch failed: " + std::to_string(rc));
        device.planTransitions();

        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        rr::check(vkBeginCommandBuffer(cmd, &bi), "begin");
        device.prepare(cmd);
        rr::barrier(cmd);
        if (f == 0) {
            copyBufToImg(stDepth.buf, rDepth->image);
            copyBufToImg(stMotion.buf, rMotion->image);
            copyBufToImg(stNorm.buf, rNormals->image);
            copyBufToImg(stDiffAlb.buf, rDiffAlb->image);
            copyBufToImg(stSpecAlb.buf, rSpecAlb->image);
        }
        copyBufToImg(stND.buf, rNoisyDiff->image);
        copyBufToImg(stNS.buf, rNoisySpec->image);
        rr::barrier(cmd);

        vkCmdResetQueryPool(cmd, qpool, 0, 2);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, qpool, 0);
        commands.record(cmd, device.push, device.sampler);
        vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, qpool, 1);

        if (f == numFrames - 1) {
            VkBufferImageCopy r{};
            r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            r.imageExtent = {uint32_t(W), uint32_t(H), 1};
            vkCmdCopyImageToBuffer(cmd, rFiltDiff->image, VK_IMAGE_LAYOUT_GENERAL, stOD.buf, 1, &r);
            vkCmdCopyImageToBuffer(cmd, rFiltSpec->image, VK_IMAGE_LAYOUT_GENERAL, stOS.buf, 1, &r);
        }
        rr::check(vkEndCommandBuffer(cmd), "end");
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
        rr::check(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "submit");
        rr::check(vkQueueWaitIdle(queue), "wait");

        uint64_t ts[2]{};
        vkGetQueryPoolResults(vk, qpool, 0, 2, sizeof(ts), ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        lastMs = double(ts[1] - ts[0]) * double(props.limits.timestampPeriod) * 1e-6;
    }

    RROutput out;
    out.ms = lastMs;
    out.diff.resize(W * H);
    out.spec.resize(W * H);
    const auto *od = static_cast<const uint16_t *>(stOD.ptr);
    const auto *os = static_cast<const uint16_t *>(stOS.ptr);
    for (int i = 0; i < W * H; ++i) {
        out.diff[i] = {f16ToF32(od[4 * i + 0]), f16ToF32(od[4 * i + 1]), f16ToF32(od[4 * i + 2])};
        out.spec[i] = {f16ToF32(os[4 * i + 0]), f16ToF32(os[4 * i + 1]), f16ToF32(os[4 * i + 2])};
    }

    vkDestroyQueryPool(vk, qpool, nullptr);
    vkFreeCommandBuffers(vk, pool, 1, &cmd);
    ffxDestroy(&ctx, nullptr);
    return out;
}

int main(int argc, char **argv) {
    try {
        const int W = 960, H = 540;
        const int NUM_FRAMES = 16;
        const int GT_GRID = 16; // 16x16 = 256 spp stratified Ground Truth

        const char *dllPath = (argc > 1 && argv[1][0]) ? argv[1] : std::getenv("FFX_DENOISER_DLL");
        if (!dllPath || !dllPath[0]) {
            std::fprintf(stderr, "Usage: %s /path/to/amd_fidelityfx_denoiser_dx12.dll (or set FFX_DENOISER_DLL)\n", argv[0]);
            return 1;
        }
        auto dll = peload::load(dllPath);

        Vec3 camPos{0.0f, 1.55f, 4.30f};
        Vec3 camTarget{0.0f, 1.20f, -0.50f};
        Vec3 fwd = normalize(camTarget - camPos);
        Vec3 right = normalize(cross(fwd, Vec3{0, 1, 0}));
        Vec3 up = cross(right, fwd);
        float fovY = 48.0f * 3.14159265f / 180.0f;
        float tanHalfY = std::tan(fovY * 0.5f);
        float aspect = float(W) / float(H);

        float viewMat[16] = {
            right.x, up.x, fwd.x, 0.0f,
            right.y, up.y, fwd.y, 0.0f,
            right.z, up.z, fwd.z, 0.0f,
            -dot(camPos, right), -dot(camPos, up), -dot(camPos, fwd), 1.0f
        };
        float zn = 0.05f, zf = 100.0f;
        float fy = 1.0f / tanHalfY, fx = fy / aspect;
        float projMat[16] = {
            fx, 0, 0, 0,
            0, fy, 0, 0,
            0, 0, zn / (zn - zf), 1.0f,
            0, 0, -zf * zn / (zn - zf), 0.0f
        };

        std::printf("Path-tracing %dx%d Cornell Studio (1 spp GI + Reflections x %d frames, plus %d spp Ground Truth)...\n",
                    W, H, NUM_FRAMES, GT_GRID * GT_GRID);
        std::vector<float> depth(W * H), rough(W * H);
        std::vector<Vec3> normal(W * H), direct(W * H), diffAlb(W * H), specAlb(W * H);
        std::vector<Vec3> gtDiff(W * H), gtSpec(W * H);
        std::vector<std::vector<Vec3>> noisyDiff(NUM_FRAMES, std::vector<Vec3>(W * H));
        std::vector<std::vector<float>> hitDiff(NUM_FRAMES, std::vector<float>(W * H));
        std::vector<std::vector<Vec3>> noisySpec(NUM_FRAMES, std::vector<Vec3>(W * H));
        std::vector<std::vector<float>> hitSpec(NUM_FRAMES, std::vector<float>(W * H));

        unsigned nthreads = std::max(1u, std::thread::hardware_concurrency());
        std::vector<std::thread> workers;
        for (unsigned tid = 0; tid < nthreads; ++tid) {
            workers.emplace_back([&, tid]() {
                for (int y = int(tid); y < H; y += int(nthreads)) {
                    for (int x = 0; x < W; ++x) {
                        int idx = y * W + x;
                        float ndcX = ((x + 0.5f) / W) * 2.0f - 1.0f;
                        float ndcY = 1.0f - ((y + 0.5f) / H) * 2.0f;
                        Vec3 rd = normalize(fwd + right * (ndcX * tanHalfY * aspect) + up * (ndcY * tanHalfY));
                        Hit h = traceScene(camPos, rd);
                        if (!h.hit) continue;
                        Vec3 V = -rd;
                        depth[idx] = dot(h.p - camPos, fwd);
                        normal[idx] = h.n;
                        rough[idx] = h.roughness;
                        direct[idx] = evalDirectLight(h);
                        diffAlb[idx] = h.diffuse;
                        specAlb[idx] = fresnelSchlick(h.specF0, std::max(0.0f, dot(h.n, V)));

                        for (int f = 0; f < NUM_FRAMES; ++f) {
                            uint32_t sd = uint32_t(idx) * 1973u + uint32_t(f + 1) * 9277u + 26699u;
                            Vec3 dDir = sampleCosineHemisphere(h.n, randf(sd), randf(sd));
                            float hdD = 1.0f;
                            noisyDiff[f][idx] = evalBounceRadiance(h.p + h.n * 1e-3f, dDir, hdD);
                            hitDiff[f][idx] = hdD;

                            Vec3 sDir = sampleGGX(h.n, V, h.roughness, randf(sd), randf(sd));
                            if (dot(sDir, h.n) <= 0.001f) sDir = normalize(reflect(rd, h.n));
                            float hdS = 1.0f;
                            noisySpec[f][idx] = evalBounceRadiance(h.p + h.n * 1e-3f, sDir, hdS);
                            hitSpec[f][idx] = hdS;
                        }

                        Vec3 sumD{0, 0, 0}, sumS{0, 0, 0};
                        uint32_t gs = uint32_t(idx) * 7919u + 1337u;
                        for (int gy = 0; gy < GT_GRID; ++gy) {
                            for (int gx = 0; gx < GT_GRID; ++gx) {
                                float u1 = (gx + randf(gs)) / float(GT_GRID);
                                float u2 = (gy + randf(gs)) / float(GT_GRID);
                                float hd = 1.0f;
                                Vec3 dDir = sampleCosineHemisphere(h.n, u1, u2);
                                sumD = sumD + evalBounceRadiance(h.p + h.n * 1e-3f, dDir, hd);

                                float v1 = (gx + randf(gs)) / float(GT_GRID);
                                float v2 = (gy + randf(gs)) / float(GT_GRID);
                                Vec3 sDir = sampleGGX(h.n, V, h.roughness, v1, v2);
                                if (dot(sDir, h.n) <= 0.001f) sDir = normalize(reflect(rd, h.n));
                                sumS = sumS + evalBounceRadiance(h.p + h.n * 1e-3f, sDir, hd);
                            }
                        }
                        float invN = 1.0f / float(GT_GRID * GT_GRID);
                        gtDiff[idx] = sumD * invN;
                        gtSpec[idx] = sumS * invN;
                    }
                }
            });
        }
        for (auto &t : workers) t.join();

        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "rt_demo", 1, "rt_demo", 1, VK_API_VERSION_1_3};
        VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app};
        VkInstance inst{}; rr::check(vkCreateInstance(&ici, nullptr, &inst), "instance");
        uint32_t gcnt = 0; vkEnumeratePhysicalDevices(inst, &gcnt, nullptr);
        std::vector<VkPhysicalDevice> gpus(gcnt); vkEnumeratePhysicalDevices(inst, &gcnt, gpus.data());
        VkPhysicalDevice gpu = gpus[0];
        uint32_t qfCnt = 0; vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qfCnt, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qfCnt); vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qfCnt, qfs.data());
        uint32_t qf = 0;
        for (uint32_t i = 0; i < qfCnt; ++i) if (qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT) { qf = i; break; }

        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, qf, 1, &prio};
        const char *exts[] = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_SHADER_INTEGER_DOT_PRODUCT_EXTENSION_NAME, "VK_NV_compute_shader_derivatives"};
        VkPhysicalDeviceComputeShaderDerivativesFeaturesNV deriv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_NV};
        deriv.computeDerivativeGroupLinear = VK_TRUE;
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &deriv};
        f13.subgroupSizeControl = VK_TRUE; f13.shaderIntegerDotProduct = VK_TRUE;
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
        f12.shaderFloat16 = VK_TRUE; f12.shaderInt8 = VK_TRUE; f12.storageBuffer8BitAccess = VK_TRUE; f12.uniformAndStorageBuffer8BitAccess = VK_TRUE;
        VkPhysicalDeviceVulkan11Features f11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
        f11.storageBuffer16BitAccess = VK_TRUE; f11.uniformAndStorageBuffer16BitAccess = VK_TRUE;
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f11};
        f2.features.shaderInt16 = VK_TRUE; f2.features.shaderInt64 = VK_TRUE;
        VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2, 0, 1, &qci, 0, nullptr, 3, exts, nullptr};
        VkDevice vk{}; rr::check(vkCreateDevice(gpu, &dci, nullptr, &vk), "device");
        VkQueue queue{}; vkGetDeviceQueue(vk, qf, 0, &queue);
        VkCommandPool pool{};
        VkCommandPoolCreateInfo cpci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, qf};
        rr::check(vkCreateCommandPool(vk, &cpci, nullptr, &pool), "pool");
        VkPhysicalDeviceMemoryProperties mp{}; vkGetPhysicalDeviceMemoryProperties(gpu, &mp);

        auto compose = [&](const std::vector<Vec3> &d, const std::vector<Vec3> &s) {
            std::vector<Vec3> img(W * H);
            for (int i = 0; i < W * H; ++i)
                img[i] = direct[i] + diffAlb[i] * d[i] + specAlb[i] * s[i];
            return img;
        };

        auto imgRaw = compose(noisyDiff.back(), noisySpec.back());
        auto imgBasic = compose(basicBilateral(W, H, noisyDiff.back(), depth, normal, 5, 3.0f),
                                basicBilateral(W, H, noisySpec.back(), depth, normal, 4, 2.0f));
        auto imgGT = compose(gtDiff, gtSpec);

        setenv("PENGVIN_RR_MODE", "int8", 1);
        auto outInt8 = runRRFull(gpu, vk, queue, pool, mp, dll, W, H, NUM_FRAMES,
                                 depth, normal, rough, diffAlb, specAlb,
                                 noisyDiff, hitDiff, noisySpec, hitSpec, viewMat, projMat);
        auto imgRRInt8 = compose(outInt8.diff, outInt8.spec);

        setenv("PENGVIN_RR_MODE", "f32", 1);
        auto outF32 = runRRFull(gpu, vk, queue, pool, mp, dll, W, H, NUM_FRAMES,
                                depth, normal, rough, diffAlb, specAlb,
                                noisyDiff, hitDiff, noisySpec, hitSpec, viewMat, projMat);
        auto imgRRF32 = compose(outF32.diff, outF32.spec);

        std::printf("\n=== CORNELL STUDIO PATH-TRACING (GI + REFLECTIONS, %dx%d, 1 spp -> %d frames) ===\n", W, H, NUM_FRAMES);
        std::printf("  Raw 1 spp RT (No Denoiser)      : PSNR vs GT = %5.2f dB\n", computePSNR(imgRaw, imgGT));
        std::printf("  Classic Bilateral (No RR)       : PSNR vs GT = %5.2f dB\n", computePSNR(imgBasic, imgGT));
        std::printf("  AMD Ray Regen (Stage 3 INT8)    : PSNR vs GT = %5.2f dB  (GPU %.2f ms, vs FP8 ref = %.2f dB)\n",
                    computePSNR(imgRRInt8, imgGT), outInt8.ms, computePSNR(imgRRInt8, imgRRF32));
        std::printf("  AMD Ray Regen (Stage 2 FP8 f32) : PSNR vs GT = %5.2f dB  (GPU %.2f ms)\n",
                    computePSNR(imgRRF32, imgGT), outF32.ms);

        savePPM("cornell_raw_1spp.ppm", W, H, imgRaw);
        savePPM("cornell_basic_norr.ppm", W, H, imgBasic);
        savePPM("cornell_rr_int8.ppm", W, H, imgRRInt8);
        savePPM("cornell_rr_fp8_ref.ppm", W, H, imgRRF32);
        savePPM("cornell_gt_256spp.ppm", W, H, imgGT);

        vkDestroyCommandPool(vk, pool, nullptr);
        vkDestroyDevice(vk, nullptr);
        vkDestroyInstance(inst, nullptr);
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "ERROR: %s\n", e.what());
        return 1;
    }
}
