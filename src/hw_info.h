#pragma once
#include "types.h"
#include <vector>

namespace ramtest {

SystemInfo CollectSystemInfo();
bool ParseSmbiosBuffer(const uint8_t* data, size_t size, SystemInfo& info);
std::vector<std::wstring> BuildConfigWarnings(const SystemInfo& info);
std::wstring EccStatusToString(EccStatus st);
std::vector<WheaEccEvent> QueryWheaEccEvents(const FILETIME& startUtc, const FILETIME& endUtc,
                                             const std::vector<DimmInfo>& dimms);

void LoadLanguageSetting();
void SaveLanguageSetting();

} // namespace ramtest
