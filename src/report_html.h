#pragma once
#include "types.h"
#include <string>

namespace ramtest {

// Generates a timestamped HTML report in the given directory (or exe directory if empty).
// Returns the full path written, or empty string on failure.
std::wstring SaveHtmlReport(const TestReport& report, const std::wstring& outDir = L"");

} // namespace ramtest
