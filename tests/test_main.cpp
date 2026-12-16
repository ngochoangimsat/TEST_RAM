#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <iostream>
#include <vector>
#include <string>
#include <fstream>
#include <sstream>
#include <cstring>
#include <cstdlib>
#include <limits>

#include "../src/types.h"
#include "../src/mem_kernels.h"
#include "../src/hw_info.h"
#include "../src/report_html.h"
#include "../src/test_engine.h"
#include "../src/privilege_awe.h"

using namespace ramtest;

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " - " << (msg) << "\n"; \
        g_failures++; \
    } \
} while (0)

static void TestMemKernels() {
    std::cout << "Running TestMemKernels...\n";
    CpuFeatures cpu = DetectCpuFeatures();
    CHECK(cpu.sse2, "x64 CPU must support SSE2");

    const size_t sizes[] = {1, 7, 15, 63, 64, 65, 513, 4096};
    std::vector<bool> avxModes = {false};
    if (cpu.avx2) avxModes.push_back(true);

    for (bool useAvx2 : avxModes) {
        for (size_t n : sizes) {
            std::vector<uint64_t> buf(n, 0);
            const uint64_t pat = 0xA5A55A5A12345678ULL;
            StreamFill64(buf.data(), n, pat, useAvx2);
            RamMemoryFence();
            CHECK(FastVerify64(buf.data(), n, pat, useAvx2), "FastVerify64 should pass after StreamFill64");

            // Flip first, middle, and last qword
            buf[0] ^= 1ULL;
            CHECK(!FastVerify64(buf.data(), n, pat, useAvx2), "FastVerify64 must detect bit flip at index 0");
            buf[0] = pat;

            if (n > 1) {
                buf[n - 1] ^= (1ULL << 63);
                CHECK(!FastVerify64(buf.data(), n, pat, useAvx2), "FastVerify64 must detect bit flip at tail");
                buf[n - 1] = pat;
            }
        }

        // StreamFillPattern64 + StreamCopy64
        const size_t n = 1027;
        uint64_t pat64[64]{};
        for (int i = 0; i < 64; ++i) pat64[i] = 0x0102030405060708ULL ^ (static_cast<uint64_t>(i) * 0x9E3779B97F4A7C15ULL);
        std::vector<uint64_t> src(n, 0), dst(n, 0);
        StreamFillPattern64(src.data(), n, pat64, useAvx2);
        RamMemoryFence();
        for (size_t i = 0; i < n; ++i) {
            CHECK(src[i] == pat64[i & 63], "StreamFillPattern64 mismatch");
            if (src[i] != pat64[i & 63]) break;
        }
        StreamCopy64(dst.data(), src.data(), n, useAvx2);
        RamMemoryFence();
        CHECK(std::memcmp(src.data(), dst.data(), n * sizeof(uint64_t)) == 0, "StreamCopy64 must match src");
    }
}

static void AppendSmbiosStruct(std::vector<uint8_t>& out, const std::vector<uint8_t>& formatted,
                               const std::vector<std::string>& strings) {
    out.insert(out.end(), formatted.begin(), formatted.end());
    if (strings.empty()) {
        out.push_back(0);
        out.push_back(0);
    } else {
        for (const auto& s : strings) {
            out.insert(out.end(), s.begin(), s.end());
            out.push_back(0);
        }
        out.push_back(0);
    }
}

static void TestSmbiosParser() {
    std::cout << "Running TestSmbiosParser...\n";
    std::vector<uint8_t> raw;

    // Type 2: Baseboard (len=8), manufacturer=1, product=2
    {
        std::vector<uint8_t> t2(8, 0);
        t2[0] = 2; t2[1] = 8; t2[2] = 1; t2[3] = 0;
        t2[4] = 1; t2[5] = 2;
        AppendSmbiosStruct(raw, t2, {"ASUS", "ROG-TEST"});
    }
    // Type 3: Chassis (len=6), type=9 (Laptop)
    {
        std::vector<uint8_t> t3(6, 0);
        t3[0] = 3; t3[1] = 6; t3[2] = 2; t3[3] = 0;
        t3[5] = 9;
        AppendSmbiosStruct(raw, t3, {});
    }
    // Type 17: Memory Device (len=34), handle=0x0010, DDR5 (0x22), 16384 MB, 5600 MT/s, ECC totalWidth=72, dataWidth=64
    {
        std::vector<uint8_t> t17(34, 0);
        t17[0] = 17; t17[1] = 34; t17[2] = 0x10; t17[3] = 0x00;
        *reinterpret_cast<uint16_t*>(&t17[8]) = 72;   // totalWidth
        *reinterpret_cast<uint16_t*>(&t17[10]) = 64;  // dataWidth
        *reinterpret_cast<uint16_t*>(&t17[12]) = 16384; // sizeMB
        t17[14] = 0x09; // DIMM
        t17[16] = 1; // locator
        t17[17] = 2; // bankLocator
        t17[18] = 0x22; // DDR5
        *reinterpret_cast<uint16_t*>(&t17[21]) = 5600; // max speed
        t17[23] = 3; // manufacturer
        t17[26] = 4; // partNumber
        t17[27] = 1; // 1 rank
        *reinterpret_cast<uint16_t*>(&t17[32]) = 5600; // configured speed
        AppendSmbiosStruct(raw, t17, {"DIMM_A1", "BANK 0", "Micron", "MTC8C1084S1"});
    }
    // Type 20: Memory Device Mapped Address (len=19) for handle 0x0010, 0..16GB, partitionWidth=1
    {
        std::vector<uint8_t> t20(19, 0);
        t20[0] = 20; t20[1] = 19; t20[2] = 0x20; t20[3] = 0x00;
        *reinterpret_cast<uint32_t*>(&t20[4]) = 0;                  // startKB
        *reinterpret_cast<uint32_t*>(&t20[8]) = 16 * 1024 * 1024 - 1; // endKB
        *reinterpret_cast<uint16_t*>(&t20[12]) = 0x0010;            // devHandle
        t20[15] = 1; // partitionWidth
        AppendSmbiosStruct(raw, t20, {});
    }
    // Type 127: End of table
    {
        std::vector<uint8_t> t127 = {127, 4, 0x7F, 0x00};
        AppendSmbiosStruct(raw, t127, {});
    }

    SystemInfo info;
    bool ok = ParseSmbiosBuffer(raw.data(), raw.size(), info);
    CHECK(ok, "ParseSmbiosBuffer should succeed");
    CHECK(info.mainboard == L"ASUS ROG-TEST", "Mainboard should parse");
    CHECK(info.isLaptop, "Chassis type 9 should set isLaptop");
    CHECK(info.dimms.size() == 1, "Should parse 1 DIMM");
    if (!info.dimms.empty()) {
        CHECK(info.dimms[0].sizeMB == 16384, "DIMM sizeMB should be 16384");
        CHECK(info.dimms[0].isDdr5, "DIMM should be DDR5");
        CHECK(info.dimms[0].speedMTs == 5600, "DIMM speed should be 5600");
        CHECK(info.dimms[0].hasAddressMap, "DIMM should have Type 20 address map");
        CHECK(!info.isInterleaved, "Single mapped DIMM should not be interleaved");
    }
    CHECK(info.eccStatus == EccStatus::EnabledSingleBit, "ECC should be inferred from 72 > 64");
}

static void TestSmbiosMalformed() {
    std::cout << "Running TestSmbiosMalformed...\n";
    SystemInfo info;

    // 1. Truncated header
    uint8_t tiny[2] = {17, 30};
    CHECK(!ParseSmbiosBuffer(tiny, sizeof(tiny), info), "Truncated SMBIOS header must not succeed");

    // 2. Declared length exceeds buffer
    uint8_t badLen[8] = {17, 40, 1, 0, 0, 0, 0, 0};
    CHECK(!ParseSmbiosBuffer(badLen, sizeof(badLen), info), "Out-of-bounds SMBIOS struct len must not succeed");

    // 3. Unterminated string-set (no \0\0 before end) - must not crash or read out-of-bounds
    std::vector<uint8_t> unterminated(34, 0);
    unterminated[0] = 17; unterminated[1] = 34; unterminated[2] = 1;
    *reinterpret_cast<uint16_t*>(&unterminated[12]) = 8192;
    unterminated[16] = 1; // points to string 1
    unterminated.push_back('A');
    unterminated.push_back('B');
    unterminated.push_back('C'); // missing '\0' and '\0\0'
    ParseSmbiosBuffer(unterminated.data(), unterminated.size(), info);
    if (!info.dimms.empty()) {
        CHECK(info.dimms[0].locator == L"DIMM", "Unterminated SMBIOS string must fall back to default locator safely");
    }
}

static void TestAllocationOverflow() {
    std::cout << "Running TestAllocationOverflow...\n";
    PhysicalMemoryBuffer buf;
    std::wstring log;
    CHECK(!buf.Allocate(0, false, log), "0 MB allocation must fail");
    CHECK(!buf.Allocate((std::numeric_limits<uint64_t>::max)(), false, log), "UINT64_MAX MB allocation must fail without overflow");
    CHECK(!buf.Allocate(1024ULL * 1024ULL * 1024ULL, false, log), "1 PB allocation must fail instead of stepping down");
}

static std::string ReadFileUtf8(const std::wstring& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static void TestHtmlReport() {
    std::cout << "Running TestHtmlReport...\n";
    wchar_t tempDir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tempDir);
    std::wstring dir(tempDir);
    if (!dir.empty() && dir.back() == L'\\') dir.pop_back();

    TestReport r;
    GetLocalTime(&r.startTime);
    r.status = TestRunStatus::ErrorsFound;
    r.sysInfo.cpuName = L"Test CPU <script>alert(\"xss\")</script> & Co";
    r.sysInfo.mainboard = L"Test Board";
    r.sysInfo.totalRamGB = 32.0;
    r.sysInfo.hasAvx2 = true;
    r.sysInfo.eccStatus = EccStatus::None;
    DimmInfo d;
    d.locator = L"DIMM_A1";
    d.sizeMB = 16384;
    d.memType = L"DDR5";
    r.sysInfo.dimms.push_back(d);

    r.testedMB = 1024;
    r.config.testMB = 1024;
    r.usedPhysicalMode = false;
    r.totalErrors = 1200;
    r.truncatedErrors = 700;
    r.totalUniqueErrorPages = 42;
    r.bitErrorCounts[21] = 1200;
    r.dimmErrorCounts[0] = 1200;
    r.fullChipAgg[{0, 3}] = {1200, (1ULL << 21)};

    for (size_t i = 0; i < 500; ++i) {
        TestError e;
        e.index = i + 1;
        e.testId = 2;
        e.pass = 1;
        e.virtualAddr = 0x100000 + i * 8;
        e.expected = 0;
        e.actual = (1ULL << 21);
        e.diffBits = (1ULL << 21);
        e.dimmIndex = 0;
        e.locationText = L"Thanh 1 C3";
        e.bitText = L"21";
        r.errors.push_back(e);
    }

    WheaEccEvent ev;
    ev.index = 1;
    ev.timestamp = L"2026-12-16T04:00:00.000Z";
    ev.eventId = 19;
    ev.uncorrectable = false;
    ev.mciStat = 0x1234;
    ev.mciAddr = 0x5678;
    ev.hasAddr = true;
    ev.dimmIndex = 0;
    r.wheaEvents.push_back(ev);

    AnalyzeFaultsAndBuildConclusion(r);

    std::wstring p1 = SaveHtmlReport(r, dir);
    std::wstring p2 = SaveHtmlReport(r, dir);
    CHECK(!p1.empty() && !p2.empty(), "SaveHtmlReport must write both files");
    CHECK(p1 != p2, "SaveHtmlReport must produce unique filenames even within the same millisecond");

    std::string html = ReadFileUtf8(p1);
    CHECK(html.find("700") != std::string::npos, "Report should state omitted detailed errors count (700)");
    CHECK(html.find("AVX2") != std::string::npos, "Report should include SIMD mode");
    CHECK(html.find("2026-12-16T04:00:00.000Z") != std::string::npos, "Report should include WHEA event");
    CHECK(html.find("Bit 21") != std::string::npos, "Report should include per-bit summary");
    CHECK(html.find("<script>") == std::string::npos, "Report must HTML-escape <script>");
    CHECK(html.find("&lt;script&gt;") != std::string::npos, "Report must contain escaped &lt;script&gt;");

    DeleteFileW(p1.c_str());
    DeleteFileW(p2.c_str());
}

static void TestEngineStatuses() {
    std::cout << "Running TestEngineStatuses...\n";
    SystemInfo sys;
    sys.logicalCores = 2;
    sys.hasSse2 = true;
    sys.hasAvx2 = DetectCpuFeatures().avx2;
    DimmInfo d;
    d.locator = L"DIMM1";
    d.sizeMB = 16384;
    sys.dimms.push_back(d);

    // 1. InvalidConfig
    {
        TestConfig cfg;
        cfg.testMB = 0;
        std::atomic<bool> stop{false};
        PhysicalMemoryBuffer buf;
        TestReport rep = RunMemoryTests(sys, cfg, stop, buf, nullptr, nullptr, nullptr);
        CHECK(rep.status == TestRunStatus::InvalidConfig, "testMB=0 must return InvalidConfig");
    }

    // 2. AllocationFailed (below 64 MB minimum in PhysicalMemoryBuffer::Allocate)
    {
        TestConfig cfg;
        cfg.testMB = 32;
        cfg.passes = 1;
        std::atomic<bool> stop{false};
        PhysicalMemoryBuffer buf;
        TestReport rep = RunMemoryTests(sys, cfg, stop, buf, nullptr, nullptr, nullptr);
        CHECK(rep.status == TestRunStatus::AllocationFailed, "testMB=32 below 64MB floor must return AllocationFailed");
    }

    // 3. Selftest (64 MB, pass 1, tests 0, 2, 3, 4, 6, 8)
    {
        TestConfig cfg;
        cfg.testMB = 64;
        cfg.passes = 1;
        cfg.threads = 2;
        cfg.selftest = true;
        cfg.enabledTests = {0, 2, 3, 4, 6, 8};
        std::atomic<bool> stop{false};
        PhysicalMemoryBuffer buf;
        TestReport rep = RunMemoryTests(sys, cfg, stop, buf, nullptr, nullptr, nullptr);
        CHECK(rep.status == TestRunStatus::ErrorsFound, "Selftest must report ErrorsFound");
        CHECK(rep.totalErrors == 2, "Selftest injects 2 errors");
        CHECK(rep.bitErrorCounts[21] == 1 && rep.bitErrorCounts[45] == 1, "Selftest bitErrorCounts must match bit 21 and 45");
        CHECK(rep.chipFaults.size() == 2, "Selftest must identify 2 faulty chips");
    }
}

static void TestRetestBoundsSafety() {
    std::cout << "Running TestRetestBoundsSafety...\n";
    PhysicalMemoryBuffer buf;
    std::wstring log;
    if (!buf.Allocate(64, false, log)) {
        CHECK(false, "64MB VirtualAlloc should succeed for retest bounds test");
        return;
    }
    uint64_t base = reinterpret_cast<uint64_t>(buf.BasePtr());
    std::atomic<bool> stop{false};
    // Pass unaligned, null, and out-of-bounds VAs: must be ignored safely without crash
    std::vector<uint64_t> badPages = {
        0ULL,
        0x1000ULL,
        base + 123ULL,               // unaligned
        base + buf.ByteSize(),       // past end
        base + buf.ByteSize() - 2048 // partial page past end
    };
    uint64_t errs = RetestErrorPages(buf, badPages, 2, false, stop, nullptr);
    CHECK(errs == 0, "Invalid/out-of-bounds pageVAs must be skipped safely");

    // Valid page inside buffer
    uint64_t validErrs = RetestErrorPages(buf, {base}, 1, false, stop, nullptr);
    CHECK(validErrs == 0, "Valid page inside buffer should retest cleanly");
}

static void TestWheaConclusion() {
    std::cout << "Running TestWheaConclusion...\n";
    TestReport rep;
    rep.totalErrors = 0;
    WheaEccEvent ev;
    ev.index = 1;
    ev.eventId = 18;
    ev.uncorrectable = true;
    rep.wheaEvents.push_back(ev);
    AnalyzeFaultsAndBuildConclusion(rep);
    CHECK(rep.conclusionText.find(L"WHEA") != std::wstring::npos, "WHEA conclusion should mention WHEA");
}

int main() {
    TestMemKernels();
    TestSmbiosParser();
    TestSmbiosMalformed();
    TestAllocationOverflow();
    TestHtmlReport();
    TestEngineStatuses();
    TestRetestBoundsSafety();
    TestWheaConclusion();

    if (g_failures == 0) {
        std::cout << "ALL TESTS PASSED!\n";
        return 0;
    } else {
        std::cerr << g_failures << " TEST(S) FAILED!\n";
        return 1;
    }
}
