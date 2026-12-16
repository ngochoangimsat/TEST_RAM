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

std::wstring ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) {
        len = MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
        if (len <= 0) return L"";
        std::wstring w(len, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.c_str(), static_cast<int>(s.size()), w.data(), len);
        return w;
    }
    std::wstring w(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), len);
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

inline uint16_t ReadLe16(const uint8_t* p, size_t len, size_t off, uint16_t defVal = 0) {
    if (off + 2 > len) return defVal;
    uint16_t v = 0;
    std::memcpy(&v, p + off, 2);
    return v;
}

inline uint32_t ReadLe32(const uint8_t* p, size_t len, size_t off, uint32_t defVal = 0) {
    if (off + 4 > len) return defVal;
    uint32_t v = 0;
    std::memcpy(&v, p + off, 4);
    return v;
}

inline uint64_t ReadLe64(const uint8_t* p, size_t len, size_t off, uint64_t defVal = 0) {
    if (off + 8 > len) return defVal;
    uint64_t v = 0;
    std::memcpy(&v, p + off, 8);
    return v;
}

std::string GetSmbiosString(const uint8_t* structPtr, size_t structLen, const uint8_t* endPtr, uint8_t idx) {
    if (idx == 0 || structPtr + structLen >= endPtr) return "";
    const uint8_t* p = structPtr + structLen;
    uint8_t cur = 1;
    while (p < endPtr && *p != 0) {
        const uint8_t* sStart = p;
        while (p < endPtr && *p != 0) {
            ++p;
        }
        if (p >= endPtr) return ""; // Unterminated string
        if (cur == idx) {
            return std::string(reinterpret_cast<const char*>(sStart), static_cast<size_t>(p - sStart));
        }
        ++p; // Skip '\0'
        ++cur;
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
        uint16_t handle = ReadLe16(p, 4, 2);
        if (len < 4 || p + len > end) break;

        if (type == 127) break; // End of table

        if (type == 2 && len >= 8) { // Baseboard
            boardVendor = Trim(ToWide(GetSmbiosString(p, len, end, p[4])));
            boardProduct = Trim(ToWide(GetSmbiosString(p, len, end, p[5])));
        } else if (type == 3 && len >= 6) { // Chassis
            chassisType = p[5] & 0x7F;
        } else if (type == 17 && len >= 27) { // Memory Device
            uint16_t totalWidth = ReadLe16(p, len, 8, 64);
            uint16_t dataWidth = ReadLe16(p, len, 10, 64);
            uint16_t sizeField = ReadLe16(p, len, 12, 0);
            uint8_t formFactor = p[14];
            uint8_t memTypeCode = p[18];
            uint16_t speed = ReadLe16(p, len, 21, 0);

            uint64_t sizeMB = 0;
            if (sizeField == 0x7FFF && len >= 32) {
                sizeMB = ReadLe32(p, len, 28) & 0x7FFFFFFFUL;
            } else if (sizeField != 0 && sizeField != 0xFFFF) {
                if (sizeField & 0x8000) {
                    sizeMB = (sizeField & 0x7FFF) / 1024;
                } else {
                    sizeMB = sizeField;
                }
            }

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
                uint16_t cfgSpeed = ReadLe16(p, len, 32, 0);
                d.speedMTs = (cfgSpeed != 0 && cfgSpeed != 0xFFFF) ? cfgSpeed : speed;
                if (len >= 84) {
                    uint32_t extSpeed = ReadLe32(p, len, 80, 0);
                    if (extSpeed > 0) d.maxSpeedMTs = extSpeed;
                    uint32_t extCfg = ReadLe32(p, len, 84, 0);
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
            uint32_t startKB = ReadLe32(p, len, 4);
            uint32_t endKB = ReadLe32(p, len, 8);
            uint16_t devHandle = ReadLe16(p, len, 12);
            uint8_t partWidth = p[15];
            uint64_t sAddr = static_cast<uint64_t>(startKB) * 1024ULL;
            uint64_t eAddr = (static_cast<uint64_t>(endKB) + 1ULL) * 1024ULL;
            if (startKB == 0xFFFFFFFF && len >= 35) {
                sAddr = ReadLe64(p, len, 19);
                eAddr = ReadLe64(p, len, 27) + 1ULL;
            }
            type20s.push_back({devHandle, sAddr, eAddr, partWidth});
        }

        // Advance past string-set safely
        const uint8_t* next = p + len;
        while (next + 1 < end && (next[0] != 0 || next[1] != 0)) {
            next++;
        }
        if (next + 1 >= end) break;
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

static bool ExtractNamedOrTagHex(const std::wstring& xml, const wchar_t* name, uint64_t& outVal) {
    // Prefer <Data Name='MciAddr'>...</Data> or <Data Name="MciAddr">...</Data>
    std::wstring attr1 = std::wstring(L"Name='") + name + L"'";
    std::wstring attr2 = std::wstring(L"Name=\"") + name + L"\"";
    size_t p = xml.find(attr1);
    if (p == std::wstring::npos) p = xml.find(attr2);
    if (p == std::wstring::npos) {
        std::wstring tag = std::wstring(L"<") + name;
        p = xml.find(tag);
        if (p == std::wstring::npos) return false;
    }
    p = xml.find(L'>', p);
    if (p == std::wstring::npos) return false;
    size_t q = xml.find(L'<', p + 1);
    if (q == std::wstring::npos) return false;
    std::wstring v = Trim(xml.substr(p + 1, q - p - 1));
    if (v.empty()) return false;
    wchar_t* endPtr = nullptr;
    outVal = wcstoull(v.c_str(), &endPtr, 0);
    return endPtr != v.c_str();
}

static bool ReadEvtU64Variant(const EVT_VARIANT& v, uint64_t& outVal) {
    switch (v.Type) {
        case EvtVarTypeUInt16:   outVal = v.UInt16Val; return true;
        case EvtVarTypeUInt32:   outVal = v.UInt32Val; return true;
        case EvtVarTypeUInt64:   outVal = v.UInt64Val; return true;
        case EvtVarTypeHexInt32: outVal = v.UInt32Val; return true;
        case EvtVarTypeHexInt64: outVal = v.UInt64Val; return true;
        case EvtVarTypeString:
            if (v.StringVal && *v.StringVal) {
                wchar_t* endPtr = nullptr;
                outVal = wcstoull(v.StringVal, &endPtr, 0);
                return endPtr != v.StringVal;
            }
            return false;
        default:
            return false;
    }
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

    LPCWSTR valuePaths[] = {
        L"Event/System/EventID",
        L"Event/System/TimeCreated/@SystemTime",
        L"Event/EventData/Data[@Name='MciStat']",
        L"Event/EventData/Data[@Name='MciAddr']"
    };
    EVT_HANDLE hCtx = EvtCreateRenderContext(4, valuePaths, EvtRenderContextValues);

    EVT_HANDLE hEvents[32]{};
    DWORD returned = 0;
    int idx = 1;
    while (EvtNext(hResults, 32, hEvents, 2000, 0, &returned) && returned > 0) {
        for (DWORD i = 0; i < returned; ++i) {
            EVT_HANDLE hEv = hEvents[i];
            uint32_t eventId = 0;
            FILETIME evFt{};
            bool hasFt = false;
            std::wstring tsStr;
            uint64_t mciStat = 0, mciAddr = 0;
            bool hasStat = false, hasAddr = false;

            if (hCtx) {
                DWORD valBufSize = 0, valPropCount = 0;
                EvtRender(hCtx, hEv, EvtRenderEventValues, 0, nullptr, &valBufSize, &valPropCount);
                if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && valBufSize > 0) {
                    std::vector<uint8_t> valBuf(valBufSize, 0);
                    if (EvtRender(hCtx, hEv, EvtRenderEventValues, valBufSize, valBuf.data(), &valBufSize, &valPropCount)) {
                        auto* vals = reinterpret_cast<PEVT_VARIANT>(valBuf.data());
                        uint64_t tmpId = 0;
                        if (valPropCount >= 1 && ReadEvtU64Variant(vals[0], tmpId)) {
                            eventId = static_cast<uint32_t>(tmpId);
                        }
                        if (valPropCount >= 2 && vals[1].Type == EvtVarTypeFileTime) {
                            ULARGE_INTEGER uli{};
                            uli.QuadPart = vals[1].FileTimeVal;
                            evFt.dwLowDateTime = uli.LowPart;
                            evFt.dwHighDateTime = uli.HighPart;
                            hasFt = true;
                            tsStr = FileTimeToIsoUtc(evFt);
                        }
                        if (valPropCount >= 3) hasStat = ReadEvtU64Variant(vals[2], mciStat);
                        if (valPropCount >= 4) hasAddr = ReadEvtU64Variant(vals[3], mciAddr);
                    }
                }
            }

            if (hasFt && (CompareFileTime(&evFt, &startUtc) < 0 || CompareFileTime(&evFt, &endUtc) > 0)) {
                EvtClose(hEv);
                continue;
            }

            // Fallback to EventXml only if MciStat/MciAddr were in UserData rather than EventData
            bool uncorrectable = (eventId == 18);
            if (!hasStat && !hasAddr) {
                DWORD bufUsed = 0, propCount = 0;
                EvtRender(nullptr, hEv, EvtRenderEventXml, 0, nullptr, &bufUsed, &propCount);
                if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && bufUsed > 0) {
                    std::vector<wchar_t> xmlBuf(bufUsed / sizeof(wchar_t) + 1, 0);
                    if (EvtRender(nullptr, hEv, EvtRenderEventXml, bufUsed, xmlBuf.data(), &bufUsed, &propCount)) {
                        std::wstring xml(xmlBuf.data());
                        hasStat = ExtractNamedOrTagHex(xml, L"MciStat", mciStat);
                        hasAddr = ExtractNamedOrTagHex(xml, L"MciAddr", mciAddr);
                        if (xml.find(L"WHEA_UNCORRECTABLE") != std::wstring::npos) {
                            uncorrectable = true;
                        }
                    }
                }
            }

            if (hasStat || hasAddr) {
                WheaEccEvent ev;
                ev.index = idx++;
                ev.eventId = eventId;
                ev.timestamp = tsStr;
                ev.uncorrectable = uncorrectable;
                ev.hasAddr = hasAddr;
                ev.mciAddr = mciAddr;
                ev.mciStat = mciStat;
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
            EvtClose(hEv);
        }
        if (events.size() >= 100) break;
    }
    if (hCtx) EvtClose(hCtx);
    EvtClose(hResults);
    return events;
}

} // namespace ramtest
