#include "test_engine.h"
#include "mem_kernels.h"
#include "hw_info.h"
#include <thread>
#include <mutex>
#include <sstream>
#include <iomanip>
#include <algorithm>
#include <set>
#include <map>
#include <cmath>

namespace ramtest {

const std::vector<TestDefinition>& GetTestDefinitions() {
    static const std::vector<TestDefinition> defs = {
        {0, L"Địa chỉ (walking ones)",      L"Address (walking ones)",
            L"Kiểm tra đường địa chỉ bằng bit 1 lan truyền", L"Walks 1s through address bits"},
        {1, L"Địa chỉ riêng (own address)", L"Own address",
            L"Mỗi ô nhớ ghi chính địa chỉ của nó, rồi bù", L"Each word stores its own address, then complement"},
        {2, L"Đảo dịch chuyển 0/1",         L"Moving inversions 0/1",
            L"Moving inversions toàn 0 / toàn 1", L"Moving inversions all-0 / all-1"},
        {3, L"Đảo dịch chuyển 8-bit",       L"Moving inversions 8-bit",
            L"Moving inversions mẫu 8 bit dịch dần", L"Moving inversions 8-bit shifting pattern"},
        {4, L"Đảo dịch chuyển ngẫu nhiên",  L"Moving inversions random",
            L"Moving inversions mẫu ngẫu nhiên", L"Moving inversions random pattern"},
        {5, L"Di chuyển khối (block move)", L"Block move",
            L"Sao chép khối lớn và so sánh", L"Large block copy and verify"},
        {6, L"Đảo dịch chuyển 64-bit",      L"Moving inversions 64-bit",
            L"Moving inversions mẫu 64 bit trượt theo địa chỉ", L"Moving inversions 64-bit shifting pattern"},
        {7, L"Dãy số ngẫu nhiên",           L"Random sequence",
            L"Ghi dãy ngẫu nhiên, kiểm tra, rồi bù", L"Write random sequence, verify, then complement"},
        {8, L"Modulo 20",                   L"Modulo 20",
            L"Mẫu modulo-20 phát hiện nhiễu ghép giữa ô nhớ", L"Modulo-20 pattern to detect cell coupling"},
        {9, L"Bit fade (giữ dữ liệu, chậm)",L"Bit fade (slow retention)",
            L"Ghi rồi chờ để phát hiện ô nhớ rò điện tích", L"Write and wait to detect charge leakage"}
    };
    return defs;
}

namespace {

inline uint64_t SplitMix64(uint64_t& state) {
    uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

std::wstring FormatHex64(uint64_t v) {
    std::wstringstream ss;
    ss << L"0x" << std::hex << std::uppercase << std::setw(16) << std::setfill(L'0') << v;
    return ss.str();
}

std::wstring FormatBitsList(uint64_t diff) {
    std::wstringstream ss;
    bool first = true;
    for (int b = 0; b < 64; ++b) {
        if (diff & (1ULL << b)) {
            if (!first) ss << L",";
            ss << b;
            first = false;
        }
    }
    return ss.str();
}

int ResolveDimmFromPhys(const SystemInfo& sys, uint64_t physAddr) {
    if (sys.isInterleaved || sys.dimms.empty()) return -1;
    if (sys.dimms.size() == 1) return 0;
    for (size_t i = 0; i < sys.dimms.size(); ++i) {
        if (sys.dimms[i].hasAddressMap &&
            physAddr >= sys.dimms[i].mapStartAddr &&
            physAddr < sys.dimms[i].mapEndAddr) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::wstring BuildLocationText(const SystemInfo& sys, int dimmIdx, uint64_t diffBits, ChipWidthMode widthMode) {
    int bitsPerChip = 8;
    if (widthMode == ChipWidthMode::X16) bitsPerChip = 16;
    else if (widthMode == ChipWidthMode::X4) bitsPerChip = 4;

    if (!sys.dimms.empty() && dimmIdx >= 0 && dimmIdx < static_cast<int>(sys.dimms.size()) && sys.dimms[dimmIdx].isSoldered) {
        bitsPerChip = 16;
    }

    std::set<int> chips;
    for (int b = 0; b < 64; ++b) {
        if (diffBits & (1ULL << b)) {
            chips.insert((b / bitsPerChip) + 1);
        }
    }

    std::wstringstream ss;
    if (dimmIdx >= 0) {
        ss << L"Thanh " << (dimmIdx + 1) << L" ";
    } else if (sys.dimms.size() > 1) {
        ss << L"Thanh ? ";
    } else {
        ss << L"Thanh 1 ";
    }
    bool first = true;
    for (int c : chips) {
        if (!first) ss << L",";
        ss << L"C" << c;
        first = false;
    }
    return ss.str();
}

struct ErrorRecorder {
    const SystemInfo& sys;
    const PhysicalMemoryBuffer& buf;
    const TestConfig& cfg;
    TestReport& report;
    ErrorCallback onError;
    std::mutex mtx;
    std::set<uint64_t> seenPages;
    std::atomic<uint64_t> totalCount{0};
    std::atomic<uint64_t> combinedMask{0};

    void Record(int testId, int pass, const uint64_t* ptr, uint64_t expected, uint64_t actual) {
        uint64_t diff = expected ^ actual;
        if (diff == 0) return;

        uint64_t cnt = totalCount.fetch_add(1, std::memory_order_relaxed) + 1;
        combinedMask.fetch_or(diff, std::memory_order_relaxed);

        if (cfg.beepOnError && (cnt <= 10 || (cnt % 50 == 0))) {
            Beep(1200, 60);
        }

        uint64_t va = reinterpret_cast<uint64_t>(ptr);
        uint64_t phys = 0;
        bool hasPhys = buf.VirtualToPhysical(ptr, phys);
        int dimmIdx = hasPhys ? ResolveDimmFromPhys(sys, phys) : (sys.dimms.size() == 1 ? 0 : -1);

        std::lock_guard<std::mutex> lk(mtx);
        uint64_t pageVa = va & ~0xFFFULL;
        if (seenPages.insert(pageVa).second) {
            report.totalUniqueErrorPages++;
            if (report.errorPageVA.size() < 4096) {
                report.errorPageVA.push_back(pageVa);
            }
        }

        // Aggregate across ALL errors (independent of the 500-row detail cap)
        report.dimmErrorCounts[dimmIdx]++;
        int bpc = 8;
        if (cfg.chipWidth == ChipWidthMode::X16) bpc = 16;
        else if (cfg.chipWidth == ChipWidthMode::X4) bpc = 4;
        if (dimmIdx >= 0 && dimmIdx < static_cast<int>(sys.dimms.size()) && sys.dimms[dimmIdx].isSoldered) {
            bpc = 16;
        }
        uint64_t chipSeenMask = 0;
        for (int b = 0; b < 64; ++b) {
            if (diff & (1ULL << b)) {
                report.bitErrorCounts[b]++;
                int chipNum = (b / bpc) + 1;
                chipSeenMask |= (1ULL << (chipNum - 1));
            }
        }
        for (int c = 1; c <= 16; ++c) {
            if (chipSeenMask & (1ULL << (c - 1))) {
                auto& agg = report.fullChipAgg[{dimmIdx, c}];
                agg.first++;
                agg.second |= diff;
            }
        }

        if (report.errors.size() < 500) {
            TestError e;
            e.index = report.errors.size() + 1;
            e.testId = testId;
            e.pass = pass;
            e.virtualAddr = va;
            e.physicalAddr = phys;
            e.hasPhysicalAddr = hasPhys;
            e.expected = expected;
            e.actual = actual;
            e.diffBits = diff;
            e.dimmIndex = dimmIdx;
            e.locationText = BuildLocationText(sys, dimmIdx, diff, cfg.chipWidth);
            e.bitText = FormatBitsList(diff);
            report.errors.push_back(e);
            if (onError) onError(e);
        }
    }
};

inline uint64_t Rotl64(uint64_t v, int s) {
    s &= 63;
    return s == 0 ? v : ((v << s) | (v >> (64 - s)));
}

void VerifyRangePattern(uint64_t* base, size_t qwords, uint64_t pattern, bool useAvx2,
                        int testId, int pass, ErrorRecorder& rec, const std::atomic<bool>& stop) {
    const size_t chunk = 4096; // 32 KB
    for (size_t off = 0; off < qwords && !stop.load(std::memory_order_relaxed); off += chunk) {
        size_t n = std::min(chunk, qwords - off);
        if (!FastVerify64(base + off, n, pattern, useAvx2)) {
            for (size_t i = 0; i < n; ++i) {
                uint64_t val = base[off + i];
                if (val != pattern) {
                    rec.Record(testId, pass, base + off + i, pattern, val);
                }
            }
        }
    }
}

// True Moving Inversions algorithm:
// 1. Fill region with `pat`
// 2. Forward sweep: read & verify `pat`, immediately write `~pat`
// 3. Backward sweep: read & verify `~pat`, immediately write `pat`
// 4. Final verify `pat`
void RunMovingInversions(uint64_t* base, size_t qwords, uint64_t pat, bool useAvx2, bool turbo,
                         int testId, int pass, ErrorRecorder& rec, const std::atomic<bool>& stop) {
    if (qwords == 0 || stop.load(std::memory_order_relaxed)) return;

    if (turbo) {
        StreamFill64(base, qwords, pat, useAvx2);
    } else {
        for (size_t i = 0; i < qwords; ++i) base[i] = pat;
    }
    RamMemoryFence();

    const uint64_t inv = ~pat;
    for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
        uint64_t got = base[i];
        if (got != pat) {
            rec.Record(testId, pass, base + i, pat, got);
        }
        base[i] = inv;
    }
    RamMemoryFence();

    for (size_t i = qwords; i > 0 && !stop.load(std::memory_order_relaxed); --i) {
        size_t idx = i - 1;
        uint64_t got = base[idx];
        if (got != inv) {
            rec.Record(testId, pass, base + idx, inv, got);
        }
        base[idx] = pat;
    }
    RamMemoryFence();

    VerifyRangePattern(base, qwords, pat, useAvx2, testId, pass, rec, stop);
}

void RunSingleTestSlice(int testId, int pass, uint64_t* base, size_t qwords, bool useAvx2,
                        bool turbo, int bitFadeSec, ErrorRecorder& rec, const std::atomic<bool>& stop) {
    if (qwords == 0 || stop.load(std::memory_order_relaxed)) return;

    auto fill = [&](uint64_t* p, size_t n, uint64_t pat) {
        if (turbo) StreamFill64(p, n, pat, useAvx2);
        else {
            for (size_t i = 0; i < n; ++i) p[i] = pat;
        }
    };

    switch (testId) {
        case 0: { // Address walking ones & walking zeros across full slice + multiple offsets
            const uint64_t bg = 0x5555555555555555ULL;
            const uint64_t fg = 0xAAAAAAAAAAAAAAAAULL;
            fill(base, qwords, bg);
            RamMemoryFence();

            int maxBits = 0;
            while ((1ULL << maxBits) < qwords && maxBits < 60) ++maxBits;
            if (maxBits == 0) maxBits = 1;
            const size_t addrMask = (1ULL << maxBits) - 1;

            const size_t offsets[] = {0, 1, 7, 63, 511};
            for (size_t baseOff : offsets) {
                if (stop.load(std::memory_order_relaxed)) break;
                size_t anchor = baseOff % qwords;

                // Walking-1 on address lines
                for (int bit = 0; bit < maxBits && !stop.load(std::memory_order_relaxed); ++bit) {
                    size_t idx = (anchor + (1ULL << bit)) % qwords;
                    base[anchor] = bg;
                    base[idx] = fg;
                    RamMemoryFence();
                    uint64_t gotAnchor = base[anchor];
                    if (idx != anchor && gotAnchor != bg) {
                        rec.Record(testId, pass, base + anchor, bg, gotAnchor);
                    }
                    uint64_t gotIdx = base[idx];
                    if (gotIdx != fg) {
                        rec.Record(testId, pass, base + idx, fg, gotIdx);
                    }
                    size_t adj = (idx + 1) % qwords;
                    if (adj != idx && adj != anchor) {
                        uint64_t gotAdj = base[adj];
                        if (gotAdj != bg) {
                            rec.Record(testId, pass, base + adj, bg, gotAdj);
                        }
                    }
                    base[idx] = bg;
                }

                // Walking-0 on address lines
                for (int bit = 0; bit < maxBits && !stop.load(std::memory_order_relaxed); ++bit) {
                    size_t walk0 = addrMask ^ (1ULL << bit);
                    size_t idx = (anchor + walk0) % qwords;
                    base[anchor] = fg;
                    base[idx] = bg;
                    RamMemoryFence();
                    uint64_t gotAnchor = base[anchor];
                    if (idx != anchor && gotAnchor != fg) {
                        rec.Record(testId, pass, base + anchor, fg, gotAnchor);
                    }
                    uint64_t gotIdx = base[idx];
                    if (gotIdx != bg) {
                        rec.Record(testId, pass, base + idx, bg, gotIdx);
                    }
                    base[idx] = fg;
                    base[anchor] = bg;
                }
            }
            break;
        }
        case 1: { // Own address
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                base[i] = reinterpret_cast<uint64_t>(base + i);
            }
            RamMemoryFence();
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                uint64_t exp = reinterpret_cast<uint64_t>(base + i);
                uint64_t got = base[i];
                if (got != exp) rec.Record(testId, pass, base + i, exp, got);
                base[i] = ~exp;
            }
            RamMemoryFence();
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                uint64_t exp = ~reinterpret_cast<uint64_t>(base + i);
                uint64_t got = base[i];
                if (got != exp) rec.Record(testId, pass, base + i, exp, got);
            }
            break;
        }
        case 2: { // Moving inversions 0 / 1
            RunMovingInversions(base, qwords, 0ULL, useAvx2, turbo, testId, pass, rec, stop);
            RunMovingInversions(base, qwords, ~0ULL, useAvx2, turbo, testId, pass, rec, stop);
            break;
        }
        case 3: { // Moving inversions 8-bit (walking-1 & walking-0 across 8-bit lanes)
            for (int bit = 0; bit < 8 && !stop.load(std::memory_order_relaxed); ++bit) {
                uint64_t p = 0x0101010101010101ULL << bit;
                RunMovingInversions(base, qwords, p, useAvx2, turbo, testId, pass, rec, stop);
            }
            break;
        }
        case 4: { // Moving inversions random
            uint64_t seed = 0x123456789ABCDEF0ULL ^ (static_cast<uint64_t>(pass) * 0x9E3779B97F4A7C15ULL);
            uint64_t p = SplitMix64(seed);
            RunMovingInversions(base, qwords, p, useAvx2, turbo, testId, pass, rec, stop);
            break;
        }
        case 5: { // Block move
            size_t half = qwords / 2;
            if (half == 0) break;
            uint64_t pat64[64];
            uint64_t seed = 0xCAFEBABEDEADBEEFULL + pass;
            for (int k = 0; k < 64; ++k) pat64[k] = SplitMix64(seed);
            StreamFillPattern64(base, half, pat64, useAvx2);
            if (turbo) StreamCopy64(base + half, base, half, useAvx2);
            else memcpy(base + half, base, half * sizeof(uint64_t));
            for (size_t i = 0; i < half && !stop.load(std::memory_order_relaxed); ++i) {
                uint64_t exp = pat64[i & 63];
                uint64_t got = base[half + i];
                if (got != exp) rec.Record(testId, pass, base + half + i, exp, got);
            }
            break;
        }
        case 6: { // Moving inversions 64-bit (shifting 64-bit pattern + walking-1/0 data bits)
            uint64_t basePat = 0x8000000000000001ULL;
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                base[i] = Rotl64(basePat, static_cast<int>(i));
            }
            RamMemoryFence();
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                uint64_t exp = Rotl64(basePat, static_cast<int>(i));
                uint64_t got = base[i];
                if (got != exp) rec.Record(testId, pass, base + i, exp, got);
                base[i] = ~exp;
            }
            RamMemoryFence();
            for (size_t i = qwords; i > 0 && !stop.load(std::memory_order_relaxed); --i) {
                size_t idx = i - 1;
                uint64_t exp = ~Rotl64(basePat, static_cast<int>(idx));
                uint64_t got = base[idx];
                if (got != exp) rec.Record(testId, pass, base + idx, exp, got);
                base[idx] = ~exp;
            }
            RamMemoryFence();
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                uint64_t exp = Rotl64(basePat, static_cast<int>(i));
                uint64_t got = base[i];
                if (got != exp) rec.Record(testId, pass, base + i, exp, got);
            }
            // Walking-1 and walking-0 data bit sweeps (subset per pass for speed, full 64 over passes)
            int startBit = (pass * 8) & 63;
            for (int k = 0; k < 8 && !stop.load(std::memory_order_relaxed); ++k) {
                uint64_t w1 = 1ULL << ((startBit + k) & 63);
                RunMovingInversions(base, qwords, w1, useAvx2, turbo, testId, pass, rec, stop);
            }
            break;
        }
        case 7: { // Random sequence
            uint64_t seed0 = 0x0F1E2D3C4B5A6978ULL + pass;
            uint64_t s = seed0;
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                base[i] = SplitMix64(s);
            }
            RamMemoryFence();
            s = seed0;
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                uint64_t exp = SplitMix64(s);
                uint64_t got = base[i];
                if (got != exp) rec.Record(testId, pass, base + i, exp, got);
                base[i] = ~exp;
            }
            RamMemoryFence();
            s = seed0;
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                uint64_t exp = ~SplitMix64(s);
                uint64_t got = base[i];
                if (got != exp) rec.Record(testId, pass, base + i, exp, got);
            }
            break;
        }
        case 8: { // Modulo 20 & adjacent-cell coupling
            const uint64_t pat = 0x5A5A5A5A5A5A5A5AULL;
            const uint64_t bg  = ~pat;
            for (int off = pass % 4; off < 20 && !stop.load(std::memory_order_relaxed); off += 4) {
                fill(base, qwords, bg);
                for (size_t i = static_cast<size_t>(off); i < qwords && !stop.load(std::memory_order_relaxed); i += 20) {
                    base[i] = pat;
                }
                RamMemoryFence();
                for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                    uint64_t exp = ((i % 20) == static_cast<size_t>(off)) ? pat : bg;
                    uint64_t got = base[i];
                    if (got != exp) rec.Record(testId, pass, base + i, exp, got);
                }
            }
            // Adjacent cell coupling check (alternating 0x5555... / 0xAAAA...)
            const uint64_t c0 = 0x5555555555555555ULL;
            const uint64_t c1 = 0xAAAAAAAAAAAAAAAAULL;
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                base[i] = (i & 1) ? c1 : c0;
            }
            RamMemoryFence();
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                uint64_t exp = (i & 1) ? c1 : c0;
                uint64_t got = base[i];
                if (got != exp) rec.Record(testId, pass, base + i, exp, got);
                base[i] = ~exp;
            }
            RamMemoryFence();
            for (size_t i = 0; i < qwords && !stop.load(std::memory_order_relaxed); ++i) {
                uint64_t exp = (i & 1) ? c0 : c1;
                uint64_t got = base[i];
                if (got != exp) rec.Record(testId, pass, base + i, exp, got);
            }
            break;
        }
        case 9: { // Bit fade
            fill(base, qwords, 0ULL);
            for (int s = 0; s < bitFadeSec * 10 && !stop.load(std::memory_order_relaxed); ++s) {
                Sleep(100);
            }
            VerifyRangePattern(base, qwords, 0ULL, useAvx2, testId, pass, rec, stop);
            if (!stop.load(std::memory_order_relaxed)) {
                fill(base, qwords, ~0ULL);
                for (int s = 0; s < bitFadeSec * 10 && !stop.load(std::memory_order_relaxed); ++s) {
                    Sleep(100);
                }
                VerifyRangePattern(base, qwords, ~0ULL, useAvx2, testId, pass, rec, stop);
            }
            break;
        }
    }
}

} // namespace

TestReport RunMemoryTests(
    const SystemInfo& sysInfo,
    const TestConfig& config,
    std::atomic<bool>& stopFlag,
    PhysicalMemoryBuffer& retainedBuffer,
    ProgressCallback onProgress,
    LogCallback onLog,
    ErrorCallback onError)
{
    TestReport report;
    GetLocalTime(&report.startTime);
    GetSystemTimeAsFileTime(&report.startUtc);
    report.sysInfo = sysInfo;
    report.config = config;

    const auto& defs = GetTestDefinitions();
    report.testResults.resize(defs.size());
    for (size_t i = 0; i < defs.size(); ++i) {
        report.testResults[i].testId = defs[i].id;
        report.testResults[i].name = defs[i].Name();
        report.testResults[i].desc = defs[i].Desc();
    }

    int threads = config.threads > 0 ? config.threads : static_cast<int>(sysInfo.logicalCores);
    if (!config.turboMode && !config.stressMode && config.threads == 0) {
        threads = std::max(1, threads / 2);
    }
    threads = std::max(1, std::min(threads, 128));
    report.actualThreads = threads;

    std::vector<int> testsToRun = config.enabledTests;
    if (testsToRun.empty()) {
        for (int i = 0; i <= 8; ++i) testsToRun.push_back(i);
        if (config.bitFade || config.stressMode) testsToRun.push_back(9);
    }

    if (config.testMB == 0 || (!config.burnInMode && config.passes <= 0)) {
        report.status = TestRunStatus::InvalidConfig;
        report.conclusionText = Tr(
            L"Cấu hình không hợp lệ: dung lượng kiểm tra hoặc số lượt không hợp lệ.",
            L"Invalid configuration: test size or pass count is invalid.");
        if (onLog) onLog(report.conclusionText);
        return report;
    }

    // Validate test IDs
    for (int tid : testsToRun) {
        if (tid < 0 || tid >= static_cast<int>(defs.size())) {
            report.status = TestRunStatus::InvalidConfig;
            report.conclusionText = Tr(
                L"Cấu hình không hợp lệ: mã bài test ngoài phạm vi cho phép.",
                L"Invalid configuration: test ID out of range.");
            if (onLog) onLog(report.conclusionText);
            return report;
        }
    }

    if (onLog) onLog(Tr(L"Đang cấp phát và khóa bộ nhớ...", L"Allocating and locking memory..."));
    std::wstring allocLog;
    if (!retainedBuffer.Allocate(config.testMB, sysInfo.isAdmin, allocLog)) {
        if (onLog) onLog(allocLog);
        report.status = TestRunStatus::AllocationFailed;
        report.conclusionText = allocLog;
        return report;
    }
    if (onLog) onLog(allocLog);

    report.testedMB = retainedBuffer.ByteSize() / (1024ULL * 1024ULL);
    report.usedPhysicalMode = retainedBuffer.IsPhysicalMode();

    if (config.selftest && onLog) {
        onLog(Tr(L"*** CHẾ ĐỘ TỰ KIỂM TRA: sẽ chèn lỗi giả lập vào bit 21 (chip C3) và bit 45 (chip C6) ***",
                 L"*** SELFTEST MODE: will inject simulated errors at bit 21 (chip C3) and bit 45 (chip C6) ***"));
    }

    // RAII guard for execution state & process priority
    struct ProcessRuntimeGuard {
        DWORD prevPriority = 0;
        bool elevated = false;
        explicit ProcessRuntimeGuard(bool elevate) {
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_AWAYMODE_REQUIRED);
            prevPriority = GetPriorityClass(GetCurrentProcess());
            if (elevate) {
                elevated = (SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS) != FALSE);
            }
        }
        ~ProcessRuntimeGuard() {
            if (elevated && prevPriority != 0) {
                SetPriorityClass(GetCurrentProcess(), prevPriority);
            }
            SetThreadExecutionState(ES_CONTINUOUS);
        }
        ProcessRuntimeGuard(const ProcessRuntimeGuard&) = delete;
        ProcessRuntimeGuard& operator=(const ProcessRuntimeGuard&) = delete;
    } runtimeGuard(config.turboMode || config.stressMode);

    ErrorRecorder rec{sysInfo, retainedBuffer, config, report, onError};

    uint64_t totalQwords = retainedBuffer.ByteSize() / sizeof(uint64_t);
    uint64_t* basePtr = reinterpret_cast<uint64_t*>(retainedBuffer.BasePtr());

    LARGE_INTEGER freq{}, tStart{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&tStart);

    int maxPasses = (config.stressMode || (config.burnInMode && config.burnInHours == 0))
                        ? 999999 : std::max(1, config.passes);

    for (int pass = 1; pass <= maxPasses && !stopFlag.load(std::memory_order_relaxed); ++pass) {
        if (config.burnInMode && config.burnInHours > 0) {
            LARGE_INTEGER now{};
            QueryPerformanceCounter(&now);
            double el = static_cast<double>(now.QuadPart - tStart.QuadPart) / freq.QuadPart;
            if (el >= config.burnInHours * 3600.0) break;
        }

        for (size_t ti = 0; ti < testsToRun.size() && !stopFlag.load(std::memory_order_relaxed); ++ti) {
            int tid = testsToRun[ti];
            if (tid < 0 || tid >= static_cast<int>(defs.size())) continue;

            LARGE_INTEGER tTest0{};
            QueryPerformanceCounter(&tTest0);
            uint64_t errBefore = rec.totalCount.load(std::memory_order_relaxed);

            report.testResults[tid].ran = true;

            if (onProgress) {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                ProgressState ps;
                ps.currentPass = pass;
                ps.totalPasses = maxPasses;
                ps.currentTestId = tid;
                ps.currentTestName = defs[tid].Name();
                ps.elapsedSec = static_cast<double>(now.QuadPart - tStart.QuadPart) / freq.QuadPart;
                ps.totalErrors = errBefore;
                if (maxPasses < 999999) {
                    double done = static_cast<double>((pass - 1) * testsToRun.size() + ti);
                    ps.percent = static_cast<int>((done * 100.0) / (maxPasses * testsToRun.size()));
                } else {
                    ps.percent = static_cast<int>(((ti + 1) * 100.0) / testsToRun.size());
                }
                onProgress(ps);
            }

            struct ThreadJoinGuard {
                std::vector<std::thread>& threads;
                std::atomic<bool>& stop;
                bool completed = false;
                ~ThreadJoinGuard() {
                    if (!completed) stop.store(true, std::memory_order_relaxed);
                    for (auto& th : threads) {
                        if (th.joinable()) th.join();
                    }
                }
            };
            std::vector<std::thread> workers;
            workers.reserve(threads);
            ThreadJoinGuard joinGuard{workers, stopFlag};
            size_t sliceQwords = totalQwords / threads;
            for (int w = 0; w < threads; ++w) {
                size_t startQ = w * sliceQwords;
                size_t countQ = (w == threads - 1) ? (totalQwords - startQ) : sliceQwords;
                workers.emplace_back([&, w, startQ, countQ]() {
                    if (config.turboMode || config.stressMode) {
                        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
                    }
                    RunSingleTestSlice(tid, pass, basePtr + startQ, countQ,
                                       sysInfo.hasAvx2, config.turboMode || config.stressMode,
                                       config.bitFadeWaitSec, rec, stopFlag);
                });
            }
            for (auto& th : workers) th.join();
            joinGuard.completed = true;

            if (config.selftest && pass == 1 && tid == 2) {
                uint64_t simVal = 0;
                rec.Record(tid, pass, basePtr + 100, simVal, simVal ^ (1ULL << 21));
                rec.Record(tid, pass, basePtr + 200, simVal, simVal ^ (1ULL << 45));
            }

            LARGE_INTEGER tTest1{};
            QueryPerformanceCounter(&tTest1);
            double testSec = static_cast<double>(tTest1.QuadPart - tTest0.QuadPart) / freq.QuadPart;
            uint64_t errAfter = rec.totalCount.load(std::memory_order_relaxed);
            uint64_t newErr = errAfter - errBefore;

            report.testResults[tid].errors += newErr;
            report.testResults[tid].elapsedSec += testSec;
            if (newErr > 0) report.testResults[tid].passed = false;

            double gbProcessed = (static_cast<double>(retainedBuffer.ByteSize()) * 2.0) / (1000.0 * 1000.0 * 1000.0);
            double bw = (testSec > 0.001) ? (gbProcessed / testSec) : 0.0;

            if (onLog) {
                std::wstringstream ss;
                ss << L"Test " << tid << L" (" << defs[tid].Name() << L"): "
                   << (newErr == 0 ? Tr(L"ĐẠT", L"PASS") : (std::to_wstring(newErr) + Tr(L" LỖI", L" ERRORS")))
                   << L" (" << std::fixed << std::setprecision(1) << testSec << L"s, "
                   << bw << L" GB/s)";
                onLog(ss.str());
            }
            if (onProgress) {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                ProgressState ps;
                ps.currentPass = pass;
                ps.totalPasses = maxPasses;
                ps.currentTestId = tid;
                ps.currentTestName = defs[tid].Name();
                ps.elapsedSec = static_cast<double>(now.QuadPart - tStart.QuadPart) / freq.QuadPart;
                ps.bandwidthGBs = bw;
                ps.totalErrors = errAfter;
                ps.percent = (maxPasses < 999999)
                    ? static_cast<int>((((pass - 1) * testsToRun.size() + ti + 1) * 100.0) / (maxPasses * testsToRun.size()))
                    : 100;
                onProgress(ps);
            }
        }
        if (!stopFlag.load(std::memory_order_relaxed)) {
            report.passesCompleted = pass;
        }
    }

    LARGE_INTEGER tEnd{};
    QueryPerformanceCounter(&tEnd);
    GetSystemTimeAsFileTime(&report.endUtc);
    report.totalElapsedSec = static_cast<double>(tEnd.QuadPart - tStart.QuadPart) / freq.QuadPart;
    report.stoppedByUser = stopFlag.load(std::memory_order_relaxed);
    report.totalErrors = rec.totalCount.load(std::memory_order_relaxed);
    report.truncatedErrors = (report.totalErrors > report.errors.size())
                                 ? (report.totalErrors - report.errors.size())
                                 : 0;
    report.combinedDiffMask = rec.combinedMask.load(std::memory_order_relaxed);
    if (report.totalErrors > 0) {
        report.status = TestRunStatus::ErrorsFound;
    } else if (report.stoppedByUser) {
        report.status = TestRunStatus::Cancelled;
    } else {
        report.status = TestRunStatus::Success;
    }

    // Query WHEA ECC events strictly within [startUtc, endUtc]
    report.wheaEvents = QueryWheaEccEvents(report.startUtc, report.endUtc, sysInfo.dimms);
    if (report.totalErrors == 0 && !report.wheaEvents.empty()) {
        bool hasUncorrectable = false;
        for (const auto& ev : report.wheaEvents) {
            if (ev.uncorrectable) {
                hasUncorrectable = true;
                break;
            }
        }
        report.status = hasUncorrectable
                            ? TestRunStatus::UncorrectableHardwareError
                            : TestRunStatus::HardwareEventsFound;
    }

    AnalyzeFaultsAndBuildConclusion(report);
    return report;
}

static std::vector<uint64_t> FilterValidPageVAs(const PhysicalMemoryBuffer& buf,
                                                const std::vector<uint64_t>& pageVAs) {
    std::vector<uint64_t> valid;
    const uint8_t* base = buf.BasePtr();
    uint64_t byteSize = buf.ByteSize();
    if (!base || byteSize < 4096 || pageVAs.empty()) return valid;

    uint64_t startAddr = reinterpret_cast<uint64_t>(base);
    uint64_t endAddr = startAddr + byteSize;
    if (endAddr < startAddr) return valid;

    valid.reserve(pageVAs.size());
    for (uint64_t va : pageVAs) {
        if ((va & 0xFFFULL) != 0) continue; // Must be 4KB aligned
        if (va < startAddr || va > endAddr - 4096ULL) continue;
        valid.push_back(va);
    }
    return valid;
}

uint64_t RetestErrorPages(
    const PhysicalMemoryBuffer& buf,
    const std::vector<uint64_t>& pageVAs,
    int loops,
    bool useAvx2,
    std::atomic<bool>& stopFlag,
    LogCallback onLog)
{
    std::vector<uint64_t> validPages = FilterValidPageVAs(buf, pageVAs);
    if (validPages.empty()) return 0;
    uint64_t totalErr = 0;
    const uint64_t pats[2] = {0x5555555555555555ULL, 0xAAAAAAAAAAAAAAAAULL};

    for (int l = 1; l <= loops && !stopFlag.load(std::memory_order_relaxed); ++l) {
        uint64_t loopErr = 0;
        for (uint64_t va : validPages) {
            uint64_t* p = reinterpret_cast<uint64_t*>(va);
            for (uint64_t pat : pats) {
                StreamFill64(p, 512, pat, useAvx2);
                for (size_t i = 0; i < 512; ++i) {
                    if (p[i] != pat) loopErr++;
                }
            }
        }
        totalErr += loopErr;
        if (onLog) {
            std::wstringstream ss;
            ss << Tr(L"Vòng ", L"Loop ") << l << L"/" << loops << L": " << loopErr << Tr(L" lỗi", L" errors");
            onLog(ss.str());
        }
    }
    return totalErr;
}

void RunThermalProbe(
    const PhysicalMemoryBuffer& buf,
    const std::vector<uint64_t>& pageVAs,
    bool useAvx2,
    std::atomic<bool>& stopFlag,
    ThermalCallback onTick)
{
    std::vector<uint64_t> validPages = FilterValidPageVAs(buf, pageVAs);
    if (validPages.empty()) return;
    LARGE_INTEGER freq{}, tLast{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&tLast);

    uint64_t totalErr = 0;
    uint64_t windowErr = 0;
    uint64_t loops = 0;
    const uint64_t pat = 0xA5A5A5A55A5A5A5AULL;

    while (!stopFlag.load(std::memory_order_relaxed)) {
        for (uint64_t va : validPages) {
            if (stopFlag.load(std::memory_order_relaxed)) break;
            uint64_t* p = reinterpret_cast<uint64_t*>(va);
            StreamFill64(p, 512, pat, useAvx2);
            for (size_t i = 0; i < 512; ++i) {
                if (p[i] != pat) {
                    totalErr++;
                    windowErr++;
                }
            }
        }
        loops++;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        double dt = static_cast<double>(now.QuadPart - tLast.QuadPart) / freq.QuadPart;
        if (dt >= 1.0) {
            if (onTick) onTick(windowErr / dt, totalErr, loops);
            windowErr = 0;
            tLast = now;
        }
    }
}

void AnalyzeFaultsAndBuildConclusion(TestReport& report) {
    report.chipFaults.clear();
    if (report.status == TestRunStatus::AllocationFailed ||
        report.status == TestRunStatus::InvalidConfig) {
        return;
    }
    int bitsPerChip = 8;
    if (report.config.chipWidth == ChipWidthMode::X16) bitsPerChip = 16;
    else if (report.config.chipWidth == ChipWidthMode::X4) bitsPerChip = 4;

    if (report.totalErrors == 0 && report.wheaEvents.empty()) {
        if (report.stoppedByUser) {
            report.conclusionText = Tr(L"KẾT QUẢ: chưa phát hiện lỗi (bài test bị dừng giữa chừng).",
                                       L"RESULT: no errors detected (test stopped by user).");
        } else {
            report.conclusionText = Tr(L"KẾT QUẢ: KHÔNG PHÁT HIỆN LỖI RAM trên vùng đã kiểm tra.",
                                       L"RESULT: NO RAM ERRORS DETECTED in the tested region.");
        }
        return;
    }

    if (report.totalErrors == 0 && !report.wheaEvents.empty()) {
        std::wstringstream ss;
        ss << Tr(L"KẾT QUẢ: phần mềm không đọc thấy lỗi, NHƯNG phần cứng ECC đã phát hiện ",
                 L"RESULT: software read no errors, BUT hardware ECC logged ")
           << report.wheaEvents.size()
           << Tr(L" lỗi trong nhật ký WHEA.", L" events in the WHEA log.");
        report.conclusionText = ss.str();
        return;
    }

    // Group errors by (dimmIndex, chipNumber) using full aggregation (independent of 500-row cap)
    struct Agg { uint64_t cnt = 0; uint64_t mask = 0; };
    std::map<std::pair<int, int>, Agg> byChip;
    if (!report.fullChipAgg.empty()) {
        for (const auto& [key, val] : report.fullChipAgg) {
            byChip[key] = {val.first, val.second};
        }
    } else {
        for (const auto& e : report.errors) {
            int bpc = bitsPerChip;
            if (e.dimmIndex >= 0 && e.dimmIndex < static_cast<int>(report.sysInfo.dimms.size()) &&
                report.sysInfo.dimms[e.dimmIndex].isSoldered) {
                bpc = 16;
            }
            std::set<int> chips;
            for (int b = 0; b < 64; ++b) {
                if (e.diffBits & (1ULL << b)) {
                    chips.insert((b / bpc) + 1);
                }
            }
            for (int c : chips) {
                auto& a = byChip[{e.dimmIndex, c}];
                a.cnt++;
                a.mask |= e.diffBits;
            }
        }
    }

    bool singleDimmCertain = (!report.sysInfo.isInterleaved && report.usedPhysicalMode);
    for (const auto& [key, agg] : byChip) {
        ChipFaultSummary cf;
        cf.dimmIndex = key.first;
        cf.chipNumber = key.second;
        cf.errorCount = agg.cnt;
        cf.bitMask = agg.mask;
        int bpc = bitsPerChip;
        int dqStart = (cf.chipNumber - 1) * bpc;
        int dqEnd = dqStart + bpc - 1;
        std::wstringstream lbl;
        lbl << L"C" << cf.chipNumber << L" (DQ" << dqStart << L"-" << dqEnd << L")";
        cf.label = lbl.str();
        bool twoRank = (report.config.rankMode == RankMode::Rank2) ||
                       (cf.dimmIndex >= 0 && cf.dimmIndex < static_cast<int>(report.sysInfo.dimms.size()) &&
                        report.sysInfo.dimms[cf.dimmIndex].ranks >= 2);
        cf.certain = singleDimmCertain && !twoRank;
        report.chipFaults.push_back(cf);
    }

    std::sort(report.chipFaults.begin(), report.chipFaults.end(),
              [](const ChipFaultSummary& a, const ChipFaultSummary& b) {
                  return a.errorCount > b.errorCount;
              });

    uint64_t uniquePages = report.totalUniqueErrorPages > 0
                               ? report.totalUniqueErrorPages
                               : report.errorPageVA.size();
    std::wstringstream ss;
    ss << Tr(L"KẾT QUẢ: PHÁT HIỆN ", L"RESULT: DETECTED ") << report.totalErrors
       << Tr(L" LỖI (", L" ERRORS (")
       << uniquePages << Tr(L" trang nhớ khác nhau).\r\n", L" distinct memory pages).\r\n");
    ss << Tr(L"VỊ TRÍ CHIP NGHI LỖI (xếp theo số lỗi):\r\n",
             L"SUSPECTED FAULTY CHIPS (sorted by error count):\r\n");
    for (const auto& cf : report.chipFaults) {
        ss << L"  - ";
        if (cf.dimmIndex >= 0) ss << Tr(L"Thanh ", L"DIMM ") << (cf.dimmIndex + 1) << L" ";
        else if (report.sysInfo.dimms.size() > 1) ss << Tr(L"Thanh ? ", L"DIMM ? ");
        ss << cf.label << L" : " << cf.errorCount << Tr(L" lỗi, bit [", L" errors, bits [")
           << FormatBitsList(cf.bitMask) << L"] ("
           << (cf.certain ? Tr(L"KHẢ NĂNG CAO (suy luận)", L"HIGH LIKELIHOOD (inferred)")
                          : Tr(L"NGHI NGỜ", L"SUSPECTED"))
           << L")\r\n";
    }

    int setBits = 0;
    for (int b = 0; b < 64; ++b) if (report.combinedDiffMask & (1ULL << b)) setBits++;
    if (setBits == 1) {
        ss << Tr(L"Nhận định: lỗi chỉ ở 1 bit — thường là 1 chân DQ / mối hàn / 1 ô nhớ của đúng 1 chip. Khả năng thay chip là sửa được.\r\n",
                 L"Assessment: single-bit fault — typically a single DQ pin, solder joint, or cell in one chip.\r\n");
    } else if (report.chipFaults.size() == 1) {
        ss << Tr(L"Nhận định: lỗi gói gọn trong 1 lane dữ liệu — tập trung ở 1 chip nhớ.\r\n",
                 L"Assessment: errors confined to 1 data lane — localized to a single memory chip.\r\n");
    } else if (report.chipFaults.size() >= 5) {
        ss << Tr(L"Nhận định: lỗi rải ở hầu hết các chip — nghiêng về tiếp xúc khe cắm/chân vàng bẩn, ép xung/XMP, điện áp, hoặc bộ điều khiển nhớ (CPU/mainboard).\r\n",
                 L"Assessment: errors spread across most chips — likely dirty slot contacts, unstable XMP/overclock, voltage, or memory controller.\r\n");
    } else {
        ss << Tr(L"Nhận định: lỗi ở ", L"Assessment: errors across ") << report.chipFaults.size()
           << Tr(L" lane dữ liệu — có thể nhiều chip hỏng hoặc lỗi đường địa chỉ/lệnh chung.\r\n",
                 L" data lanes — multiple chips or shared address/command bus issue.\r\n");
    }

    if (report.sysInfo.dimms.size() > 1 && report.sysInfo.isInterleaved) {
        ss << Tr(L"Lưu ý: máy đang cắm ", L"Note: ") << report.sysInfo.dimms.size()
           << Tr(L" thanh chạy xen kẽ kênh nên Windows không cho biết lỗi thuộc thanh nào. Hãy tháo để test TỪNG THANH một để biết chính xác thanh lỗi.",
                 L" DIMMs are running interleaved, so Windows cannot isolate which module failed. Test ONE DIMM at a time to identify the faulty stick.");
    } else if (!report.usedPhysicalMode) {
        ss << Tr(L"Lưu ý: đang ở chế độ thường (chưa có địa chỉ vật lý). Chạy bằng quyền Administrator + bật Lock Pages để có địa chỉ vật lý.",
                 L"Note: running in standard VirtualAlloc mode (no physical addresses). Run as Administrator with Lock Pages for physical addressing.");
    }
    report.conclusionText = ss.str();
}

} // namespace ramtest
