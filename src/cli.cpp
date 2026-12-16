#include "cli.h"
#include "types.h"
#include "hw_info.h"
#include "privilege_awe.h"
#include "test_engine.h"
#include "report_html.h"
#include <iostream>
#include <sstream>
#include <iomanip>
#include <atomic>
#include <io.h>
#include <fcntl.h>

namespace ramtest {

int RunCliMode(int argc, wchar_t** argv) {
    HANDLE hStdOut = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD fileType = (hStdOut && hStdOut != INVALID_HANDLE_VALUE) ? GetFileType(hStdOut) : FILE_TYPE_UNKNOWN;
    if (fileType == FILE_TYPE_UNKNOWN) {
        if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
            AllocConsole();
        }
        FILE* fOut = nullptr;
        FILE* fErr = nullptr;
        freopen_s(&fOut, "CONOUT$", "w", stdout);
        freopen_s(&fErr, "CONOUT$", "w", stderr);
        _setmode(_fileno(stdout), _O_U16TEXT);
    } else {
        _setmode(_fileno(stdout), _O_U8TEXT);
    }

    TestConfig cfg;
    SystemInfo sys = CollectSystemInfo();
    cfg.testMB = static_cast<uint64_t>(std::max(64.0, sys.freeRamGB * 1024.0 * 0.7));
    cfg.passes = 1;

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--mb" && i + 1 < argc) {
            cfg.testMB = wcstoull(argv[++i], nullptr, 10);
        } else if (a == L"--passes" && i + 1 < argc) {
            cfg.passes = std::max(1, _wtoi(argv[++i]));
        } else if (a == L"--threads" && i + 1 < argc) {
            cfg.threads = std::max(1, _wtoi(argv[++i]));
        } else if (a == L"--width" && i + 1 < argc) {
            int w = _wtoi(argv[++i]);
            if (w == 16) cfg.chipWidth = ChipWidthMode::X16;
            else if (w == 4) cfg.chipWidth = ChipWidthMode::X4;
            else cfg.chipWidth = ChipWidthMode::X8;
        } else if (a == L"--ranks" && i + 1 < argc) {
            int r = _wtoi(argv[++i]);
            cfg.rankMode = (r == 2) ? RankMode::Rank2 : RankMode::Rank1;
        } else if (a == L"--turbo") {
            cfg.turboMode = true;
        } else if (a == L"--stress") {
            cfg.stressMode = true;
        } else if (a == L"--fade") {
            cfg.bitFade = true;
        } else if (a == L"--selftest") {
            cfg.selftest = true;
        } else if (a == L"--tests" && i + 1 < argc) {
            std::wstringstream ss(argv[++i]);
            std::wstring item;
            while (std::getline(ss, item, L',')) {
                if (item.empty()) continue;
                wchar_t* endPtr = nullptr;
                long tid = wcstol(item.c_str(), &endPtr, 10);
                if (endPtr != item.c_str() && *endPtr == L'\0' && tid >= 0 && tid <= 9) {
                    cfg.enabledTests.push_back(static_cast<int>(tid));
                } else {
                    std::wcerr << L"Cấu hình không hợp lệ: mã bài test '" << item << L"' không hợp lệ (0..9).\n";
                    return 4;
                }
            }
            if (cfg.enabledTests.empty()) {
                std::wcerr << L"Cấu hình không hợp lệ: danh sách --tests rỗng.\n";
                return 4;
            }
        }
    }

    std::wcout << L"RamTest Open (Chế độ dòng lệnh)\n";
    std::wcout << L"CPU: " << sys.cpuName << L" | Mainboard: " << sys.mainboard << L"\n";
    std::wcout << L"RAM: " << std::fixed << std::setprecision(1) << sys.totalRamGB
               << L" GB, trống " << sys.freeRamGB << L" GB, số thanh: " << sys.dimms.size() << L"\n";
    std::wcout << L"Quyền Administrator: " << (sys.isAdmin ? L"CÓ" : L"KHÔNG") << L"\n";

    for (const auto& d : sys.dimms) {
        std::wcout << L"  - " << d.locator << L" / " << d.bankLocator << L": "
                   << d.sizeMB << L" MB " << d.memType << L" " << d.speedMTs
                   << L" MT/s, hãng " << d.manufacturer << L", mã " << d.partNumber
                   << L", rank " << static_cast<int>(d.ranks) << L"\n";
    }

    std::atomic<bool> stopFlag{false};
    PhysicalMemoryBuffer buf;
    TestReport rep = RunMemoryTests(
        sys, cfg, stopFlag, buf,
        nullptr,
        [](const std::wstring& msg) { std::wcout << L"  " << msg << L"\n"; },
        [](const TestError& e) {
            std::wcout << L"  [LỖI #" << e.index << L"] test " << e.testId
                       << L" | " << e.locationText << L" | bit [" << e.bitText << L"]\n";
        });

    std::wcout << L"\nTrạng thái: " << TestRunStatusToString(rep.status) << L"\n";
    std::wcout << rep.conclusionText << L"\n";
    std::wstring htmlPath = SaveHtmlReport(rep);
    if (!htmlPath.empty()) {
        std::wcout << L"Báo cáo HTML: " << htmlPath << L"\n";
    }
    switch (rep.status) {
        case TestRunStatus::Success:                    return 0;
        case TestRunStatus::ErrorsFound:                return 1;
        case TestRunStatus::AllocationFailed:           return 2;
        case TestRunStatus::Cancelled:                  return 3;
        case TestRunStatus::InvalidConfig:              return 4;
        case TestRunStatus::UncorrectableHardwareError: return 5;
        case TestRunStatus::HardwareEventsFound:        return 6;
        default:                                        return 1;
    }
}

} // namespace ramtest
