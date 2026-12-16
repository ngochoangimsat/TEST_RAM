#pragma once
#include <cstdint>
#include <cstddef>

namespace ramtest {

struct CpuFeatures {
    bool sse2 = false;
    bool avx2 = false;
};

CpuFeatures DetectCpuFeatures();

// Non-temporal fill of `qwordCount` 64-bit words with a 64-bit `pattern` (bypassing CPU cache).
void StreamFill64(uint64_t* dst, size_t qwordCount, uint64_t pattern, bool useAvx2);

// Non-temporal fill of `qwordCount` 64-bit words with a 64-qword (512-byte) repeating pattern.
void StreamFillPattern64(uint64_t* dst, size_t qwordCount, const uint64_t* pattern64, bool useAvx2);

// Non-temporal block copy of `qwordCount` 64-bit words from `src` to `dst`.
void StreamCopy64(uint64_t* dst, const uint64_t* src, size_t qwordCount, bool useAvx2);

// Fast check of `qwordCount` 64-bit words against `pattern`. Returns true if all match.
bool FastVerify64(const uint64_t* buf, size_t qwordCount, uint64_t pattern, bool useAvx2);

// Memory fence to ensure all non-temporal stores are globally visible in DRAM.
void RamMemoryFence();

} // namespace ramtest
