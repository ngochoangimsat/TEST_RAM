#include "mem_kernels.h"
#include <emmintrin.h>
#include <immintrin.h>
#include <intrin.h>

namespace ramtest {

void StreamFill64_Avx2(uint64_t* dst, size_t qwordCount, uint64_t pattern);
void StreamFillPattern64_Avx2(uint64_t* dst, size_t qwordCount, const uint64_t* pattern64);
void StreamCopy64_Avx2(uint64_t* dst, const uint64_t* src, size_t qwordCount);
bool FastVerify64_Avx2(const uint64_t* buf, size_t qwordCount, uint64_t pattern);

CpuFeatures DetectCpuFeatures() {
    CpuFeatures f{};
    int info[4]{};
    __cpuid(info, 0);
    int maxLeaf = info[0];
    if (maxLeaf >= 1) {
        __cpuid(info, 1);
        f.sse2 = (info[3] & (1 << 26)) != 0;
        bool osxsave = (info[2] & (1 << 27)) != 0;
        bool avx = (info[2] & (1 << 28)) != 0;
        if (osxsave && avx && maxLeaf >= 7) {
            uint64_t xcr0 = _xgetbv(0);
            if ((xcr0 & 0x6) == 0x6) {
                int info7[4]{};
                __cpuidex(info7, 7, 0);
                f.avx2 = (info7[1] & (1 << 5)) != 0;
            }
        }
    }
    return f;
}

void RamMemoryFence() {
    _mm_sfence();
}

static void StreamFill64_Sse2(uint64_t* dst, size_t qwordCount, uint64_t pattern) {
    size_t i = 0;
    while (i < qwordCount && (reinterpret_cast<uintptr_t>(dst + i) & 15)) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(pattern));
        i++;
    }
    __m128i v = _mm_set1_epi64x(static_cast<long long>(pattern));
    for (; i + 4 <= qwordCount; i += 4) {
        _mm_stream_si128(reinterpret_cast<__m128i*>(dst + i), v);
        _mm_stream_si128(reinterpret_cast<__m128i*>(dst + i + 2), v);
    }
    for (; i < qwordCount; i++) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(pattern));
    }
    _mm_sfence();
}

void StreamFill64(uint64_t* dst, size_t qwordCount, uint64_t pattern, bool useAvx2) {
    if (useAvx2) StreamFill64_Avx2(dst, qwordCount, pattern);
    else StreamFill64_Sse2(dst, qwordCount, pattern);
}

static void StreamFillPattern64_Sse2(uint64_t* dst, size_t qwordCount, const uint64_t* pattern64) {
    for (size_t i = 0; i < qwordCount; i++) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(pattern64[i & 63]));
    }
    _mm_sfence();
}

void StreamFillPattern64(uint64_t* dst, size_t qwordCount, const uint64_t* pattern64, bool useAvx2) {
    if (useAvx2) StreamFillPattern64_Avx2(dst, qwordCount, pattern64);
    else StreamFillPattern64_Sse2(dst, qwordCount, pattern64);
}

static void StreamCopy64_Sse2(uint64_t* dst, const uint64_t* src, size_t qwordCount) {
    size_t i = 0;
    while (i < qwordCount && (reinterpret_cast<uintptr_t>(dst + i) & 15)) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(src[i]));
        i++;
    }
    for (; i + 4 <= qwordCount; i += 4) {
        __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i));
        __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(src + i + 2));
        _mm_stream_si128(reinterpret_cast<__m128i*>(dst + i), v0);
        _mm_stream_si128(reinterpret_cast<__m128i*>(dst + i + 2), v1);
    }
    for (; i < qwordCount; i++) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(src[i]));
    }
    _mm_sfence();
}

void StreamCopy64(uint64_t* dst, const uint64_t* src, size_t qwordCount, bool useAvx2) {
    if (useAvx2) StreamCopy64_Avx2(dst, src, qwordCount);
    else StreamCopy64_Sse2(dst, src, qwordCount);
}

bool FastVerify64(const uint64_t* buf, size_t qwordCount, uint64_t pattern, bool useAvx2) {
    if (useAvx2) return FastVerify64_Avx2(buf, qwordCount, pattern);
    for (size_t i = 0; i < qwordCount; i++) {
        if (buf[i] != pattern) return false;
    }
    return true;
}

} // namespace ramtest
