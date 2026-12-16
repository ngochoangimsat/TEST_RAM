#pragma once
#include "types.h"
#include <vector>
#include <string>

namespace ramtest {

bool IsRunningAsAdmin();
bool RelaunchAsAdmin(const std::wstring& extraArgs = L"");
bool EnablePrivilege(const wchar_t* privName);
bool GrantLockMemoryPrivilegeToCurrentUser(std::wstring& outMsg);

class PhysicalMemoryBuffer {
public:
    PhysicalMemoryBuffer() = default;
    ~PhysicalMemoryBuffer();

    PhysicalMemoryBuffer(const PhysicalMemoryBuffer&) = delete;
    PhysicalMemoryBuffer& operator=(const PhysicalMemoryBuffer&) = delete;

    // Allocates up to requestedMB using AWE if available, otherwise falls back to VirtualAlloc.
    bool Allocate(uint64_t requestedMB, bool tryPhysical, std::wstring& outLog);
    void Free();

    // Retain only pages that had errors (for "Dò mặt lỗi" / "Test lại vùng lỗi")
    // In normal mode, allocates a smaller buffer or tracks error offsets; in AWE mode, keeps full mapping or subset.
    uint8_t* BasePtr() const { return basePtr_; }
    uint64_t ByteSize() const { return byteSize_; }
    bool IsPhysicalMode() const { return isPhysical_; }
    bool IsLocked() const { return isLocked_; }

    // Translate virtual address inside buffer to physical address (if isPhysical_ is true).
    bool VirtualToPhysical(const void* addr, uint64_t& outPhys) const;

private:
    uint8_t* basePtr_ = nullptr;
    uint64_t byteSize_ = 0;
    bool isPhysical_ = false;
    bool isLocked_ = false;
    std::vector<ULONG_PTR> pfns_; // 4KB page frame numbers
};

} // namespace ramtest
