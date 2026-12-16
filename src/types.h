#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include <atomic>

namespace ramtest {

enum class AppLang {
    Vi = 0,
    En = 1
};

inline AppLang g_lang = AppLang::Vi;

inline const wchar_t* Tr(const wchar_t* vi, const wchar_t* en) {
    return (g_lang == AppLang::En) ? en : vi;
}

enum class ChipWidthMode {
    Auto = 0, // x8 (8 chips per rank)
    X8   = 1, // 8 chips (8-bit each)
    X16  = 2, // 4 chips (16-bit each)
    X4   = 3  // 16 chips (4-bit each)
};

enum class RankMode {
    Auto = 0, // From SMBIOS
    Rank1 = 1,
    Rank2 = 2
};

enum class EccStatus {
    Unknown = 0,
    None,
    SupportedNotEnabled,
    EnabledSingleBit,
    EnabledMultiBit,
    EnabledCrc
};

enum class TestRunStatus {
    Success = 0,
    ErrorsFound = 1,
    AllocationFailed = 2,
    Cancelled = 3,
    InvalidConfig = 4,
    HardwareEventsFound = 5,
    UncorrectableHardwareError = 6
};

inline const wchar_t* TestRunStatusToString(TestRunStatus st) {
    switch (st) {
        case TestRunStatus::Success:                    return Tr(L"Thành công (không lỗi)", L"Success (no errors)");
        case TestRunStatus::ErrorsFound:                return Tr(L"Phát hiện lỗi RAM", L"Errors found");
        case TestRunStatus::AllocationFailed:           return Tr(L"Lỗi cấp phát bộ nhớ", L"Memory allocation failed");
        case TestRunStatus::Cancelled:                  return Tr(L"Đã hủy bởi người dùng", L"Cancelled by user");
        case TestRunStatus::InvalidConfig:              return Tr(L"Cấu hình không hợp lệ", L"Invalid configuration");
        case TestRunStatus::HardwareEventsFound:        return Tr(L"Cảnh báo: phần cứng báo lỗi ECC (WHEA)", L"Warning: hardware reported ECC events (WHEA)");
        case TestRunStatus::UncorrectableHardwareError: return Tr(L"Lỗi phần cứng nghiêm trọng (WHEA Uncorrectable)", L"Critical hardware error (WHEA Uncorrectable)");
        default:                                        return Tr(L"Không rõ", L"Unknown");
    }
}

struct DimmInfo {
    std::wstring locator;      // e.g., DIMM_A1
    std::wstring bankLocator;  // e.g., CHANNEL A
    uint64_t sizeMB = 0;
    std::wstring memType;      // DDR4, DDR5, LPDDR5, etc.
    uint32_t speedMTs = 0;     // Configured speed (MT/s)
    uint32_t maxSpeedMTs = 0;  // Max supported speed (MT/s)
    std::wstring manufacturer;
    std::wstring partNumber;
    uint8_t ranks = 1;
    uint16_t totalWidth = 64;
    uint16_t dataWidth = 64;
    bool isSoldered = false;   // Onboard / LPDDR
    bool isLpddr = false;
    bool isDdr5 = false;
    uint64_t mapStartAddr = 0; // SMBIOS Type 20
    uint64_t mapEndAddr = 0;
    bool hasAddressMap = false;
};

struct SystemInfo {
    std::wstring computerName;
    std::wstring cpuName;
    std::wstring mainboard;
    double totalRamGB = 0.0;
    double freeRamGB = 0.0;
    uint32_t logicalCores = 1;
    bool isAdmin = false;
    bool hasLockMemPrivilege = false;
    bool isLaptop = false;
    bool onBattery = false;
    bool hasAvx2 = false;
    bool hasSse2 = false;
    bool smbiosOk = false;
    EccStatus eccStatus = EccStatus::None;
    std::vector<DimmInfo> dimms;
    bool isInterleaved = true;
    uint32_t channelCount = 1;
    double theoreticalBandwidthGBs = 0.0;
    std::vector<std::wstring> configWarnings;
};

struct TestError {
    size_t index = 0;
    int testId = 0;
    int pass = 1;
    uint64_t virtualAddr = 0;
    uint64_t physicalAddr = 0;
    bool hasPhysicalAddr = false;
    uint64_t expected = 0;
    uint64_t actual = 0;
    uint64_t diffBits = 0;
    int dimmIndex = -1; // -1 = unknown / interleaved
    std::wstring locationText;
    std::wstring bitText;
};

struct TestItemResult {
    int testId = 0;
    std::wstring name;
    std::wstring desc;
    uint64_t errors = 0;
    double elapsedSec = 0.0;
    bool ran = false;
    bool passed = true;
};

struct WheaEccEvent {
    int index = 0;
    std::wstring timestamp;
    uint32_t eventId = 0;
    bool uncorrectable = false;
    uint64_t mciStat = 0;
    uint64_t mciAddr = 0;
    bool hasAddr = false;
    int channel = -1;
    int rank = -1;
    int device = -1;
    int bit = -1;
    int dimmIndex = -1;
};

struct ChipFaultSummary {
    int dimmIndex = -1; // -1 if interleaved
    std::wstring label; // e.g., "C3 (DQ16-23)"
    int chipNumber = 0; // 1-based
    uint64_t errorCount = 0;
    uint64_t bitMask = 0;
    bool certain = false; // true = red, false = orange (suspected/interleaved/2-rank)
    bool fromWhea = false;
};

struct TestConfig {
    uint64_t testMB = 1024;
    int passes = 4;
    int threads = 0; // 0 = auto
    ChipWidthMode chipWidth = ChipWidthMode::Auto;
    RankMode rankMode = RankMode::Auto;
    bool turboMode = true;   // AVX2/SSE2 non-temporal + high priority
    bool stressMode = false; // Extreme continuous mode
    bool bitFade = false;
    int bitFadeWaitSec = 15;
    bool beepOnError = false;
    bool selftest = false;
    bool burnInMode = false;
    int burnInHours = 0; // 0 = continuous
    bool burnInAutoSave = false;
    std::vector<int> enabledTests; // 0..9
};

struct TestReport {
    SYSTEMTIME startTime{};
    FILETIME startUtc{};
    FILETIME endUtc{};
    TestRunStatus status = TestRunStatus::Success;
    SystemInfo sysInfo;
    TestConfig config;
    uint64_t testedMB = 0;
    bool usedPhysicalMode = false;
    int actualThreads = 1;
    int passesCompleted = 0;
    double totalElapsedSec = 0.0;
    bool stoppedByUser = false;
    uint64_t totalErrors = 0;
    uint64_t truncatedErrors = 0;
    uint64_t totalUniqueErrorPages = 0;
    uint64_t combinedDiffMask = 0;
    std::array<uint64_t, 64> bitErrorCounts{};
    std::map<int, uint64_t> dimmErrorCounts; // dimmIndex (-1 = unknown/interleaved) -> error count
    std::map<std::pair<int, int>, std::pair<uint64_t, uint64_t>> fullChipAgg; // (dimmIndex, chipNumber) -> (count, bitMask)
    std::vector<TestItemResult> testResults;
    std::vector<TestError> errors; // capped at 500 detailed rows
    std::vector<uint64_t> errorPageVA; // for re-test / thermal probe
    std::vector<WheaEccEvent> wheaEvents;
    std::vector<ChipFaultSummary> chipFaults;
    std::wstring conclusionText;
};

} // namespace ramtest
