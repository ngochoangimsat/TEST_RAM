#include "hw_info.h"
#include "privilege_awe.h"
#include "mem_kernels.h"
#include <winevt.h>
#include <intrin.h>
#include <sstream>
#include <iomanip>
#include <set>
#include <algorithm>
#include <cstring>

#pragma comment(lib, "wevtapi.lib")

namespace ramtest {

namespace {

std::wstring ToWide(const char* s) {
    if (!s || !*s) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (len <= 0) {
        len = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
        if (len <= 0) return L"";
        std::wstring w(len - 1, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), len);
        return w;
    }
    std::wstring w(len - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), len);
    return w;
}

std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::wstring ReadRegString(HKEY root, const wchar_t* subkey, const wchar_t* valName) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) return L"";
    wchar_t buf[512]{};
    DWORD sz = sizeof(buf);
    DWORD type = 0;
    LSTATUS st = RegQueryValueExW(hKey, valName, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz);
    RegCloseKey(hKey);
    if (st == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
        return Trim(buf);
    }
    return L"";
}

const char* GetSmbiosString(const uint8_t* structPtr, size_t structLen, const uint8_t* endPtr, uint8_t idx) {
    if (idx == 0) return "";
    const char* p = reinterpret_cast<const char*>(structPtr + structLen);
    uint8_t cur = 1;
    while (reinterpret_cast<const uint8_t*>(p) < endPtr && *p) {
        if (cur == idx) return p;
        size_t sl = strlen(p);
        p += sl + 1;
        cur++;
    }
    return "";
}

std::wstring DecodeMemoryType(uint8_t typeCode) {
    switch (typeCode) {
        case 0x12: return L"DDR";
        case 0x13: return L"DDR2";
        case 0x18: return L"DDR3";
        case 0x1A: return L"DDR4";
        case 0x1B: return L"LPDDR";
        case 0x1C: return L"LPDDR2";
        case 0x1D: return L"LPDDR3";
        case 0x1E: return L"LPDDR4";
        case 0x22: return L"DDR5";
        case 0x23: return L"LPDDR5";
        default: return L"RAM";
    }
}

#pragma pack(push, 1)
struct RawSmbiosData {
    uint8_t Used20CallingMethod;
    uint8_t SMBIOSMajorVersion;
    uint8_t SMBIOSMinorVersion;
    uint8_t DmiRevision;
    uint32_t Length;
};
#pragma pack(pop)

struct Type20Entry {
    uint16_t memDevHandle;
    uint64_t startAddr;
    uint64_t endAddr;
    uint8_t partitionWidth;
};

void ParseSmbiosFromRaw(const uint8_t* p, const uint8_t* end, SystemInfo& info) {
    info.dimms.clear();
    info.smbiosOk = false;
    std::wstring boardVendor, boardProduct;
    std::vector<std::pair<uint16_t, DimmInfo>> dimmsWithHandle;
    std::vector<Type20Entry> type20s;
    uint8_t chassisType = 0;
    bool hasEccDimms = false;

    while (p + 4 <= end) {
        uint8_t type = p[0];
        uint8_t len = p[1];
        uint16_t handle = *reinterpret_cast<const uint16_t*>(p + 2);
        if (len < 4 || p + len > end) break;

        if (type == 127) break; // End of table

        if (type == 2 && len >= 8) { // Baseboard
            boardVendor = Trim(ToWide(GetSmbiosString(p, len, end, p[4])));
            boardProduct = Trim(ToWide(GetSmbiosString(p, len, end, p[5])));
        } else if (type == 3 && len >= 6) { // Chassis
            chassisType = p[5] & 0x7F;
        } else if (type == 17 && len >= 27) { // Memory Device
            uint16_t totalWidth = *reinterpret_cast<const uint16_t*>(p + 8);
            uint16_t dataWidth = *reinterpret_cast<const uint16_t*>(p + 10);
            uint16_t sizeField = *reinterpret_cast<const uint16_t*>(p + 12);
            uint8_t formFactor = p[14];
            uint8_t memTypeCode = p[18];
            uint16_t speed = (len >= 23) ? *reinterpret_cast<const uint16_t*>(p + 21) : 0;
            uint16_t extSize = (len >= 32) ? *reinterpret_cast<const uint16_t*>(p + 28) : 0;

            uint64_t sizeMB = 0;
            if (sizeField == 0x7FFF && len >= 32) {
                sizeMB = *reinterpret_cast<const uint32_t*>(p + 28) & 0x7FFFFFFFUL;
            } else if (sizeField != 0 && sizeField != 0xFFFF) {
                if (sizeField & 0x8000) {
                    sizeMB = (sizeField & 0x7FFF) / 1024;
                } else {
                    sizeMB = sizeField;
                }
            }
            (void)extSize;

            if (sizeMB > 0) {
                DimmInfo d;
                d.sizeMB = sizeMB;
                d.totalWidth = (totalWidth == 0xFFFF) ? 64 : totalWidth;
                d.dataWidth = (dataWidth == 0xFFFF) ? 64 : dataWidth;
                if (d.totalWidth > d.dataWidth) hasEccDimms = true;

                d.locator = Trim(ToWide(GetSmbiosString(p, len, end, p[16])));
                d.bankLocator = Trim(ToWide(GetSmbiosString(p, len, end, p[17])));
                d.memType = DecodeMemoryType(memTypeCode);
                d.isDdr5 = (memTypeCode == 0x22);
                d.isLpddr = (memTypeCode == 0x1B || memTypeCode == 0x1C || memTypeCode == 0x1D ||
                             memTypeCode == 0x1E || memTypeCode == 0x23);
                d.isSoldered = d.isLpddr ||
                               (d.locator.find(L"ONBOARD") != std::wstring::npos) ||
                               (d.locator.find(L"ON BOARD") != std::wstring::npos) ||
                               (formFactor == 0x09 && d.isLpddr);

                d.maxSpeedMTs = speed;
                uint16_t cfgSpeed = (len >= 34) ? *reinterpret_cast<const uint16_t*>(p + 32) : 0;
                d.speedMTs = (cfgSpeed != 0 && cfgSpeed != 0xFFFF) ? cfgSpeed : speed;
                if (len >= 84) {
                    uint32_t extSpeed = *reinterpret_cast<const uint32_t*>(p + 80);
                    if (extSpeed > 0) d.maxSpeedMTs = extSpeed;
                    uint32_t extCfg = (len >= 88) ? *reinterpret_cast<const uint32_t*>(p + 84) : 0;
                    if (extCfg > 0) d.speedMTs = extCfg;
                }

                d.manufacturer = (len >= 24) ? Trim(ToWide(GetSmbiosString(p, len, end, p[23]))) : L"";
                d.partNumber = (len >= 27) ? Trim(ToWide(GetSmbiosString(p, len, end, p[26]))) : L"";
                if (len >= 28) {
                    uint8_t attr = p[27] & 0x0F;
                    d.ranks = (attr >= 1 && attr <= 4) ? attr : 1;
                }
                if (d.locator.empty()) d.locator = L"DIMM";
                dimmsWithHandle.push_back({handle, d});
            }
        } else if (type == 20 && len >= 19) { // Memory Device Mapped Address
            uint32_t startKB = *reinterpret_cast<const uint32_t*>(p + 4);
            uint32_t endKB = *reinterpret_cast<const uint32_t*>(p + 8);
            uint16_t devHandle = *reinterpret_cast<const uint16_t*>(p + 12);
            uint8_t partWidth = p[15];
            uint64_t sAddr = static_cast<uint64_t>(startKB) * 1024ULL;
            uint64_t eAddr = (static_cast<uint64_t>(endKB) + 1ULL) * 1024ULL;
            if (startKB == 0xFFFFFFFF && len >= 35) {
                sAddr = *reinterpret_cast<const uint64_t*>(p + 19);
                eAddr = *reinterpret_cast<const uint64_t*>(p + 27) + 1ULL;
            }
            type20s.push_back({devHandle, sAddr, eAddr, partWidth});
        }

        // Advance past string-set
        const uint8_t* next = p + len;
        while (next + 1 < end && (next[0] != 0 || next[1] != 0)) {
            next++;
        }
        p = next + 2;
    }

    if (!boardVendor.empty() || !boardProduct.empty()) {
        info.mainboard = Trim(boardVendor + L" " + boardProduct);
    }
    if (chassisType == 8 || chassisType == 9 || chassisType == 10 || chassisType == 14 ||
        chassisType == 30 || chassisType == 31 || chassisType == 32) {
        info.isLaptop = true;
    }

    for (auto& [h, d] : dimmsWithHandle) {
        for (const auto& t20 : type20s) {
            if (t20.memDevHandle == h && t20.partitionWidth == 1) {
                d.hasAddressMap = true;
                d.mapStartAddr = t20.startAddr;
                d.mapEndAddr = t20.endAddr;
                break;
            }
        }
        info.dimms.push_back(d);
    }

    info.smbiosOk = !info.dimms.empty();
    if (info.dimms.size() <= 1) {
        info.isInterleaved = false;
    } else {
        bool allMapped = true;
        for (const auto& d : info.dimms) {
            if (!d.hasAddressMap) {
                allMapped = false;
                break;
            }
        }
        info.isInterleaved = !allMapped;
    }

    if (info.dimms.empty()) {
        info.eccStatus = EccStatus::Unknown;
    } else if (hasEccDimms) {
        info.eccStatus = EccStatus::EnabledSingleBit;
    } else {
        info.eccStatus = EccStatus::None;
    }
}

void ParseSmbios(SystemInfo& info) {
    DWORD sz = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (sz < sizeof(RawSmbiosData)) return;
    std::vector<uint8_t> buf(sz);
    if (GetSystemFirmwareTable('RSMB', 0, buf.data(), sz) != sz) return;

    auto* hdr = reinterpret_cast<const RawSmbiosData*>(buf.data());
    const uint8_t* p = buf.data() + sizeof(RawSmbiosData);
    const uint8_t* end = p + std::min<size_t>(hdr->Length, buf.size() - sizeof(RawSmbiosData));
    ParseSmbiosFromRaw(p, end, info);
}

} // namespace

bool ParseSmbiosBuffer(const uint8_t* data, size_t size, SystemInfo& info) {
    if (!data || size == 0) return false;
    ParseSmbiosFromRaw(data, data + size, info);
    return info.smbiosOk;
}

SystemInfo CollectSystemInfo() {
    SystemInfo info;
    wchar_t compBuf[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD compLen = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(compBuf, &compLen)) {
        info.computerName = compBuf;
    }

    info.cpuName = ReadRegString(HKEY_LOCAL_MACHINE,
        L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
        L"ProcessorNameString");
    if (info.cpuName.empty()) info.cpuName = L"x86_64 CPU";

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        info.totalRamGB = static_cast<double>(ms.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
        info.freeRamGB = static_cast<double>(ms.ullAvailPhys) / (1024.0 * 1024.0 * 1024.0);
    }

    info.logicalCores = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (info.logicalCores == 0) info.logicalCores = 1;

    info.isAdmin = IsRunningAsAdmin();
    info.hasLockMemPrivilege = EnablePrivilege(SE_LOCK_MEMORY_NAME);

    CpuFeatures cpu = DetectCpuFeatures();
    info.hasAvx2 = cpu.avx2;
    info.hasSse2 = cpu.sse2;

    SYSTEM_POWER_STATUS sps{};
    if (GetSystemPowerStatus(&sps)) {
        if ((sps.BatteryFlag & 128) == 0 && sps.BatteryFlag != 255) {
            info.isLaptop = true;
            if (sps.ACLineStatus == 0) info.onBattery = true;
        }
    }

    ParseSmbios(info);

    // Channel count & theoretical bandwidth
    if (!info.dimms.empty()) {
        std::set<std::wstring> banks;
        uint32_t minSpeed = UINT32_MAX;

        for (const auto& d : info.dimms) {
            if (!d.bankLocator.empty()) banks.insert(d.bankLocator);
            if (d.speedMTs > 0) minSpeed = std::min(minSpeed, d.speedMTs);
        }

        info.channelCount = (info.dimms.size() >= 2 && banks.size() >= 2) ? 2 :
                            (info.dimms.size() >= 2 && banks.empty() ? 2 : 1);
        uint32_t effSpeed = (minSpeed == UINT32_MAX) ? 2400 : minSpeed;
        info.theoreticalBandwidthGBs = (effSpeed * 8.0 * info.channelCount) / 1000.0;
    }

    info.configWarnings = BuildConfigWarnings(info);
    return info;
}

std::vector<std::wstring> BuildConfigWarnings(const SystemInfo& info) {
    std::vector<std::wstring> warnings;
    if (info.dimms.empty()) return warnings;

    std::set<std::wstring> vendors;
    std::set<uint64_t> sizes;
    std::set<uint32_t> speeds;
    uint32_t minSpeed = UINT32_MAX, maxCapSpeed = 0;

    for (const auto& d : info.dimms) {
        if (!d.manufacturer.empty()) vendors.insert(d.manufacturer);
        sizes.insert(d.sizeMB);
        if (d.speedMTs > 0) {
            speeds.insert(d.speedMTs);
            minSpeed = std::min(minSpeed, d.speedMTs);
        }
        if (d.maxSpeedMTs > maxCapSpeed) maxCapSpeed = d.maxSpeedMTs;
    }

    if (vendors.size() > 1) {
        warnings.push_back(Tr(
            L"Các thanh RAM KHÁC HÃNG nhau: dễ gây treo/màn xanh/không ổn định. Nên dùng cùng hãng, cùng loại.",
            L"RAM modules have DIFFERENT VENDORS: may cause instability/BSOD. Matching vendor and model is recommended."));
    }
    if (sizes.size() > 1) {
        warnings.push_back(Tr(
            L"Các thanh RAM KHÁC DUNG LƯỢNG nhau: có thể không chạy kênh đôi tối ưu.",
            L"RAM modules have DIFFERENT CAPACITIES: dual-channel performance may not be optimal."));
    }
    if (speeds.size() > 1) {
        warnings.push_back(Tr(
            L"Các thanh KHÁC BUS (tốc độ chuẩn khác nhau): hệ thống sẽ chạy theo thanh chậm nhất.",
            L"RAM modules have DIFFERENT SPEEDS: system will run at the slowest module's speed."));
    }
    if (minSpeed != UINT32_MAX && maxCapSpeed > minSpeed + 200) {
        std::wstringstream ss;
        ss << Tr(L"RAM đang chạy ", L"RAM is running at ") << minSpeed
           << Tr(L" MT/s nhưng hỗ trợ tới ", L" MT/s but supports up to ") << maxCapSpeed
           << Tr(L" MT/s: có thể CHƯA BẬT XMP/DOCP trong BIOS (đang chạy chậm hơn khả năng).",
                 L" MT/s: XMP/DOCP may be DISABLED in BIOS (running below rated speed).");
        warnings.push_back(ss.str());
    }
    if (info.dimms.size() == 1 && !info.dimms[0].isSoldered) {
        warnings.push_back(Tr(
            L"Chỉ có 1 thanh RAM: đang chạy SINGLE CHANNEL. Lắp thêm 1 thanh giống hệt để chạy kênh đôi (nhanh hơn đáng kể).",
            L"Only 1 RAM module installed: running in SINGLE CHANNEL. Add an identical module for dual-channel bandwidth."));
    } else if (info.dimms.size() >= 2 && info.channelCount == 1) {
        warnings.push_back(Tr(
            L"Các thanh đang cắm cùng 1 kênh: đang chạy SINGLE CHANNEL. Cắm sang khe khác kênh (thường khe cùng màu) để được kênh đôi.",
            L"Modules are populated on the same channel: running in SINGLE CHANNEL. Move one to the other channel slot for dual-channel."));
    }
    return warnings;
}

static std::wstring GetConfigIniPath() {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    size_t pos = p.find_last_of(L"\\/");
    std::wstring dir = (pos != std::wstring::npos) ? p.substr(0, pos) : L".";
    return dir + L"\\ramtest.ini";
}

void LoadLanguageSetting() {
    wchar_t buf[16]{};
    GetPrivateProfileStringW(L"settings", L"lang", L"vi", buf, 16, GetConfigIniPath().c_str());
    g_lang = (_wcsicmp(buf, L"en") == 0) ? AppLang::En : AppLang::Vi;
}

void SaveLanguageSetting() {
    WritePrivateProfileStringW(L"settings", L"lang",
                               (g_lang == AppLang::En) ? L"en" : L"vi",
                               GetConfigIniPath().c_str());
}

std::wstring EccStatusToString(EccStatus st) {
    switch (st) {
        case EccStatus::EnabledSingleBit:
            return Tr(L"ECC: suy luận từ SMBIOS (totalWidth > dataWidth, chưa xác minh bật thực tế)",
                      L"ECC: inferred from SMBIOS (totalWidth > dataWidth, unverified)");
        case EccStatus::EnabledMultiBit:
            return Tr(L"ECC: suy luận từ SMBIOS (multi-bit, chưa xác minh)",
                      L"ECC: inferred from SMBIOS (multi-bit, unverified)");
        case EccStatus::EnabledCrc:
            return Tr(L"ECC: suy luận từ SMBIOS (CRC, chưa xác minh)",
                      L"ECC: inferred from SMBIOS (CRC, unverified)");
        case EccStatus::SupportedNotEnabled:
            return Tr(L"ECC: thanh có ECC nhưng chưa bật (theo SMBIOS)",
                      L"ECC: supported but disabled (per SMBIOS)");
        case EccStatus::Unknown:
            return Tr(L"ECC: chưa xác minh (SMBIOS không rõ)",
                      L"ECC: unverified (unknown in SMBIOS)");
        case EccStatus::None:
        default:
            return Tr(L"ECC: không (theo SMBIOS)", L"ECC: none (per SMBIOS)");
    }
}

static std::wstring FileTimeToIsoUtc(const FILETIME& ft) {
    SYSTEMTIME st{};
    FileTimeToSystemTime(&ft, &st);
    wchar_t buf[64]{};
    swprintf_s(buf, L"%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
               st.wYear, st.wMonth, st.wDay,
               st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    return buf;
}

static bool ParseIsoUtcToFileTime(const std::wstring& iso, FILETIME& outFt) {
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0, ms = 0;
    if (swscanf_s(iso.c_str(), L"%d-%d-%dT%d:%d:%d.%d", &y, &mo, &d, &h, &mi, &s, &ms) < 6) {
        if (swscanf_s(iso.c_str(), L"%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) < 6) {
            return false;
        }
    }
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(y);
    st.wMonth = static_cast<WORD>(mo);
    st.wDay = static_cast<WORD>(d);
    st.wHour = static_cast<WORD>(h);
    st.wMinute = static_cast<WORD>(mi);
    st.wSecond = static_cast<WORD>(s);
    st.wMilliseconds = static_cast<WORD>(ms);
    return SystemTimeToFileTime(&st, &outFt) != FALSE;
}

std::vector<WheaEccEvent> QueryWheaEccEvents(const FILETIME& startUtc, const FILETIME& endUtc,
                                             const std::vector<DimmInfo>& dimms) {
    std::vector<WheaEccEvent> events;
    std::wstring startIso = FileTimeToIsoUtc(startUtc);
    std::wstring endIso = FileTimeToIsoUtc(endUtc);
    std::wstringstream query;
    query << L"*[System[Provider[@Name='Microsoft-Windows-WHEA-Logger'] and TimeCreated[@SystemTime>='"
          << startIso << L"' and @SystemTime<='" << endIso << L"']]]";

    EVT_HANDLE hResults = EvtQuery(nullptr, L"System", query.str().c_str(),
                                   EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!hResults) return events;

    EVT_HANDLE hEvents[32]{};
    DWORD returned = 0;
    int idx = 1;
    while (EvtNext(hResults, 32, hEvents, 2000, 0, &returned) && returned > 0) {
        for (DWORD i = 0; i < returned; ++i) {
            DWORD bufUsed = 0, propCount = 0;
            EvtRender(nullptr, hEvents[i], EvtRenderEventXml, 0, nullptr, &bufUsed, &propCount);
            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && bufUsed > 0) {
                std::vector<wchar_t> xmlBuf(bufUsed / sizeof(wchar_t) + 1, 0);
                if (EvtRender(nullptr, hEvents[i], EvtRenderEventXml, bufUsed, xmlBuf.data(), &bufUsed, &propCount)) {
                    std::wstring xml(xmlBuf.data());
                    std::wstring tsStr;
                    size_t tp = xml.find(L"SystemTime='");
                    if (tp != std::wstring::npos) {
                        tp += 12;
                        size_t tq = xml.find(L'\'', tp);
                        if (tq != std::wstring::npos) tsStr = xml.substr(tp, tq - tp);
                    } else {
                        tp = xml.find(L"SystemTime=\"");
                        if (tp != std::wstring::npos) {
                            tp += 12;
                            size_t tq = xml.find(L'"', tp);
                            if (tq != std::wstring::npos) tsStr = xml.substr(tp, tq - tp);
                        }
                    }
                    FILETIME evFt{};
                    if (!tsStr.empty() && ParseIsoUtcToFileTime(tsStr, evFt)) {
                        if (CompareFileTime(&evFt, &startUtc) < 0 || CompareFileTime(&evFt, &endUtc) > 0) {
                            EvtClose(hEvents[i]);
                            continue;
                        }
                    }

                    if (xml.find(L"MciStat") != std::wstring::npos || xml.find(L"MciAddr") != std::wstring::npos) {
                        WheaEccEvent ev;
                        ev.index = idx++;
                        ev.timestamp = tsStr;
                        if (xml.find(L"<EventID>18</EventID>") != std::wstring::npos ||
                            xml.find(L"WHEA_UNCORRECTABLE") != std::wstring::npos) {
                            ev.uncorrectable = true;
                        }
                        auto extractHex = [&](const wchar_t* tag, uint64_t& outVal) -> bool {
                            size_t p = xml.find(tag);
                            if (p == std::wstring::npos) return false;
                            p = xml.find(L'>', p);
                            if (p == std::wstring::npos) return false;
                            size_t q = xml.find(L'<', p + 1);
                            if (q == std::wstring::npos) return false;
                            std::wstring v = Trim(xml.substr(p + 1, q - p - 1));
                            if (v.empty()) return false;
                            outVal = wcstoull(v.c_str(), nullptr, 0);
                            return true;
                        };
                        uint64_t evIdVal = 0;
                        if (extractHex(L"<EventID", evIdVal)) {
                            ev.eventId = static_cast<uint32_t>(evIdVal);
                        }
                        ev.hasAddr = extractHex(L"MciAddr", ev.mciAddr);
                        extractHex(L"MciStat", ev.mciStat);
                        if (ev.hasAddr && !dimms.empty()) {
                            for (size_t di = 0; di < dimms.size(); ++di) {
                                if (dimms[di].hasAddressMap &&
                                    ev.mciAddr >= dimms[di].mapStartAddr &&
                                    ev.mciAddr < dimms[di].mapEndAddr) {
                                    ev.dimmIndex = static_cast<int>(di);
                                    break;
                                }
                            }
                        }
                        events.push_back(ev);
                    }
                }
            }
            EvtClose(hEvents[i]);
        }
        if (events.size() >= 100) break;
    }
    EvtClose(hResults);
    return events;
}

} // namespace ramtest
