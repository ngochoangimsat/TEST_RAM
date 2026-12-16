#include "privilege_awe.h"
#include <ntsecapi.h>
#include <shellapi.h>
#include <sstream>
#include <iomanip>
#include <limits>

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

namespace ramtest {

bool IsRunningAsAdmin() {
    BOOL isAdmin = FALSE;
    PSID adminGroup = nullptr;
    SID_IDENTIFIER_AUTHORITY ntAuth = SECURITY_NT_AUTHORITY;
    if (AllocateAndInitializeSid(&ntAuth, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &adminGroup)) {
        CheckTokenMembership(nullptr, adminGroup, &isAdmin);
        FreeSid(adminGroup);
    }
    return isAdmin != FALSE;
}

bool RelaunchAsAdmin(const std::wstring& extraArgs) {
    wchar_t exePath[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, exePath, MAX_PATH)) return false;
    HINSTANCE res = ShellExecuteW(nullptr, L"runas", exePath,
                                  extraArgs.empty() ? nullptr : extraArgs.c_str(),
                                  nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

bool EnablePrivilege(const wchar_t* privName) {
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken)) {
        return false;
    }
    LUID luid{};
    if (!LookupPrivilegeValueW(nullptr, privName, &luid)) {
        CloseHandle(hToken);
        return false;
    }
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    SetLastError(ERROR_SUCCESS);
    BOOL ok = AdjustTokenPrivileges(hToken, FALSE, &tp, sizeof(tp), nullptr, nullptr);
    DWORD err = GetLastError();
    CloseHandle(hToken);
    return ok && err == ERROR_SUCCESS;
}

bool GrantLockMemoryPrivilegeToCurrentUser(std::wstring& outMsg) {
    if (!IsRunningAsAdmin()) {
        outMsg = Tr(L"Cần chạy với quyền Administrator để cấp quyền khóa trang.",
                    L"Administrator privileges are required to grant Lock Pages.");
        return false;
    }
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        outMsg = Tr(L"Không mở được token tiến trình.", L"Failed to open process token.");
        return false;
    }
    DWORD len = 0;
    GetTokenInformation(hToken, TokenUser, nullptr, 0, &len);
    std::vector<uint8_t> buf(len);
    if (!GetTokenInformation(hToken, TokenUser, buf.data(), len, &len)) {
        CloseHandle(hToken);
        outMsg = Tr(L"Không đọc được SID người dùng.", L"Failed to read user SID.");
        return false;
    }
    CloseHandle(hToken);
    PSID userSid = reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid;

    LSA_OBJECT_ATTRIBUTES attrs{};
    LSA_HANDLE policy = nullptr;
    NTSTATUS st = LsaOpenPolicy(nullptr, &attrs, POLICY_LOOKUP_NAMES | POLICY_CREATE_ACCOUNT, &policy);
    if (st != 0) {
        std::wstringstream ss;
        ss << L"LsaOpenPolicy lỗi 0x" << std::hex << std::uppercase << st;
        outMsg = ss.str();
        return false;
    }

    LSA_UNICODE_STRING privStr{};
    const wchar_t* priv = L"SeLockMemoryPrivilege";
    privStr.Buffer = const_cast<wchar_t*>(priv);
    privStr.Length = static_cast<USHORT>(wcslen(priv) * sizeof(wchar_t));
    privStr.MaximumLength = privStr.Length + sizeof(wchar_t);

    st = LsaAddAccountRights(policy, userSid, &privStr, 1);
    LsaClose(policy);
    if (st != 0) {
        std::wstringstream ss;
        ss << L"LsaAddAccountRights lỗi 0x" << std::hex << std::uppercase << st;
        outMsg = ss.str();
        return false;
    }

    outMsg = Tr(
        L"Đã cấp quyền \"Lock pages in memory\" cho tài khoản này.\n"
        L"Hãy ĐĂNG XUẤT rồi đăng nhập lại Windows (hoặc khởi động lại), sau đó mở lại phần mềm bằng quyền Administrator.",
        L"Granted \"Lock pages in memory\" to this account.\n"
        L"Please SIGN OUT and sign back in (or reboot), then relaunch as Administrator.");
    return true;
}

PhysicalMemoryBuffer::~PhysicalMemoryBuffer() {
    Free();
}

bool PhysicalMemoryBuffer::Allocate(uint64_t requestedMB, bool tryPhysical, std::wstring& outLog) {
    Free();
    const uint64_t mbBytes = 1024ULL * 1024ULL;
    const uint64_t pageSize = 4096ULL;
    if (requestedMB == 0) {
        outLog = Tr(L"LỖI: dung lượng yêu cầu bằng 0 MB.", L"ERROR: requested size is 0 MB.");
        return false;
    }
    if (requestedMB > (std::numeric_limits<size_t>::max)() / mbBytes) {
        outLog = Tr(L"LỖI: dung lượng yêu cầu vượt quá giới hạn con trỏ/bộ nhớ tiến trình.",
                    L"ERROR: requested size exceeds process address space.");
        return false;
    }

    std::wstring capNote;
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        uint64_t maxSafeMB = (ms.ullTotalPhys / mbBytes) * 95 / 100;
        if (maxSafeMB < 64) maxSafeMB = ms.ullTotalPhys / mbBytes;
        if (requestedMB > ms.ullTotalPhys / mbBytes) {
            std::wstringstream ss;
            ss << Tr(L"LỖI: dung lượng yêu cầu (", L"ERROR: requested size (") << requestedMB
               << Tr(L" MB) vượt quá tổng RAM vật lý (", L" MB) exceeds total physical RAM (")
               << (ms.ullTotalPhys / mbBytes) << L" MB).";
            outLog = ss.str();
            return false;
        }
        if (requestedMB > maxSafeMB && maxSafeMB >= 64) {
            std::wstringstream ns;
            ns << Tr(L"Lưu ý: giảm dung lượng từ ", L"Note: capped requested size from ")
               << requestedMB << L" MB "
               << Tr(L"xuống ", L"to ") << maxSafeMB
               << Tr(L" MB (95% RAM vật lý). ", L" MB (95% physical RAM). ");
            capNote = ns.str();
            requestedMB = maxSafeMB;
        }
    }

    uint64_t totalPages64 = (requestedMB * mbBytes) / pageSize;
    if (totalPages64 > (std::numeric_limits<ULONG_PTR>::max)()) {
        outLog = Tr(L"LỖI: số trang nhớ vượt quá giới hạn ULONG_PTR.",
                    L"ERROR: page count exceeds ULONG_PTR limit.");
        return false;
    }
    ULONG_PTR totalPages = static_cast<ULONG_PTR>(totalPages64);

    if (tryPhysical) {
        if (EnablePrivilege(SE_LOCK_MEMORY_NAME)) {
            pfns_.resize(totalPages, 0);
            ULONG_PTR allocated = 0;
            const ULONG_PTR chunkMax = 65536; // 256 MB per call
            while (allocated < totalPages) {
                ULONG_PTR want = std::min<ULONG_PTR>(chunkMax, totalPages - allocated);
                ULONG_PTR got = want;
                if (!AllocateUserPhysicalPages(GetCurrentProcess(), &got, pfns_.data() + allocated)) {
                    break;
                }
                if (got == 0) break;
                allocated += got;
                if (got < want) break;
            }

            if (allocated > 0) {
                pfns_.resize(allocated);
                uint64_t bytes = static_cast<uint64_t>(allocated) * pageSize;
                void* va = VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_PHYSICAL, PAGE_READWRITE);
                if (va) {
                    bool mapOk = true;
                    ULONG_PTR mapped = 0;
                    while (mapped < allocated) {
                        ULONG_PTR count = std::min<ULONG_PTR>(chunkMax, allocated - mapped);
                        if (!MapUserPhysicalPages(static_cast<uint8_t*>(va) + mapped * pageSize,
                                                  count, pfns_.data() + mapped)) {
                            mapOk = false;
                            break;
                        }
                        mapped += count;
                    }
                    if (mapOk) {
                        basePtr_ = static_cast<uint8_t*>(va);
                        byteSize_ = bytes;
                        isPhysical_ = true;
                        isLocked_ = true;
                        std::wstringstream ss;
                        ss << Tr(L"Đã khóa ", L"Locked ") << (bytes / (1024ULL * 1024ULL))
                           << Tr(L" MB RAM vật lý (chế độ ĐỊA CHỈ VẬT LÝ).",
                                 L" MB physical RAM (PHYSICAL ADDRESS mode).");
                        outLog = capNote + ss.str();
                        return true;
                    }
                    VirtualFree(va, 0, MEM_RELEASE);
                }
                ULONG_PTR toFree = allocated;
                FreeUserPhysicalPages(GetCurrentProcess(), &toFree, pfns_.data());
                pfns_.clear();
            }
        }
    }

    // Fallback: standard VirtualAlloc (+ optional VirtualLock)
    uint64_t targetMB = requestedMB;
    while (targetMB >= 64) {
        uint64_t bytes = targetMB * 1024ULL * 1024ULL;
        void* va = VirtualAlloc(nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (va) {
            basePtr_ = static_cast<uint8_t*>(va);
            byteSize_ = bytes;
            isPhysical_ = false;
            isLocked_ = VirtualLock(basePtr_, byteSize_) != FALSE;
            std::wstringstream ss;
            ss << Tr(L"Đã cấp phát ", L"Allocated ") << targetMB
               << Tr(L" MB (chế độ thường", L" MB (standard mode")
               << (isLocked_ ? Tr(L", đã khóa trang", L", pages locked")
                             : Tr(L", KHÔNG khóa được trang", L", pages NOT locked"))
               << L").";
            outLog = capNote + ss.str();
            return true;
        }
        targetMB = (targetMB * 3) / 4;
    }

    outLog = Tr(L"LỖI: không cấp phát được bộ nhớ để kiểm tra.",
                L"ERROR: failed to allocate memory for testing.");
    return false;
}

void PhysicalMemoryBuffer::Free() {
    if (!basePtr_) return;
    if (isPhysical_) {
        const uint64_t pageSize = 4096;
        ULONG_PTR totalPages = static_cast<ULONG_PTR>(byteSize_ / pageSize);
        const ULONG_PTR chunkMax = 65536;
        ULONG_PTR unmapped = 0;
        while (unmapped < totalPages) {
            ULONG_PTR count = std::min<ULONG_PTR>(chunkMax, totalPages - unmapped);
            MapUserPhysicalPages(basePtr_ + unmapped * pageSize, count, nullptr);
            unmapped += count;
        }
        VirtualFree(basePtr_, 0, MEM_RELEASE);
        if (!pfns_.empty()) {
            ULONG_PTR toFree = pfns_.size();
            FreeUserPhysicalPages(GetCurrentProcess(), &toFree, pfns_.data());
            pfns_.clear();
        }
    } else {
        if (isLocked_) {
            VirtualUnlock(basePtr_, byteSize_);
        }
        VirtualFree(basePtr_, 0, MEM_RELEASE);
    }
    basePtr_ = nullptr;
    byteSize_ = 0;
    isPhysical_ = false;
    isLocked_ = false;
}

bool PhysicalMemoryBuffer::VirtualToPhysical(const void* addr, uint64_t& outPhys) const {
    if (!isPhysical_ || !basePtr_ || pfns_.empty()) return false;
    uintptr_t uaddr = reinterpret_cast<uintptr_t>(addr);
    uintptr_t ubase = reinterpret_cast<uintptr_t>(basePtr_);
    if (uaddr < ubase || uaddr >= ubase + byteSize_) return false;
    uint64_t offset = static_cast<uint64_t>(uaddr - ubase);
    size_t pageIdx = static_cast<size_t>(offset >> 12);
    if (pageIdx >= pfns_.size()) return false;
    outPhys = (static_cast<uint64_t>(pfns_[pageIdx]) << 12) | (offset & 0xFFFULL);
    return true;
}

} // namespace ramtest
