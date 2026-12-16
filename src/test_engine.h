#pragma once
#include "types.h"
#include "privilege_awe.h"
#include <functional>
#include <atomic>

namespace ramtest {

struct TestDefinition {
    int id;
    const wchar_t* nameVi;
    const wchar_t* nameEn;
    const wchar_t* descVi;
    const wchar_t* descEn;
    const wchar_t* Name() const { return Tr(nameVi, nameEn); }
    const wchar_t* Desc() const { return Tr(descVi, descEn); }
};

const std::vector<TestDefinition>& GetTestDefinitions();

struct ProgressState {
    int currentPass = 1;
    int totalPasses = 1;
    int currentTestId = 0;
    std::wstring currentTestName;
    int percent = 0; // 0..100
    double bandwidthGBs = 0.0;
    double elapsedSec = 0.0;
    uint64_t totalErrors = 0;
    std::wstring statusLine;
};

using ProgressCallback = std::function<void(const ProgressState&)>;
using LogCallback = std::function<void(const std::wstring&)>;
using ErrorCallback = std::function<void(const TestError&)>;

// Runs the full RAM test suite according to `config`.
TestReport RunMemoryTests(
    const SystemInfo& sysInfo,
    const TestConfig& config,
    std::atomic<bool>& stopFlag,
    PhysicalMemoryBuffer& retainedBuffer,
    ProgressCallback onProgress,
    LogCallback onLog,
    ErrorCallback onError);

// Re-tests only the failing 4KB pages in `report.errorPageVA` (used for "Test lại vùng lỗi").
uint64_t RetestErrorPages(
    const PhysicalMemoryBuffer& buf,
    const std::vector<uint64_t>& pageVAs,
    int loops,
    bool useAvx2,
    std::atomic<bool>& stopFlag,
    LogCallback onLog);

// Thermal probe ("Dò mặt lỗi"): continuously hammers failing pages and reports errors/sec.
using ThermalCallback = std::function<void(double errPerSec, uint64_t totalErr, uint64_t loops)>;
void RunThermalProbe(
    const PhysicalMemoryBuffer& buf,
    const std::vector<uint64_t>& pageVAs,
    bool useAvx2,
    std::atomic<bool>& stopFlag,
    ThermalCallback onTick);

// Recomputes chip fault summary and conclusion text from `report`.
void AnalyzeFaultsAndBuildConclusion(TestReport& report);

} // namespace ramtest
