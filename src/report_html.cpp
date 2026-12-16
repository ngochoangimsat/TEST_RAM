#include "report_html.h"
#include "hw_info.h"
#include <fstream>
#include <sstream>
#include <iomanip>

namespace ramtest {

namespace {

std::string ToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return "";
    std::string s(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), len, nullptr, nullptr);
    return s;
}

std::wstring HtmlEscape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        switch (c) {
            case L'&': out += L"&amp;"; break;
            case L'<': out += L"&lt;"; break;
            case L'>': out += L"&gt;"; break;
            case L'"': out += L"&quot;"; break;
            default: out += c; break;
        }
    }
    return out;
}

std::wstring Hex64(uint64_t v) {
    std::wstringstream ss;
    ss << L"0x" << std::hex << std::uppercase << std::setw(16) << std::setfill(L'0') << v;
    return ss.str();
}

std::wstring ChipWidthToString(ChipWidthMode m) {
    switch (m) {
        case ChipWidthMode::X4:  return L"x4 (16 chip/rank)";
        case ChipWidthMode::X8:  return L"x8 (8 chip/rank)";
        case ChipWidthMode::X16: return L"x16 (4 chip/rank)";
        case ChipWidthMode::Auto:
        default:                 return L"Tự động (x8 / 16 nếu hàn)";
    }
}

std::wstring RankModeToString(RankMode m) {
    switch (m) {
        case RankMode::Rank1: return L"1 Rank";
        case RankMode::Rank2: return L"2 Rank";
        case RankMode::Auto:
        default:              return L"Tự động (SMBIOS)";
    }
}

std::wstring MappingConfidenceText(const TestReport& r) {
    if (!r.usedPhysicalMode) {
        return L"Thấp (chế độ VirtualAlloc, không có địa chỉ vật lý)";
    }
    if (r.sysInfo.dimms.size() <= 1) {
        return L"Khả năng cao (1 thanh RAM, địa chỉ vật lý AWE; vẫn phụ thuộc mapping controller)";
    }
    if (r.sysInfo.isInterleaved) {
        return L"Thấp (nhiều thanh chạy xen kẽ kênh / thiếu SMBIOS Type 20 đầy đủ)";
    }
    return L"Trung bình (suy luận từ SMBIOS Type 20, controller thực tế vẫn có thể interleave)";
}

std::wstring BuildUniqueReportPath(const std::wstring& dir, const SYSTEMTIME& st) {
    wchar_t base[128]{};
    swprintf_s(base, L"\\BaoCao_RAM_%04d%02d%02d_%02d%02d%02d_%03d",
               st.wYear, st.wMonth, st.wDay,
               st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    std::wstring candidate = dir + base + L".html";
    if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return candidate;
    }
    for (int seq = 1; seq <= 999; ++seq) {
        std::wstring alt = dir + base + L"_" + std::to_wstring(seq) + L".html";
        if (GetFileAttributesW(alt.c_str()) == INVALID_FILE_ATTRIBUTES) {
            return alt;
        }
    }
    return candidate;
}

} // namespace

std::wstring SaveHtmlReport(const TestReport& r, const std::wstring& outDir) {
    std::wstring dir = outDir;
    if (dir.empty()) {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring p(exe);
        size_t pos = p.find_last_of(L"\\/");
        dir = (pos != std::wstring::npos) ? p.substr(0, pos) : L".";
    }

    std::wstring fullPath = BuildUniqueReportPath(dir, r.startTime);

    std::wstringstream html;
    html << L"<!doctype html><html lang=vi><head><meta charset=utf-8>"
         << L"<title>Báo cáo kiểm tra RAM</title>"
         << L"<style>body{font-family:Segoe UI,Arial;margin:24px;color:#1d2330;background:#f6f7f9}"
         << L"h1{margin:0 0 4px}table{border-collapse:collapse;margin:8px 0 18px;background:#fff}"
         << L"td,th{border:1px solid #d5d9e0;padding:4px 8px;font-size:13px;text-align:left}"
         << L"th{background:#eef1f5}.ok{color:#18794e;font-weight:600}"
         << L".bad{color:#c62828;font-weight:600}"
         << L".box{background:#fff;border:1px solid #d5d9e0;padding:12px 16px;margin:10px 0;white-space:pre-wrap;font-size:14px}"
         << L"code{font-family:Consolas}</style></head><body>";

    html << L"<h1>Báo cáo kiểm tra RAM — RamTest Open</h1>"
         << L"<div style='color:#667'>Bản mã nguồn mở chạy offline</div>";

    wchar_t timeBuf[64]{};
    swprintf_s(timeBuf, L"%02d/%02d/%04d %02d:%02d",
               r.startTime.wDay, r.startTime.wMonth, r.startTime.wYear,
               r.startTime.wHour, r.startTime.wMinute);
    html << L"<div>Thời gian: " << timeBuf << L" | Máy: " << HtmlEscape(r.sysInfo.computerName) << L"</div>";

    const wchar_t* simdStr = r.sysInfo.hasAvx2 ? L"AVX2" : (r.sysInfo.hasSse2 ? L"SSE2" : L"Scalar");
    const wchar_t* allocStr = r.usedPhysicalMode
                                  ? L"AWE / Địa chỉ vật lý (Lock Pages)"
                                  : L"VirtualAlloc (bộ nhớ ảo thông thường)";

    html << L"<h2>Hệ thống &amp; Cấu hình</h2><table>"
         << L"<tr><th>Trạng thái chạy</th><td class="
         << ((r.status == TestRunStatus::Success) ? L"ok" : L"bad") << L">"
         << HtmlEscape(TestRunStatusToString(r.status)) << L"</td></tr>"
         << L"<tr><th>CPU</th><td>" << HtmlEscape(r.sysInfo.cpuName) << L"</td></tr>"
         << L"<tr><th>Mainboard</th><td>" << HtmlEscape(r.sysInfo.mainboard) << L"</td></tr>"
         << L"<tr><th>Tổng RAM</th><td>" << std::fixed << std::setprecision(1) << r.sysInfo.totalRamGB << L" GB</td></tr>"
         << L"<tr><th>Trạng thái cấp phát</th><td>" << allocStr << L"</td></tr>"
         << L"<tr><th>Đã kiểm tra / Yêu cầu</th><td>" << r.testedMB << L" MB / " << r.config.testMB << L" MB</td></tr>"
         << L"<tr><th>Tập lệnh SIMD</th><td>" << simdStr << L"</td></tr>"
         << L"<tr><th>Số lượt / Luồng thực tế</th><td>" << r.passesCompleted << L" / " << r.actualThreads
         << L" (cấu hình: " << (r.config.threads == 0 ? L"tự động" : std::to_wstring(r.config.threads)) << L")</td></tr>"
         << L"<tr><th>Chế độ chạy</th><td>Turbo: " << (r.config.turboMode ? L"Bật" : L"Tắt")
         << L" | Stress: " << (r.config.stressMode ? L"Bật" : L"Tắt")
         << L" | Bit-fade: " << (r.config.bitFade ? (std::to_wstring(r.config.bitFadeWaitSec) + L"s") : L"Tắt")
         << L" | Chip: " << ChipWidthToString(r.config.chipWidth)
         << L" | Rank: " << RankModeToString(r.config.rankMode) << L"</td></tr>"
         << L"<tr><th>Thời gian chạy</th><td>" << std::fixed << std::setprecision(2) << r.totalElapsedSec << L" s</td></tr>"
         << L"<tr><th>Loại máy</th><td>" << (r.sysInfo.isLaptop ? L"Laptop" : L"Máy bàn") << L"</td></tr>"
         << L"<tr><th>ECC</th><td>" << HtmlEscape(EccStatusToString(r.sysInfo.eccStatus)) << L"</td></tr>"
         << L"<tr><th>Độ tin cậy định vị DIMM/chip</th><td>" << HtmlEscape(MappingConfidenceText(r)) << L"</td></tr>"
         << L"</table>";

    html << L"<h2>Thanh RAM (SMBIOS)</h2><table>"
         << L"<tr><th>Khe</th><th>Bank</th><th>Dung lượng</th><th>Loại</th><th>Tốc độ</th><th>Hãng</th><th>Mã linh kiện</th><th>Rank</th></tr>";
    for (const auto& d : r.sysInfo.dimms) {
        html << L"<tr><td>" << HtmlEscape(d.locator) << L"</td>"
             << L"<td>" << HtmlEscape(d.bankLocator) << L"</td>"
             << L"<td>" << d.sizeMB << L" MB</td>"
             << L"<td>" << HtmlEscape(d.memType) << (d.isSoldered ? L" (hàn)" : L"") << L"</td>"
             << L"<td>" << d.speedMTs << L" MT/s</td>"
             << L"<td>" << HtmlEscape(d.manufacturer) << L"</td>"
             << L"<td>" << HtmlEscape(d.partNumber) << L"</td>"
             << L"<td>" << static_cast<int>(d.ranks) << L"</td></tr>";
    }
    html << L"</table>";

    html << L"<h2>Kết quả từng bài test</h2><table>"
         << L"<tr><th>#</th><th>Bài test</th><th>Thời gian (s)</th><th>Kết quả</th></tr>";
    for (const auto& t : r.testResults) {
        if (!t.ran) continue;
        html << L"<tr><td>" << t.testId << L"</td><td>" << HtmlEscape(t.name) << L"</td>"
             << L"<td>" << std::fixed << std::setprecision(2) << t.elapsedSec << L"</td>"
             << L"<td class=" << (t.errors == 0 ? L"ok" : L"bad") << L">"
             << (t.errors == 0 ? L"ĐẠT" : (std::to_wstring(t.errors) + L" LỖI"))
             << L"</td></tr>";
    }
    html << L"</table>";

    html << L"<h2>Kết luận</h2><div class=box>" << HtmlEscape(r.conclusionText) << L"</div>";

    if (r.totalErrors > 0) {
        uint64_t uniquePages = r.totalUniqueErrorPages > 0 ? r.totalUniqueErrorPages : r.errorPageVA.size();
        html << L"<h2>Tổng hợp lỗi (toàn bộ " << r.totalErrors << L" lỗi)</h2>"
             << L"<div>Tổng số trang nhớ 4KB bị lỗi: <b>" << uniquePages << L"</b>"
             << L" (đã lưu " << r.errorPageVA.size() << L" trang để test lại).</div>";

        if (!r.chipFaults.empty()) {
            html << L"<h3>Tổng lỗi theo Chip</h3><table>"
                 << L"<tr><th>DIMM</th><th>Chip</th><th>Số lỗi</th><th>Độ tin cậy</th></tr>";
            for (const auto& cf : r.chipFaults) {
                std::wstring dimmLbl = (cf.dimmIndex >= 0) ? (L"Thanh " + std::to_wstring(cf.dimmIndex + 1)) : L"Thanh ? (Interleaved)";
                html << L"<tr><td>" << HtmlEscape(dimmLbl) << L"</td>"
                     << L"<td>" << HtmlEscape(cf.label) << L"</td>"
                     << L"<td class=bad>" << cf.errorCount << L"</td>"
                     << L"<td>" << (cf.certain ? L"Khả năng cao (suy luận)" : L"Nghi ngờ") << L"</td></tr>";
            }
            html << L"</table>";
        }

        if (!r.dimmErrorCounts.empty()) {
            html << L"<h3>Tổng lỗi theo DIMM</h3><table>"
                 << L"<tr><th>DIMM</th><th>Khe (Locator)</th><th>Số lỗi</th></tr>";
            for (const auto& [dIdx, cnt] : r.dimmErrorCounts) {
                std::wstring dName = (dIdx >= 0) ? (L"Thanh " + std::to_wstring(dIdx + 1)) : L"Không xác định / Interleaved";
                std::wstring loc = (dIdx >= 0 && dIdx < static_cast<int>(r.sysInfo.dimms.size()))
                                       ? r.sysInfo.dimms[dIdx].locator : L"-";
                html << L"<tr><td>" << HtmlEscape(dName) << L"</td><td>" << HtmlEscape(loc)
                     << L"</td><td class=bad>" << cnt << L"</td></tr>";
            }
            html << L"</table>";
        }

        bool hasBitErr = false;
        for (uint64_t c : r.bitErrorCounts) { if (c > 0) { hasBitErr = true; break; } }
        if (hasBitErr) {
            html << L"<h3>Tổng lỗi theo Bit dữ liệu (DQ0–DQ63)</h3><table>"
                 << L"<tr><th>Bit</th><th>Số lỗi</th></tr>";
            for (int b = 0; b < 64; ++b) {
                if (r.bitErrorCounts[b] > 0) {
                    html << L"<tr><td>Bit " << b << L"</td><td class=bad>" << r.bitErrorCounts[b] << L"</td></tr>";
                }
            }
            html << L"</table>";
        }
    }

    html << L"<h2>Sự kiện phần cứng WHEA (ECC)</h2>";
    if (r.wheaEvents.empty()) {
        html << L"<div class=box>Không ghi nhận sự kiện WHEA liên quan đến bộ nhớ trong khoảng thời gian chạy test.</div>";
    } else {
        html << L"<table><tr><th>#</th><th>Thời gian (UTC)</th><th>EventID</th><th>Mức độ</th><th>MciStat</th><th>MciAddr</th><th>DIMM</th></tr>";
        for (const auto& ev : r.wheaEvents) {
            html << L"<tr><td>" << ev.index << L"</td>"
                 << L"<td>" << HtmlEscape(ev.timestamp) << L"</td>"
                 << L"<td>" << ev.eventId << L"</td>"
                 << L"<td class=bad>" << (ev.uncorrectable ? L"Uncorrectable" : L"Corrected") << L"</td>"
                 << L"<td><code>" << Hex64(ev.mciStat) << L"</code></td>"
                 << L"<td><code>" << (ev.hasAddr ? Hex64(ev.mciAddr) : L"-") << L"</code></td>"
                 << L"<td>" << (ev.dimmIndex >= 0 ? (L"Thanh " + std::to_wstring(ev.dimmIndex + 1)) : L"-") << L"</td></tr>";
        }
        html << L"</table>";
    }

    if (!r.errors.empty()) {
        uint64_t omitted = (r.truncatedErrors > 0)
                               ? r.truncatedErrors
                               : ((r.totalErrors > r.errors.size()) ? (r.totalErrors - r.errors.size()) : 0);
        html << L"<h2>Chi tiết lỗi (tối đa 500 dòng đầu)</h2>";
        if (omitted > 0) {
            html << L"<div class=box><b>Lưu ý:</b> Đã hiển thị " << r.errors.size()
                 << L" dòng đầu; <b>đã bỏ qua " << omitted
                 << L" lỗi chi tiết</b> (tổng cộng " << r.totalErrors
                 << L" lỗi). Thống kê theo chip, DIMM, trang và bit ở trên được tổng hợp đầy đủ từ toàn bộ lỗi.</div>";
        }
        html << L"<table>"
             << L"<tr><th>#</th><th>Test</th><th>Lượt</th><th>Vị trí</th><th>Địa chỉ</th><th>Mong đợi</th><th>Đọc được</th><th>Bit sai</th></tr>";
        for (const auto& e : r.errors) {
            std::wstring addrStr = e.hasPhysicalAddr ? Hex64(e.physicalAddr) : Hex64(e.virtualAddr);
            html << L"<tr><td>" << e.index << L"</td><td>" << e.testId << L"</td><td>" << e.pass << L"</td>"
                 << L"<td>" << HtmlEscape(e.locationText) << L"</td>"
                 << L"<td><code>" << addrStr << L"</code></td>"
                 << L"<td><code>" << Hex64(e.expected) << L"</code></td>"
                 << L"<td><code>" << Hex64(e.actual) << L"</code></td>"
                 << L"<td>" << HtmlEscape(e.bitText) << L"</td></tr>";
        }
        html << L"</table>";
    }

    html << L"<hr><div style='color:#667;font-size:12px'>RamTest Open — Offline RAM Diagnostic</div></body></html>";

    std::ofstream out(fullPath, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return L"";
    std::string utf8 = ToUtf8(html.str());
    out.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    out.close();
    return fullPath;
}

std::wstring ChipWidthToString(ChipWidthMode m) {
    switch (m) {
        case ChipWidthMode::X4:  return L"x4 (16 chip/rank)";
        case ChipWidthMode::X8:  return L"x8 (8 chip/rank)";
        case ChipWidthMode::X16: return L"x16 (4 chip/rank)";
        case ChipWidthMode::Auto:
        default:                 return L"Tự động (x8 / 16 nếu hàn)";
    }
}

std::wstring RankModeToString(RankMode m) {
    switch (m) {
        case RankMode::Rank1: return L"1 Rank";
        case RankMode::Rank2: return L"2 Rank";
        case RankMode::Auto:
        default:              return L"Tự động (SMBIOS)";
    }
}

std::wstring MappingConfidenceText(const TestReport& r) {
    if (!r.usedPhysicalMode) {
        return L"Thấp (chế độ VirtualAlloc, không có địa chỉ vật lý)";
    }
    if (r.sysInfo.dimms.size() <= 1) {
        return L"Khả năng cao (1 thanh RAM, địa chỉ vật lý AWE; vẫn phụ thuộc mapping controller)";
    }
    if (r.sysInfo.isInterleaved) {
        return L"Thấp (nhiều thanh chạy xen kẽ kênh / thiếu SMBIOS Type 20 đầy đủ)";
    }
    return L"Trung bình (suy luận từ SMBIOS Type 20, controller thực tế vẫn có thể interleave)";
}

std::wstring BuildUniqueReportPath(const std::wstring& dir, const SYSTEMTIME& st) {
    wchar_t base[128]{};
    swprintf_s(base, L"\\BaoCao_RAM_%04d%02d%02d_%02d%02d%02d_%03d",
               st.wYear, st.wMonth, st.wDay,
               st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    std::wstring candidate = dir + base + L".html";
    if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return candidate;
    }
    for (int seq = 1; seq <= 999; ++seq) {
        std::wstring alt = dir + base + L"_" + std::to_wstring(seq) + L".html";
        if (GetFileAttributesW(alt.c_str()) == INVALID_FILE_ATTRIBUTES) {
            return alt;
        }
    }
    return candidate;
}

} // namespace ramtest
