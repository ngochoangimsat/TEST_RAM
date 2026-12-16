#include "gui.h"
#include "hw_info.h"
#include "privilege_awe.h"
#include "report_html.h"
#include "test_engine.h"
#include <atomic>
#include <commctrl.h>
#include <ole2.h>
#include <objidl.h>
#include <gdiplus.h>
#include <iomanip>
#include <mutex>
#include <shellapi.h>
#include <sstream>
#include <thread>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "comctl32.lib")

namespace ramtest {

namespace {

template <typename T>
inline void PostOwnedMsg(HWND hwnd, UINT msg, WPARAM wParam, T* ptr) {
  if (!hwnd || !PostMessageW(hwnd, msg, wParam, reinterpret_cast<LPARAM>(ptr))) {
    delete ptr;
  }
}

enum ControlIds {
  ID_BTN_GRANT_LOCK = 1001,
  ID_LIST_DIMM = 1002,
  ID_EDIT_MB = 1003,
  ID_EDIT_PASSES = 1004,
  ID_EDIT_THREADS = 1005,
  ID_COMBO_WIDTH = 1006,
  ID_COMBO_RANKS = 1007,
  ID_CHK_TURBO = 1008,
  ID_CHK_STRESS = 1009,
  ID_CHK_BEEP = 1010,
  ID_BTN_START = 1011,
  ID_BTN_RETEST = 1012,
  ID_BTN_PROBE = 1013,
  ID_BTN_BURNIN = 1014,
  ID_BTN_HTML = 1015,
  ID_BTN_GUIDE = 1016,
  ID_PROGRESS = 1017,
  ID_LIST_ERRORS = 1018,
  ID_EDIT_LOG = 1019,
  ID_MAP_CTRL = 1020,
  ID_BTN_LANG = 1021,
  ID_CHK_TEST_BASE = 1100 // 1100..1109
};

constexpr UINT WM_APP_LOG = WM_APP + 1;
constexpr UINT WM_APP_PROGRESS = WM_APP + 2;
constexpr UINT WM_APP_ERROR = WM_APP + 3;
constexpr UINT WM_APP_DONE = WM_APP + 4;
constexpr UINT WM_APP_THERMAL = WM_APP + 5;

struct AppState {
  HINSTANCE hInst = nullptr;
  HWND hMain = nullptr;
  HFONT hFont = nullptr;
  HFONT hFontBold = nullptr;
  SystemInfo sys;
  TestReport lastReport;
  bool hasReport = false;
  bool selftest = false;

  std::atomic<bool> isRunning{false};
  std::atomic<bool> isProbing{false};
  std::atomic<bool> stopFlag{false};
  std::thread workerThread;
  PhysicalMemoryBuffer retainedBuf;

  // Controls
  HWND lblSys = nullptr;
  HWND btnGrantLock = nullptr, btnLang = nullptr;
  HWND listDimm = nullptr;
  HWND lblMb = nullptr, lblPasses = nullptr, lblThreads = nullptr,
       lblWidth = nullptr, lblRanks = nullptr;
  HWND editMb = nullptr, editPasses = nullptr, editThreads = nullptr;
  HWND comboWidth = nullptr, comboRanks = nullptr;
  HWND chkTurbo = nullptr, chkStress = nullptr, chkBeep = nullptr;
  HWND chkTests[10]{};
  HWND btnStart = nullptr, btnRetest = nullptr, btnProbe = nullptr;
  HWND btnBurnIn = nullptr, btnHtml = nullptr, btnGuide = nullptr;
  HWND lblStatus = nullptr, lblStats = nullptr, progress = nullptr;
  HWND lblMapTitle = nullptr, lblErrTitle = nullptr, lblLogTitle = nullptr;
  HWND mapCtrl = nullptr;
  HWND listErrors = nullptr;
  HWND editLog = nullptr;
};

AppState g_app;

std::wstring Hex64(uint64_t v) {
  std::wstringstream ss;
  ss << L"0x" << std::hex << std::uppercase << std::setw(16)
     << std::setfill(L'0') << v;
  return ss.str();
}

void AppendLog(const std::wstring &line) {
  if (!g_app.editLog)
    return;
  int len = GetWindowTextLengthW(g_app.editLog);
  SendMessageW(g_app.editLog, EM_SETSEL, len, len);
  std::wstring msg = line + L"\r\n";
  SendMessageW(g_app.editLog, EM_REPLACESEL, FALSE,
               reinterpret_cast<LPARAM>(msg.c_str()));
}

void AddErrorToListView(const TestError &e) {
  LVITEMW item{};
  item.mask = LVIF_TEXT;
  item.iItem = ListView_GetItemCount(g_app.listErrors);
  std::wstring idxStr = std::to_wstring(e.index);
  item.pszText = const_cast<wchar_t *>(idxStr.c_str());
  int row = ListView_InsertItem(g_app.listErrors, &item);

  std::wstring addrStr =
      e.hasPhysicalAddr ? Hex64(e.physicalAddr) : Hex64(e.virtualAddr);
  std::wstring expStr = Hex64(e.expected);
  std::wstring actStr = Hex64(e.actual);

  ListView_SetItemText(g_app.listErrors, row, 1,
                       const_cast<wchar_t *>(e.locationText.c_str()));
  ListView_SetItemText(g_app.listErrors, row, 2,
                       const_cast<wchar_t *>(e.bitText.c_str()));
  ListView_SetItemText(g_app.listErrors, row, 3,
                       const_cast<wchar_t *>(addrStr.c_str()));
  ListView_SetItemText(g_app.listErrors, row, 4,
                       const_cast<wchar_t *>(expStr.c_str()));
  ListView_SetItemText(g_app.listErrors, row, 5,
                       const_cast<wchar_t *>(actStr.c_str()));
}

std::wstring BuildSysText() {
  std::wstringstream sysText;
  sysText << L"CPU: " << g_app.sys.cpuName << L"  |  Mainboard: "
          << (g_app.sys.mainboard.empty() ? Tr(L"(không rõ)", L"(unknown)")
                                          : g_app.sys.mainboard)
          << L"\r\nRAM: " << std::fixed << std::setprecision(1)
          << g_app.sys.totalRamGB << Tr(L" GB (trống ", L" GB (free ")
          << g_app.sys.freeRamGB << L" GB)  |  "
          << (g_app.sys.isAdmin ? Tr(L"Admin: CÓ", L"Admin: YES")
                                : Tr(L"Admin: KHÔNG (chế độ thường)",
                                     L"Admin: NO (normal mode)"))
          << L"  |  " << EccStatusToString(g_app.sys.eccStatus);
  if (g_app.sys.theoreticalBandwidthGBs > 0) {
    sysText << Tr(L"  |  Băng thông lý thuyết: ", L"  |  Theoretical BW: ")
            << g_app.sys.theoreticalBandwidthGBs << L" GB/s";
  }
  return sysText.str();
}

void SetListViewColumnTitle(HWND lv, int colIdx, const wchar_t *text) {
  LVCOLUMNW col{};
  col.mask = LVCF_TEXT;
  col.pszText = const_cast<wchar_t *>(text);
  ListView_SetColumn(lv, colIdx, &col);
}

void PopulateInitialWarnings() {
  for (const auto &w : g_app.sys.configWarnings) {
    AppendLog(std::wstring(Tr(L"[CẢNH BÁO] ", L"[WARNING] ")) + w);
  }
  if (g_app.selftest) {
    AppendLog(Tr(L"*** CHẾ ĐỘ TỰ KIỂM TRA (--selftest): sẽ chèn lỗi giả lập "
                 L"bit 21 (C3) và bit 45 (C6) ***",
                 L"*** SELFTEST MODE (--selftest): injecting simulated faults "
                 L"at bit 21 (C3) and bit 45 (C6) ***"));
  }
}

void ApplyLanguage() {
  SetWindowTextW(g_app.hMain,
                 Tr(L"RamTest Open — Kiểm tra RAM hệ thống (Offline)",
                    L"RamTest Open — System RAM Diagnostic (Offline)"));

  SetWindowTextW(g_app.lblSys, BuildSysText().c_str());
  SetWindowTextW(g_app.btnGrantLock,
                 Tr(L"Cấp quyền khóa trang", L"Grant Lock Pages"));
  SetWindowTextW(g_app.btnLang, Tr(L"English", L"Tiếng Việt"));

  const wchar_t *dimmColsVi[] = {L"Khe",    L"Bank", L"Dung lượng",   L"Loại",
                                 L"Tốc độ", L"Hãng", L"Mã linh kiện", L"Rank"};
  const wchar_t *dimmColsEn[] = {L"Slot",  L"Bank",   L"Size",        L"Type",
                                 L"Speed", L"Vendor", L"Part Number", L"Rank"};
  for (int i = 0; i < 8; ++i) {
    SetListViewColumnTitle(g_app.listDimm, i,
                           (g_lang == AppLang::En) ? dimmColsEn[i]
                                                   : dimmColsVi[i]);
  }

  SetWindowTextW(g_app.lblMb, Tr(L"Dung lượng test (MB):", L"Test size (MB):"));
  SetWindowTextW(g_app.lblPasses, Tr(L"Số lượt:", L"Passes:"));
  SetWindowTextW(g_app.lblThreads, Tr(L"Luồng:", L"Threads:"));
  SetWindowTextW(g_app.lblWidth, Tr(L"Chip:", L"Chip:"));
  SetWindowTextW(g_app.lblRanks, Tr(L"Số rank:", L"Ranks:"));

  int wSel =
      static_cast<int>(SendMessageW(g_app.comboWidth, CB_GETCURSEL, 0, 0));
  SendMessageW(g_app.comboWidth, CB_RESETCONTENT, 0, 0);
  SendMessageW(g_app.comboWidth, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(Tr(L"Tự động (x8)", L"Auto (x8)")));
  SendMessageW(g_app.comboWidth, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(Tr(L"x8 (8 chip)", L"x8 (8 chips)")));
  SendMessageW(g_app.comboWidth, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(Tr(L"x16 (4 chip)", L"x16 (4 chips)")));
  SendMessageW(g_app.comboWidth, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(Tr(L"x4 (16 chip)", L"x4 (16 chips)")));
  SendMessageW(g_app.comboWidth, CB_SETCURSEL, (wSel >= 0 ? wSel : 0), 0);

  int rSel =
      static_cast<int>(SendMessageW(g_app.comboRanks, CB_GETCURSEL, 0, 0));
  SendMessageW(g_app.comboRanks, CB_RESETCONTENT, 0, 0);
  SendMessageW(
      g_app.comboRanks, CB_ADDSTRING, 0,
      reinterpret_cast<LPARAM>(Tr(L"Tự động (SMBIOS)", L"Auto (SMBIOS)")));
  SendMessageW(g_app.comboRanks, CB_ADDSTRING, 0,
               reinterpret_cast<LPARAM>(
                   Tr(L"1 rank (1 mặt)", L"1 rank (single-sided)")));
  SendMessageW(
      g_app.comboRanks, CB_ADDSTRING, 0,
      reinterpret_cast<LPARAM>(Tr(L"2 rank (2 mặt)", L"2 ranks (dual-sided)")));
  SendMessageW(g_app.comboRanks, CB_SETCURSEL, (rSel >= 0 ? rSel : 0), 0);

  SetWindowTextW(g_app.chkTurbo, Tr(L"MAX TỐC ĐỘ", L"MAX SPEED"));
  SetWindowTextW(g_app.chkStress, Tr(L"ĐẨY CỰC HẠN", L"EXTREME STRESS"));
  SetWindowTextW(g_app.chkBeep, Tr(L"Bíp khi phát hiện lỗi", L"Beep on error"));

  const auto &defs = GetTestDefinitions();
  for (int i = 0; i < 10; ++i) {
    std::wstring lbl = std::to_wstring(i) + L". " + defs[i].Name();
    SetWindowTextW(g_app.chkTests[i], lbl.c_str());
  }

  SetWindowTextW(g_app.btnStart, g_app.isRunning ? Tr(L"Dừng", L"Stop")
                                                 : Tr(L"Bắt đầu", L"Start"));
  SetWindowTextW(g_app.btnRetest,
                 Tr(L"Test lại vùng lỗi", L"Retest error pages"));
  SetWindowTextW(g_app.btnProbe, Tr(L"Dò mặt lỗi", L"Thermal probe"));
  SetWindowTextW(g_app.btnBurnIn, Tr(L"Chạy qua đêm", L"Overnight burn-in"));
  SetWindowTextW(g_app.btnHtml, Tr(L"Lưu HTML", L"Save HTML"));
  SetWindowTextW(g_app.btnGuide, Tr(L"Hướng dẫn", L"Guide"));

  if (!g_app.isRunning) {
    SetWindowTextW(g_app.lblStatus, Tr(L"Sẵn sàng.", L"Ready."));
  }
  SetWindowTextW(g_app.lblMapTitle,
                 Tr(L"Sơ đồ thanh RAM (đỏ = chắc chắn, cam = nghi ngờ):",
                    L"DIMM & Chip Map (red = certain, orange = suspected):"));
  SetWindowTextW(g_app.lblErrTitle, Tr(L"Danh sách lỗi:", L"Error list:"));
  SetWindowTextW(g_app.lblLogTitle,
                 Tr(L"Nhật ký & kết luận:", L"Log & conclusion:"));

  const wchar_t *errColsVi[] = {L"#",        L"Vị trí (thanh/chip)",
                                L"Bit sai",  L"Địa chỉ",
                                L"Mong đợi", L"Đọc được"};
  const wchar_t *errColsEn[] = {L"#",        L"Location (DIMM/chip)",
                                L"Bad bits", L"Address",
                                L"Expected", L"Actual"};
  for (int i = 0; i < 6; ++i) {
    SetListViewColumnTitle(g_app.listErrors, i,
                           (g_lang == AppLang::En) ? errColsEn[i]
                                                   : errColsVi[i]);
  }

  InvalidateRect(g_app.mapCtrl, nullptr, TRUE);
}

void UpdateControlsState(bool running) {
  EnableWindow(g_app.editMb, !running);
  EnableWindow(g_app.editPasses, !running);
  EnableWindow(g_app.editThreads, !running);
  EnableWindow(g_app.comboWidth, !running);
  EnableWindow(g_app.comboRanks, !running);
  EnableWindow(g_app.chkTurbo, !running);
  EnableWindow(g_app.chkStress, !running);
  EnableWindow(g_app.btnBurnIn, !running);
  for (int i = 0; i < 10; ++i)
    EnableWindow(g_app.chkTests[i], !running);

  SetWindowTextW(g_app.btnStart,
                 running ? Tr(L"Dừng", L"Stop") : Tr(L"Bắt đầu", L"Start"));
  bool hasErrPages = g_app.hasReport && !g_app.lastReport.errorPageVA.empty();
  EnableWindow(g_app.btnRetest, !running && hasErrPages);
  EnableWindow(g_app.btnProbe, !running && hasErrPages);
  EnableWindow(g_app.btnHtml, !running && g_app.hasReport);
}

TestConfig ReadConfigFromUi() {
  TestConfig cfg;
  wchar_t buf[64]{};
  GetWindowTextW(g_app.editMb, buf, 64);
  cfg.testMB = std::max<uint64_t>(64, wcstoull(buf, nullptr, 10));
  GetWindowTextW(g_app.editPasses, buf, 64);
  cfg.passes = std::max(1, _wtoi(buf));
  GetWindowTextW(g_app.editThreads, buf, 64);
  cfg.threads = std::max(0, _wtoi(buf));

  int wSel =
      static_cast<int>(SendMessageW(g_app.comboWidth, CB_GETCURSEL, 0, 0));
  cfg.chipWidth = (wSel >= 0 && wSel <= 3) ? static_cast<ChipWidthMode>(wSel)
                                           : ChipWidthMode::Auto;

  int rSel =
      static_cast<int>(SendMessageW(g_app.comboRanks, CB_GETCURSEL, 0, 0));
  cfg.rankMode =
      (rSel >= 0 && rSel <= 2) ? static_cast<RankMode>(rSel) : RankMode::Auto;

  cfg.turboMode =
      SendMessageW(g_app.chkTurbo, BM_GETCHECK, 0, 0) == BST_CHECKED;
  cfg.stressMode =
      SendMessageW(g_app.chkStress, BM_GETCHECK, 0, 0) == BST_CHECKED;
  cfg.beepOnError =
      SendMessageW(g_app.chkBeep, BM_GETCHECK, 0, 0) == BST_CHECKED;
  cfg.selftest = g_app.selftest;

  for (int i = 0; i < 10; ++i) {
    if (SendMessageW(g_app.chkTests[i], BM_GETCHECK, 0, 0) == BST_CHECKED) {
      cfg.enabledTests.push_back(i);
    }
  }
  return cfg;
}

void StartTestWorker(const TestConfig &cfg) {
  if (g_app.isRunning)
    return;
  if (cfg.enabledTests.empty()) {
    MessageBoxW(g_app.hMain, L"Hãy chọn ít nhất 1 bài test.", L"RamTest Open",
                MB_ICONWARNING);
    return;
  }
  if (g_app.sys.onBattery) {
    int r = MessageBoxW(g_app.hMain,
                        L"Laptop đang chạy bằng PIN.\nTest RAM dùng CPU và RAM "
                        L"ở mức cao, pin tụt nhanh và máy có thể giảm "
                        L"xung.\nNên cắm sạc trước khi test. Vẫn tiếp tục?",
                        L"RamTest Open", MB_YESNO | MB_ICONWARNING);
    if (r != IDYES)
      return;
  }

  if (g_app.workerThread.joinable())
    g_app.workerThread.join();

  ListView_DeleteAllItems(g_app.listErrors);
  SetWindowTextW(g_app.editLog, L"");
  SendMessageW(g_app.progress, PBM_SETPOS, 0, 0);
  g_app.hasReport = false;
  g_app.isRunning = true;
  g_app.isProbing = false;
  g_app.stopFlag = false;
  UpdateControlsState(true);

  g_app.workerThread = std::thread([cfg]() {
    TestReport rep = RunMemoryTests(
        g_app.sys, cfg, g_app.stopFlag, g_app.retainedBuf,
        [](const ProgressState &ps) {
          PostOwnedMsg(g_app.hMain, WM_APP_PROGRESS, 0, new ProgressState(ps));
        },
        [](const std::wstring &msg) {
          PostOwnedMsg(g_app.hMain, WM_APP_LOG, 0, new std::wstring(msg));
        },
        [](const TestError &err) {
          PostOwnedMsg(g_app.hMain, WM_APP_ERROR, 0, new TestError(err));
        });

    PostOwnedMsg(g_app.hMain, WM_APP_DONE, 0, new TestReport(std::move(rep)));
  });
}

// Custom GDI+ RAM Map Control ("RTMap")
LRESULT CALLBACK MapWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  if (msg == WM_PAINT) {
    PAINTSTRUCT ps{};
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);

    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::SolidBrush bg(Gdiplus::Color(255, 248, 249, 252));
    g.FillRectangle(&bg, 0, 0, rc.right, rc.bottom);

    Gdiplus::FontFamily ff(L"Segoe UI");
    Gdiplus::Font font(&ff, 11.0f, Gdiplus::FontStyleRegular,
                       Gdiplus::UnitPixel);
    Gdiplus::Font fontBold(&ff, 11.0f, Gdiplus::FontStyleBold,
                           Gdiplus::UnitPixel);
    Gdiplus::SolidBrush textBr(Gdiplus::Color(255, 30, 35, 48));
    Gdiplus::SolidBrush pcbBr(Gdiplus::Color(255, 36, 92, 62));
    Gdiplus::SolidBrush chipOkBr(Gdiplus::Color(255, 45, 50, 60));
    Gdiplus::SolidBrush chipBadBr(Gdiplus::Color(255, 211, 47, 47));
    Gdiplus::SolidBrush chipSuspBr(Gdiplus::Color(255, 245, 124, 0));
    Gdiplus::SolidBrush whiteBr(Gdiplus::Color(255, 255, 255, 255));
    Gdiplus::Pen borderPen(Gdiplus::Color(255, 200, 208, 220), 1.0f);

    g.DrawRectangle(&borderPen, 0, 0, rc.right - 1, rc.bottom - 1);

    size_t dimmCount = std::max<size_t>(1, g_app.sys.dimms.size());
    int chipsPerRow = 8;
    if (g_app.hasReport) {
      if (g_app.lastReport.config.chipWidth == ChipWidthMode::X16)
        chipsPerRow = 4;
      else if (g_app.lastReport.config.chipWidth == ChipWidthMode::X4)
        chipsPerRow = 16;
    }

    float y = 8.0f;
    float dimmH = std::min(
        56.0f, (rc.bottom - 16.0f) / static_cast<float>(dimmCount) - 6.0f);
    if (dimmH < 34.0f)
      dimmH = 34.0f;

    for (size_t di = 0; di < dimmCount; ++di) {
      std::wstringstream title;
      if (di < g_app.sys.dimms.size()) {
        const auto &d = g_app.sys.dimms[di];
        title << Tr(L"Thanh ", L"DIMM ") << (di + 1) << L" (" << d.locator
              << L") " << (d.sizeMB / 1024) << L"GB " << d.memType;
      } else {
        title << Tr(L"Thanh RAM (không đọc được SMBIOS)",
                    L"RAM Module (SMBIOS unavailable)");
      }
      g.DrawString(title.str().c_str(), -1, &fontBold,
                   Gdiplus::PointF(10.0f, y), &textBr);

      float pcbX = 180.0f;
      float pcbW = static_cast<float>(rc.right) - pcbX - 16.0f;
      float pcbY = y + 2.0f;
      g.FillRectangle(&pcbBr, pcbX, pcbY, pcbW, dimmH - 8.0f);

      float gap = 4.0f;
      float chipW = (pcbW - gap * (chipsPerRow + 1)) / chipsPerRow;
      float chipH = dimmH - 16.0f;
      for (int c = 1; c <= chipsPerRow; ++c) {
        float cx = pcbX + gap + (c - 1) * (chipW + gap);
        float cy = pcbY + 4.0f;

        int state = 0; // 0=ok, 1=suspected, 2=certain
        if (g_app.hasReport) {
          for (const auto &cf : g_app.lastReport.chipFaults) {
            if ((cf.dimmIndex == static_cast<int>(di) || cf.dimmIndex == -1) &&
                cf.chipNumber == c) {
              state = cf.certain ? 2 : std::max(state, 1);
            }
          }
        }
        Gdiplus::Brush *br = (state == 2)
                                 ? &chipBadBr
                                 : ((state == 1) ? &chipSuspBr : &chipOkBr);
        g.FillRectangle(br, cx, cy, chipW, chipH);

        std::wstring clbl = L"C" + std::to_wstring(c);
        g.DrawString(clbl.c_str(), -1, &font,
                     Gdiplus::PointF(cx + 3.0f, cy + 3.0f), &whiteBr);
      }
      y += dimmH + 6.0f;
    }

    EndPaint(hwnd, &ps);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// Simple Burn-in Dialog
void ShowBurnInDialog() {
  HWND dlg = CreateWindowExW(
      WS_EX_DLGMODALFRAME, L"STATIC", L"RamTest Open - Chạy qua đêm (burn-in)",
      WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, CW_USEDEFAULT,
      CW_USEDEFAULT, 380, 250, g_app.hMain, nullptr, g_app.hInst, nullptr);
  (void)dlg;
  // Use MessageBox-style quick prompt or launch 8-hour burn-in directly
  DestroyWindow(dlg);
  int r =
      MessageBoxW(g_app.hMain,
                  Tr(L"Chế độ CHẠY QUA ĐÊM (Burn-in):\n"
                     L"- Lặp kiểm tra liên tục trong 8 giờ (hoặc bấm Dừng bất "
                     L"kỳ lúc nào).\n"
                     L"- Tự động lưu báo cáo HTML khi hoàn tất.\n\n"
                     L"Bắt đầu chạy qua đêm ngay?",
                     L"OVERNIGHT BURN-IN MODE:\n"
                     L"- Continuously loops memory tests for 8 hours (or until "
                     L"Stop is clicked).\n"
                     L"- Automatically saves an HTML report when finished.\n\n"
                     L"Start overnight burn-in now?"),
                  Tr(L"Chạy qua đêm (Burn-in)", L"Overnight Burn-in"),
                  MB_YESNO | MB_ICONQUESTION);
  if (r == IDYES) {
    TestConfig cfg = ReadConfigFromUi();
    cfg.burnInMode = true;
    cfg.burnInHours = 8;
    cfg.burnInAutoSave = true;
    StartTestWorker(cfg);
  }
}

void ShowGuideDialog() {
  const wchar_t *guide = Tr(
      L"CÁCH DÙNG:\n"
      L"1. Chạy bằng quyền Administrator để bật chế độ ĐỊA CHỈ VẬT LÝ (AWE).\n"
      L"2. Đóng bớt chương trình khác để kiểm tra được nhiều RAM nhất.\n"
      L"3. Nhấn Bắt đầu. 4 lượt (mặc định) cho kết quả tin cậy.\n\n"
      L"XÁC ĐỊNH CHIP LỖI:\n"
      L"- Mỗi word 64-bit đọc song song từ các chip: chip x8 gồm C1 (bit 0-7) "
      L".. C8 (bit 56-63).\n"
      L"- Đỏ = chắc chắn đúng chip & thanh; Cam = nghi ngờ (chạy dual-channel "
      L"xen kẽ hoặc thanh 2 rank).\n"
      L"- Dùng \"Dò mặt lỗi\" kết hợp xịt lạnh / khò nhẹ ~60°C để phân biệt "
      L"mặt trước/sau trên thanh 2 rank.\n\n"
      L"DÒNG LỆNH (CLI):\n"
      L"RamTestOpen.exe --cli --mb 2048 --passes 1 [--tests 0,1,2] "
      L"[--selftest]",
      L"HOW TO USE:\n"
      L"1. Run as Administrator to enable PHYSICAL ADDRESS (AWE) mode.\n"
      L"2. Close other apps to test as much free RAM as possible.\n"
      L"3. Click Start. 4 passes (default) give reliable results.\n\n"
      L"CHIP FAULT MAPPING:\n"
      L"- Each 64-bit word spans the chips: x8 DIMMs use C1 (bits 0-7) .. C8 "
      L"(bits 56-63).\n"
      L"- Red = certain DIMM & chip; Orange = suspected (interleaved "
      L"dual-channel or 2-rank DIMM).\n"
      L"- Use \"Thermal probe\" with freeze spray / ~60°C heat to isolate "
      L"front vs back on 2-rank DIMMs.\n\n"
      L"COMMAND LINE (CLI):\n"
      L"RamTestOpen.exe --cli --mb 2048 --passes 1 [--tests 0,1,2] "
      L"[--selftest]");
  MessageBoxW(g_app.hMain, guide,
              Tr(L"Hướng dẫn - RamTest Open", L"Guide - RamTest Open"),
              MB_OK | MB_ICONINFORMATION);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam,
                             LPARAM lParam) {
  switch (msg) {
  case WM_CREATE: {
    g_app.hFont =
        CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    g_app.hFontBold =
        CreateFontW(-13, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                    OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                    DEFAULT_PITCH, L"Segoe UI");

    auto mk = [&](const wchar_t *cls, const wchar_t *txt, DWORD st, int x,
                  int y, int w, int h, int id, bool bold = false) {
      HWND c = CreateWindowExW(
          0, cls, txt, WS_CHILD | WS_VISIBLE | st, x, y, w, h, hwnd,
          reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_app.hInst,
          nullptr);
      SendMessageW(
          c, WM_SETFONT,
          reinterpret_cast<WPARAM>(bold ? g_app.hFontBold : g_app.hFont), TRUE);
      return c;
    };

    g_app.lblSys = mk(L"STATIC", L"", 0, 12, 10, 715, 36, 0);
    g_app.btnGrantLock = mk(L"BUTTON", L"Cấp quyền khóa trang", BS_PUSHBUTTON,
                            735, 12, 165, 28, ID_BTN_GRANT_LOCK);
    g_app.btnLang =
        mk(L"BUTTON", L"English", BS_PUSHBUTTON, 908, 12, 82, 28, ID_BTN_LANG);

    g_app.listDimm = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
        WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL, 12, 52, 978, 95,
        hwnd, reinterpret_cast<HMENU>(ID_LIST_DIMM), g_app.hInst, nullptr);
    SendMessageW(g_app.listDimm, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_app.hFont), TRUE);
    ListView_SetExtendedListViewStyle(g_app.listDimm,
                                      LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);

    const wchar_t *dimmCols[] = {L"Khe",    L"Bank", L"Dung lượng",   L"Loại",
                                 L"Tốc độ", L"Hãng", L"Mã linh kiện", L"Rank"};
    int dimmWidths[] = {100, 100, 90, 90, 95, 130, 280, 60};
    for (int i = 0; i < 8; ++i) {
      LVCOLUMNW col{};
      col.mask = LVCF_TEXT | LVCF_WIDTH;
      col.pszText = const_cast<wchar_t *>(dimmCols[i]);
      col.cx = dimmWidths[i];
      ListView_InsertColumn(g_app.listDimm, i, &col);
    }
    for (size_t i = 0; i < g_app.sys.dimms.size(); ++i) {
      const auto &d = g_app.sys.dimms[i];
      LVITEMW it{};
      it.mask = LVIF_TEXT;
      it.iItem = static_cast<int>(i);
      it.pszText = const_cast<wchar_t *>(d.locator.c_str());
      int r = ListView_InsertItem(g_app.listDimm, &it);
      std::wstring sz = std::to_wstring(d.sizeMB) + L" MB";
      std::wstring spd = std::to_wstring(d.speedMTs) + L" MT/s";
      std::wstring rnk = std::to_wstring(d.ranks);
      ListView_SetItemText(g_app.listDimm, r, 1,
                           const_cast<wchar_t *>(d.bankLocator.c_str()));
      ListView_SetItemText(g_app.listDimm, r, 2,
                           const_cast<wchar_t *>(sz.c_str()));
      ListView_SetItemText(g_app.listDimm, r, 3,
                           const_cast<wchar_t *>(d.memType.c_str()));
      ListView_SetItemText(g_app.listDimm, r, 4,
                           const_cast<wchar_t *>(spd.c_str()));
      ListView_SetItemText(g_app.listDimm, r, 5,
                           const_cast<wchar_t *>(d.manufacturer.c_str()));
      ListView_SetItemText(g_app.listDimm, r, 6,
                           const_cast<wchar_t *>(d.partNumber.c_str()));
      ListView_SetItemText(g_app.listDimm, r, 7,
                           const_cast<wchar_t *>(rnk.c_str()));
    }

    // Settings Row
    int ySet = 156;
    uint64_t defMb = static_cast<uint64_t>(
        std::max(64.0, g_app.sys.freeRamGB * 1024.0 * 0.75));
    g_app.lblMb =
        mk(L"STATIC", L"Dung lượng test (MB):", 0, 12, ySet + 3, 130, 20, 0);
    g_app.editMb = mk(L"EDIT", std::to_wstring(defMb).c_str(),
                      WS_BORDER | ES_NUMBER, 145, ySet, 70, 22, ID_EDIT_MB);

    g_app.lblPasses = mk(L"STATIC", L"Số lượt:", 0, 225, ySet + 3, 55, 20, 0);
    g_app.editPasses = mk(L"EDIT", L"4", WS_BORDER | ES_NUMBER, 282, ySet, 40,
                          22, ID_EDIT_PASSES);

    g_app.lblThreads = mk(L"STATIC", L"Luồng:", 0, 332, ySet + 3, 45, 20, 0);
    g_app.editThreads = mk(L"EDIT", L"0", WS_BORDER | ES_NUMBER, 380, ySet, 40,
                           22, ID_EDIT_THREADS);

    g_app.lblWidth = mk(L"STATIC", L"Chip:", 0, 430, ySet + 3, 35, 20, 0);
    g_app.comboWidth = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 468, ySet, 95,
                          120, ID_COMBO_WIDTH);
    SendMessageW(g_app.comboWidth, CB_ADDSTRING, 0,
                 reinterpret_cast<LPARAM>(L"Tự động (x8)"));
    SendMessageW(g_app.comboWidth, CB_ADDSTRING, 0,
                 reinterpret_cast<LPARAM>(L"x8 (8 chip)"));
    SendMessageW(g_app.comboWidth, CB_ADDSTRING, 0,
                 reinterpret_cast<LPARAM>(L"x16 (4 chip)"));
    SendMessageW(g_app.comboWidth, CB_ADDSTRING, 0,
                 reinterpret_cast<LPARAM>(L"x4 (16 chip)"));
    SendMessageW(g_app.comboWidth, CB_SETCURSEL, 0, 0);

    g_app.lblRanks = mk(L"STATIC", L"Số rank:", 0, 572, ySet + 3, 52, 20, 0);
    g_app.comboRanks = mk(L"COMBOBOX", L"", CBS_DROPDOWNLIST, 628, ySet, 115,
                          100, ID_COMBO_RANKS);
    SendMessageW(g_app.comboRanks, CB_ADDSTRING, 0,
                 reinterpret_cast<LPARAM>(L"Tự động (SMBIOS)"));
    SendMessageW(g_app.comboRanks, CB_ADDSTRING, 0,
                 reinterpret_cast<LPARAM>(L"1 rank (1 mặt)"));
    SendMessageW(g_app.comboRanks, CB_ADDSTRING, 0,
                 reinterpret_cast<LPARAM>(L"2 rank (2 mặt)"));
    SendMessageW(g_app.comboRanks, CB_SETCURSEL, 0, 0);

    g_app.chkTurbo = mk(L"BUTTON", L"MAX TỐC ĐỘ", BS_AUTOCHECKBOX, 755,
                        ySet + 2, 105, 20, ID_CHK_TURBO);
    SendMessageW(g_app.chkTurbo, BM_SETCHECK, BST_CHECKED, 0);
    g_app.chkStress = mk(L"BUTTON", L"ĐẨY CỰC HẠN", BS_AUTOCHECKBOX, 865,
                         ySet + 2, 120, 20, ID_CHK_STRESS);

    // Test checkboxes (2 rows of 5)
    const auto &defs = GetTestDefinitions();
    for (int i = 0; i < 10; ++i) {
      int col = i % 5;
      int row = i / 5;
      std::wstring lbl = std::to_wstring(i) + L". " + defs[i].Name();
      g_app.chkTests[i] =
          mk(L"BUTTON", lbl.c_str(), BS_AUTOCHECKBOX, 12 + col * 195,
             188 + row * 22, 190, 20, ID_CHK_TEST_BASE + i);
      if (i <= 8)
        SendMessageW(g_app.chkTests[i], BM_SETCHECK, BST_CHECKED, 0);
    }

    // Action Buttons
    int yBtn = 238;
    g_app.btnStart = mk(L"BUTTON", L"Bắt đầu", BS_PUSHBUTTON, 12, yBtn, 110, 30,
                        ID_BTN_START, true);
    g_app.btnRetest = mk(L"BUTTON", L"Test lại vùng lỗi", BS_PUSHBUTTON, 130,
                         yBtn, 130, 30, ID_BTN_RETEST);
    g_app.btnProbe = mk(L"BUTTON", L"Dò mặt lỗi", BS_PUSHBUTTON, 268, yBtn, 100,
                        30, ID_BTN_PROBE);
    g_app.btnBurnIn = mk(L"BUTTON", L"Chạy qua đêm", BS_PUSHBUTTON, 376, yBtn,
                         115, 30, ID_BTN_BURNIN);
    g_app.btnHtml = mk(L"BUTTON", L"Lưu HTML", BS_PUSHBUTTON, 499, yBtn, 95, 30,
                       ID_BTN_HTML);
    g_app.btnGuide = mk(L"BUTTON", L"Hướng dẫn", BS_PUSHBUTTON, 602, yBtn, 95,
                        30, ID_BTN_GUIDE);
    g_app.chkBeep = mk(L"BUTTON", L"Bíp khi phát hiện lỗi", BS_AUTOCHECKBOX,
                       710, yBtn + 5, 165, 20, ID_CHK_BEEP);

    // Progress + Status
    g_app.lblStatus = mk(L"STATIC", L"Sẵn sàng.", 0, 12, 276, 520, 20, 0, true);
    g_app.lblStats = mk(L"STATIC", L"00:00:00  |  0.0 GB/s  |  Lỗi: 0",
                        SS_RIGHT, 540, 276, 450, 20, 0);
    g_app.progress = CreateWindowExW(
        0, PROGRESS_CLASSW, L"", WS_CHILD | WS_VISIBLE, 12, 298, 978, 18, hwnd,
        reinterpret_cast<HMENU>(ID_PROGRESS), g_app.hInst, nullptr);
    SendMessageW(g_app.progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

    // RAM Map (GDI+)
    g_app.lblMapTitle =
        mk(L"STATIC", L"Sơ đồ thanh RAM (đỏ = chắc chắn, cam = nghi ngờ):", 0,
           12, 322, 460, 18, 0, true);
    g_app.mapCtrl = CreateWindowExW(
        0, L"RTMap", L"", WS_CHILD | WS_VISIBLE, 12, 342, 978, 130, hwnd,
        reinterpret_cast<HMENU>(ID_MAP_CTRL), g_app.hInst, nullptr);

    // Error ListView + Log
    g_app.lblErrTitle =
        mk(L"STATIC", L"Danh sách lỗi:", 0, 12, 478, 200, 18, 0, true);
    g_app.listErrors = CreateWindowExW(
        WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT,
        12, 498, 520, 185, hwnd, reinterpret_cast<HMENU>(ID_LIST_ERRORS),
        g_app.hInst, nullptr);
    SendMessageW(g_app.listErrors, WM_SETFONT,
                 reinterpret_cast<WPARAM>(g_app.hFont), TRUE);
    ListView_SetExtendedListViewStyle(g_app.listErrors,
                                      LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES);
    const wchar_t *errCols[] = {L"#",        L"Vị trí (thanh/chip)",
                                L"Bit sai",  L"Địa chỉ",
                                L"Mong đợi", L"Đọc được"};
    int errWidths[] = {40, 110, 75, 115, 90, 90};
    for (int i = 0; i < 6; ++i) {
      LVCOLUMNW col{};
      col.mask = LVCF_TEXT | LVCF_WIDTH;
      col.pszText = const_cast<wchar_t *>(errCols[i]);
      col.cx = errWidths[i];
      ListView_InsertColumn(g_app.listErrors, i, &col);
    }

    g_app.lblLogTitle =
        mk(L"STATIC", L"Nhật ký & kết luận:", 0, 542, 478, 200, 18, 0, true);
    g_app.editLog =
        mk(L"EDIT", L"",
           WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
           542, 498, 448, 185, ID_EDIT_LOG);

    PopulateInitialWarnings();
    ApplyLanguage();
    UpdateControlsState(false);
    return 0;
  }

  case WM_COMMAND: {
    int id = LOWORD(wParam);
    if (id == ID_BTN_LANG) {
      g_lang = (g_lang == AppLang::Vi) ? AppLang::En : AppLang::Vi;
      SaveLanguageSetting();
      g_app.sys.configWarnings = BuildConfigWarnings(g_app.sys);
      if (!g_app.isRunning && !g_app.hasReport) {
        SetWindowTextW(g_app.editLog, L"");
        PopulateInitialWarnings();
      }
      ApplyLanguage();
    } else if (id == ID_BTN_GRANT_LOCK) {
      std::wstring msg;
      GrantLockMemoryPrivilegeToCurrentUser(msg);
      MessageBoxW(hwnd, msg.c_str(), L"Cấp quyền khóa trang",
                  MB_OK | MB_ICONINFORMATION);
    } else if (id == ID_BTN_START) {
      if (g_app.isRunning) {
        g_app.stopFlag = true;
        SetWindowTextW(g_app.lblStatus, Tr(L"Đang dừng...", L"Stopping..."));
      } else {
        StartTestWorker(ReadConfigFromUi());
      }
    } else if (id == ID_BTN_RETEST) {
      if (g_app.hasReport && !g_app.lastReport.errorPageVA.empty() &&
          !g_app.isRunning) {
        if (g_app.workerThread.joinable())
          g_app.workerThread.join();
        g_app.isRunning = true;
        g_app.stopFlag = false;
        UpdateControlsState(true);
        AppendLog(Tr(L"--- Bắt đầu test lại vùng lỗi ---", L"--- Retesting error pages ---"));
        g_app.workerThread = std::thread([]() {
          uint64_t errs = RetestErrorPages(
              g_app.retainedBuf, g_app.lastReport.errorPageVA, 10,
              g_app.sys.hasAvx2, g_app.stopFlag, [](const std::wstring &m) {
                PostOwnedMsg(g_app.hMain, WM_APP_LOG, 0, new std::wstring(m));
              });
          auto *m = new std::wstring(
              errs > 0 ? (Tr(L"VÙNG LỖI VẪN LỖI: ", L"ERROR PAGES STILL FAILING: ") + std::to_wstring(errs) +
                          Tr(L" lỗi (xác nhận RAM hỏng thật).", L" errors (confirmed hardware fault)."))
                       : Tr(L"Test lại KHÔNG còn lỗi ở vùng này (lỗi có thể chập chờn do nhiệt/tiếp xúc).",
                            L"Retest found NO errors on these pages (intermittent thermal/contact issue)."));
          PostOwnedMsg(g_app.hMain, WM_APP_LOG, 0, m);
          PostMessageW(g_app.hMain, WM_APP_DONE, 1, 0);
        });
      }
    } else if (id == ID_BTN_PROBE) {
      if (g_app.hasReport && !g_app.lastReport.errorPageVA.empty() &&
          !g_app.isRunning) {
        if (g_app.workerThread.joinable())
          g_app.workerThread.join();
        g_app.isRunning = true;
        g_app.isProbing = true;
        g_app.stopFlag = false;
        UpdateControlsState(true);
        AppendLog(Tr(L"--- DÒ MẶT LỖI: xịt lạnh hoặc khò nhẹ ~60°C từng chip và quan sát lỗi/giây ---",
                     L"--- THERMAL PROBE: apply cold spray or ~60°C heat to each chip and watch errors/sec ---"));
        g_app.workerThread = std::thread([]() {
          RunThermalProbe(g_app.retainedBuf, g_app.lastReport.errorPageVA,
                          g_app.sys.hasAvx2, g_app.stopFlag,
                          [](double eps, uint64_t tot, uint64_t loops) {
                            std::wstringstream ss;
                            ss << Tr(L"ĐANG DÒ: ", L"PROBING: ") << std::fixed
                               << std::setprecision(1) << eps
                               << Tr(L" LỖI/GIÂY  |  Tổng: ", L" ERRORS/SEC  |  Total: ") << tot << L"  |  "
                               << loops << Tr(L" vòng", L" loops");
                            PostOwnedMsg(g_app.hMain, WM_APP_THERMAL, 0,
                                         new std::wstring(ss.str()));
                          });
          PostMessageW(g_app.hMain, WM_APP_DONE, 1, 0);
        });
      }
    } else if (id == ID_BTN_BURNIN) {
      ShowBurnInDialog();
    } else if (id == ID_BTN_HTML) {
      if (g_app.hasReport) {
        std::wstring p = SaveHtmlReport(g_app.lastReport);
        if (!p.empty()) {
          AppendLog(Tr(L"Đã lưu báo cáo HTML: ", L"Saved HTML report: ") + p);
          ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr,
                        SW_SHOWNORMAL);
        } else {
          MessageBoxW(hwnd, L"Không ghi được tệp báo cáo.", L"Lỗi",
                      MB_ICONERROR);
        }
      }
    } else if (id == ID_BTN_GUIDE) {
      ShowGuideDialog();
    }
    return 0;
  }

  case WM_APP_LOG: {
    auto *s = reinterpret_cast<std::wstring *>(lParam);
    AppendLog(*s);
    delete s;
    return 0;
  }

  case WM_APP_PROGRESS: {
    auto *ps = reinterpret_cast<ProgressState *>(lParam);
    SendMessageW(g_app.progress, PBM_SETPOS, ps->percent, 0);
    std::wstringstream st;
    st << L"Lượt " << ps->currentPass << L"/"
       << (ps->totalPasses >= 999999 ? L"∞" : std::to_wstring(ps->totalPasses))
       << L" — Test " << ps->currentTestId << L": " << ps->currentTestName;
    SetWindowTextW(g_app.lblStatus, st.str().c_str());

    int sec = static_cast<int>(ps->elapsedSec);
    wchar_t tbuf[128]{};
    swprintf_s(tbuf, L"%02d:%02d:%02d  |  %.1f GB/s  |  Lỗi: %llu", sec / 3600,
               (sec % 3600) / 60, sec % 60, ps->bandwidthGBs, ps->totalErrors);
    SetWindowTextW(g_app.lblStats, tbuf);
    delete ps;
    return 0;
  }

  case WM_APP_ERROR: {
    auto *e = reinterpret_cast<TestError *>(lParam);
    AddErrorToListView(*e);
    delete e;
    return 0;
  }

  case WM_APP_THERMAL: {
    auto *s = reinterpret_cast<std::wstring *>(lParam);
    SetWindowTextW(g_app.lblStatus, s->c_str());
    delete s;
    return 0;
  }

  case WM_APP_DONE: {
    g_app.isRunning = false;
    g_app.isProbing = false;
    if (wParam == 0 && lParam != 0) {
      auto *rep = reinterpret_cast<TestReport *>(lParam);
      g_app.lastReport = std::move(*rep);
      g_app.hasReport = true;
      delete rep;

      SendMessageW(g_app.progress, PBM_SETPOS, 100, 0);
      SetWindowTextW(g_app.lblStatus, TestRunStatusToString(g_app.lastReport.status));
      AppendLog(Tr(L"=== KẾT LUẬN ===", L"=== CONCLUSION ==="));
      AppendLog(g_app.lastReport.conclusionText);
      InvalidateRect(g_app.mapCtrl, nullptr, TRUE);

      if (g_app.lastReport.config.burnInAutoSave) {
        std::wstring p = SaveHtmlReport(g_app.lastReport);
        if (!p.empty())
          AppendLog(Tr(L"Đã tự lưu báo cáo: ", L"Auto-saved report: ") + p);
      }
    } else {
      SetWindowTextW(g_app.lblStatus, Tr(L"Sẵn sàng.", L"Ready."));
    }
    UpdateControlsState(false);
    return 0;
  }

  case WM_CLOSE:
    if (g_app.isRunning) {
      int r = MessageBoxW(hwnd, L"Đang kiểm tra. Dừng và thoát?",
                          L"RamTest Open", MB_YESNO | MB_ICONQUESTION);
      if (r != IDYES)
        return 0;
      g_app.stopFlag = true;
    }
    DestroyWindow(hwnd);
    return 0;

  case WM_DESTROY:
    if (g_app.workerThread.joinable())
      g_app.workerThread.join();
    g_app.retainedBuf.Free();
    if (g_app.hFont)
      DeleteObject(g_app.hFont);
    if (g_app.hFontBold)
      DeleteObject(g_app.hFontBold);
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int RunGuiMode(HINSTANCE hInstance, int nCmdShow, bool initialSelftest) {
  g_app.hInst = hInstance;
  g_app.selftest = initialSelftest;
  g_app.sys = CollectSystemInfo();

  INITCOMMONCONTROLSEX icc{sizeof(icc),
                           ICC_LISTVIEW_CLASSES | ICC_PROGRESS_CLASS};
  InitCommonControlsEx(&icc);

  Gdiplus::GdiplusStartupInput gdipIn;
  ULONG_PTR gdipToken = 0;
  Gdiplus::GdiplusStartup(&gdipToken, &gdipIn, nullptr);

  WNDCLASSEXW mapWc{sizeof(mapWc)};
  mapWc.lpfnWndProc = MapWndProc;
  mapWc.hInstance = hInstance;
  mapWc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  mapWc.lpszClassName = L"RTMap";
  RegisterClassExW(&mapWc);

  WNDCLASSEXW wc{sizeof(wc)};
  wc.lpfnWndProc = MainWndProc;
  wc.hInstance = hInstance;
  wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(101));
  wc.hIconSm = LoadIconW(hInstance, MAKEINTRESOURCEW(101));
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
  wc.lpszClassName = L"RamTestOpenMain";
  RegisterClassExW(&wc);

  RECT rc{0, 0, 1005, 700};
  AdjustWindowRect(
      &rc, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE);

  g_app.hMain = CreateWindowExW(
      0, L"RamTestOpenMain", L"RamTest Open — Kiểm tra RAM hệ thống (Offline)",
      WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT,
      CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top, nullptr, nullptr,
      hInstance, nullptr);

  ShowWindow(g_app.hMain, nCmdShow);
  UpdateWindow(g_app.hMain);

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  Gdiplus::GdiplusShutdown(gdipToken);
  return static_cast<int>(msg.wParam);
}

} // namespace ramtest
