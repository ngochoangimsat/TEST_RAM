#include "mem_kernels.h"
#include <immintrin.h>
#include <intrin.h>

namespace ramtest {

void StreamFill64_Avx2(uint64_t* dst, size_t qwordCount, uint64_t pattern) {
    size_t i = 0;
    while (i < qwordCount && (reinterpret_cast<uintptr_t>(dst + i) & 31)) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(pattern));
        i++;
    }
    __m256i v = _mm256_set1_epi64x(static_cast<long long>(pattern));
    for (; i + 8 <= qwordCount; i += 8) {
        _mm256_stream_si256(reinterpret_cast<__m256i*>(dst + i), v);
        _mm256_stream_si256(reinterpret_cast<__m256i*>(dst + i + 4), v);
    }
    for (; i < qwordCount; i++) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(pattern));
    }
    _mm256_zeroupper();
    _mm_sfence();
}

void StreamFillPattern64_Avx2(uint64_t* dst, size_t qwordCount, const uint64_t* pattern64) {
    size_t i = 0;
    while (i < qwordCount && (reinterpret_cast<uintptr_t>(dst + i) & 31)) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(pattern64[i & 63]));
        i++;
    }
    if ((i & 63) == 0) {
        for (; i + 64 <= qwordCount; i += 64) {
            for (size_t k = 0; k < 64; k += 8) {
                __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(pattern64 + k));
                __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(pattern64 + k + 4));
                _mm256_stream_si256(reinterpret_cast<__m256i*>(dst + i + k), v0);
                _mm256_stream_si256(reinterpret_cast<__m256i*>(dst + i + k + 4), v1);
            }
        }
    }
    for (; i < qwordCount; i++) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(pattern64[i & 63]));
    }
    _mm256_zeroupper();
    _mm_sfence();
}

void StreamCopy64_Avx2(uint64_t* dst, const uint64_t* src, size_t qwordCount) {
    size_t i = 0;
    while (i < qwordCount && (reinterpret_cast<uintptr_t>(dst + i) & 31)) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(src[i]));
        i++;
    }
    for (; i + 8 <= qwordCount; i += 8) {
        __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i));
        __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(src + i + 4));
        _mm256_stream_si256(reinterpret_cast<__m256i*>(dst + i), v0);
        _mm256_stream_si256(reinterpret_cast<__m256i*>(dst + i + 4), v1);
    }
    for (; i < qwordCount; i++) {
        _mm_stream_si64(reinterpret_cast<long long*>(dst + i), static_cast<long long>(src[i]));
    }
    _mm256_zeroupper();
    _mm_sfence();
}

bool FastVerify64_Avx2(const uint64_t* buf, size_t qwordCount, uint64_t pattern) {
    __m256i exp = _mm256_set1_epi64x(static_cast<long long>(pattern));
    __m256i acc0 = _mm256_setzero_si256();
    __m256i acc1 = _mm256_setzero_si256();
    size_t i = 0;
    for (; i + 8 <= qwordCount; i += 8) {
        __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(buf + i));
        __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(buf + i + 4));
        acc0 = _mm256_or_si256(acc0, _mm256_xor_si256(v0, exp));
        acc1 = _mm256_or_si256(acc1, _mm256_xor_si256(v1, exp));
    }
    __m256i combined = _mm256_or_si256(acc0, acc1);
    bool ok = _mm256_testz_si256(combined, combined) != 0;
    _mm256_zeroupper();
    if (!ok) return false;
    for (; i < qwordCount; i++) {
        if (buf[i] != pattern) return false;
    }
    return true;
}

} // namespace ramtest
