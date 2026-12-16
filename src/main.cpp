#include "common.h"
#include "config.h"
#include "audio.h"
#include "region.h"
#include "recorder.h"
#include "gif_export.h"
#include "update.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shobjidl.h>
#include <urlmon.h>
#include <shellapi.h>
#include <thread>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "urlmon.lib")

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// ---------------- 控件 ID ----------------
enum {
    IDC_BTN_REGION = 1001,
    IDC_BTN_FULL,
    IDC_LBL_REGION,
    IDC_CHK_SYS,
    IDC_CMB_SYS,
    IDC_CMB_SYSVOL,
    IDC_CHK_MIC,
    IDC_CMB_MIC,
    IDC_CMB_MICVOL,
    IDC_CMB_FPS,
    IDC_CMB_QUALITY,
    IDC_CMB_PRESET,
    IDC_EDIT_OUT,
    IDC_BTN_BROWSE,
    IDC_BTN_OPENOUT,
    IDC_BTN_FF,
    IDC_LBL_FF,
    IDC_BTN_START,
    IDC_LBL_TIME,
    IDC_LBL_STATUS,
    IDC_CHK_HOTKEY,
    IDC_BTN_GIF,
    IDC_TIMER = 2001,
    WM_APP_FF_DONE = WM_APP + 1,
    WM_APP_REC_STOPPED = WM_APP + 2,
};

// GIF 导出对话框控件
enum {
    IDC_GIF_SRC = 3001,
    IDC_GIF_DST,
    IDC_GIF_BROWSE_SRC,
    IDC_GIF_BROWSE_DST,
    IDC_GIF_WIDTH,
    IDC_GIF_FPS,
    IDC_GIF_START,
    IDC_GIF_CANCEL,
    IDC_GIF_OPEN,
    IDC_GIF_STATUS,
};

// ---------------- 全局状态 ----------------
static AppConfig g_cfg;
static Recorder g_rec;
static std::vector<AudioDeviceInfo> g_sysDevs, g_micDevs;
static HFONT g_font = nullptr, g_fontBold = nullptr;
static HBRUSH g_bgBrush = nullptr, g_editBrush = nullptr;
static double g_dpiScale = 1.0;
static bool g_init = true;
static bool g_regionOpen = false;
static bool g_stopping = false;
static HWND g_hwnd = nullptr;
static HWND g_hud = nullptr;
static HWND g_tip = nullptr;

// 最近一次录制文件 & GIF 导出对话框
static std::wstring g_lastFile;
static HWND g_gifDlg = nullptr;
static GifExporter g_gifJob;
static HWND g_gifSrc = nullptr, g_gifDst = nullptr;
static HWND g_gifWidth = nullptr, g_gifFps = nullptr;
static HWND g_gifStatus = nullptr, g_gifBtnStart = nullptr;
static HWND g_gifBtnCancel = nullptr, g_gifBtnOpen = nullptr;
static int g_gifPct = 0;
static COLORREF g_gifStatusColor = RGB(225, 225, 225);
static RECT g_gifProgRc{};
static bool g_gifRunning = false;

static void StopRecording(); // 前置声明（BeginRecording 中创建 HUD 回调）

struct Ui {
    HWND regionLbl, btnRegion, btnFull;
    HWND chkSys, cmbSys, cmbSysVol;
    HWND chkMic, cmbMic, cmbMicVol;
    HWND cmbFps, cmbQuality, cmbPreset;
    HWND editOut, btnBrowse, btnOpenOut;
    HWND btnFF, lblFF;
    HWND btnStart, btnGif, lblTime, lblStatus, lblFile, chkHotkey;
    std::vector<HWND> configControls;
};
static Ui g_ui;

static int S(int v) { return MulDiv(v, (int)(g_dpiScale * 96), 96); }

// ---------------- 自绘按钮 ----------------
struct BtnStyle {
    COLORREF normal, hover, pressed, text;
    bool accent = false;
    bool danger = false;
    bool hot = false;
    bool down = false;
};

static LRESULT CALLBACK DarkBtnProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    BtnStyle* st = (BtnStyle*)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        bool enabled = IsWindowEnabled(h);
        bool pressed = st && st->down;
        COLORREF bg = RGB(52, 52, 52);
        if (st) {
            if (!enabled) bg = RGB(40, 40, 40);
            else if (pressed) bg = st->pressed;
            else if (st->hot) bg = st->hover;
            else bg = st->normal;
        }
        HBRUSH br = CreateSolidBrush(bg);
        HRGN rgn = CreateRoundRectRgn(0, 0, rc.right + 1, rc.bottom + 1, S(6), S(6));
        FillRgn(hdc, rgn, br);
        DeleteObject(rgn);
        DeleteObject(br);

        wchar_t text[128] = {0};
        GetWindowTextW(h, text, 128);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, enabled && st ? st->text : RGB(130, 130, 130));
        HFONT old = (HFONT)SelectObject(hdc, g_font);
        DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, old);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (st && !st->hot) {
            st->hot = true;
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (st) { st->hot = false; st->down = false; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONDOWN:
        if (st && IsWindowEnabled(h)) {
            st->down = true;
            SetCapture(h);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (st) {
            bool wasDown = st->down;
            st->down = false;
            ReleaseCapture();
            if (wasDown && IsWindowEnabled(h)) {
                RECT rc; GetClientRect(h, &rc);
                if (PtInRect(&rc, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) {
                    SendMessageW(GetParent(h), WM_COMMAND,
                                 MAKEWPARAM(GetDlgCtrlID(h), BN_CLICKED), (LPARAM)h);
                }
            }
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_ENABLE:
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_NCDESTROY:
        delete st;
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static HWND MakeButton(int id, const wchar_t* text, int x, int y, int w, int h,
                       bool accent = false, bool danger = false) {
    HWND b = CreateWindowExW(0, L"DarkButton", text,
                             WS_CHILD | WS_VISIBLE,
                             S(x), S(y), S(w), S(h), g_hwnd, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(nullptr), nullptr);
    BtnStyle* st = new BtnStyle();
    st->accent = accent;
    st->danger = danger;
    if (danger) {
        st->normal = RGB(196, 64, 64);
        st->hover = RGB(214, 80, 80);
        st->pressed = RGB(160, 48, 48);
        st->text = RGB(255, 255, 255);
    } else if (accent) {
        st->normal = RGB(0, 120, 215);
        st->hover = RGB(32, 144, 235);
        st->pressed = RGB(0, 100, 190);
        st->text = RGB(255, 255, 255);
    } else {
        st->normal = RGB(52, 52, 52);
        st->hover = RGB(68, 68, 68);
        st->pressed = RGB(38, 38, 38);
        st->text = RGB(235, 235, 235);
    }
    SetWindowLongPtrW(b, GWLP_USERDATA, (LONG_PTR)st);
    return b;
}

// ---------------- 自绘复选框 ----------------
struct CheckStyle { bool checked = false; bool hover = false; };

static LRESULT CALLBACK DarkCheckProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    CheckStyle* st = (CheckStyle*)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        int box = S(18);
        RECT br{S(2), (rc.bottom - box) / 2, S(2) + box, (rc.bottom + box) / 2};
        HBRUSH bg = CreateSolidBrush(st && st->checked ? RGB(0, 120, 215) : RGB(45, 45, 45));
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(110, 110, 110));
        HBRUSH oldB = (HBRUSH)SelectObject(hdc, bg);
        HPEN oldP = (HPEN)SelectObject(hdc, pen);
        RoundRect(hdc, br.left, br.top, br.right, br.bottom, S(4), S(4));
        SelectObject(hdc, oldB);
        SelectObject(hdc, oldP);
        DeleteObject(bg);
        DeleteObject(pen);

        if (st && st->checked) {
            HPEN cp = CreatePen(PS_SOLID, S(2), RGB(255, 255, 255));
            SelectObject(hdc, cp);
            POINT pts[3] = {
                {br.left + (int)(box * 0.22), br.top + (int)(box * 0.52)},
                {br.left + (int)(box * 0.42), br.top + (int)(box * 0.72)},
                {br.left + (int)(box * 0.80), br.top + (int)(box * 0.30)}
            };
            Polyline(hdc, pts, 3);
            DeleteObject(cp);
        }

        wchar_t text[128] = {0};
        GetWindowTextW(h, text, 128);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(230, 230, 230));
        HFONT oldF = (HFONT)SelectObject(hdc, g_font);
        RECT tr{br.right + S(8), 0, rc.right, rc.bottom};
        DrawTextW(hdc, text, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, oldF);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (st && !st->hover) {
            st->hover = true;
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSELEAVE:
        if (st) { st->hover = false; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONUP:
        if (st && IsWindowEnabled(h)) {
            st->checked = !st->checked;
            InvalidateRect(h, nullptr, FALSE);
            SendMessageW(GetParent(h), WM_COMMAND,
                         MAKEWPARAM(GetDlgCtrlID(h), BN_CLICKED), (LPARAM)h);
        }
        return 0;
    case WM_ENABLE:
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_NCDESTROY:
        delete st;
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static HWND MakeCheck(int id, const wchar_t* text, int x, int y, int w, int h,
                      bool checked) {
    HWND c = CreateWindowExW(0, L"DarkCheck", text,
                             WS_CHILD | WS_VISIBLE,
                             S(x), S(y), S(w), S(h), g_hwnd, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(nullptr), nullptr);
    CheckStyle* st = new CheckStyle();
    st->checked = checked;
    SetWindowLongPtrW(c, GWLP_USERDATA, (LONG_PTR)st);
    return c;
}

// ---------------- 标准控件 ----------------
static HWND MakeLabel(const wchar_t* text, int x, int y, int w, int h,
                      bool bold = false, COLORREF color = RGB(225, 225, 225)) {
    HWND l = CreateWindowExW(0, WC_STATIC, text,
                             WS_CHILD | WS_VISIBLE | SS_LEFT,
                             S(x), S(y), S(w), S(h), g_hwnd, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    SendMessageW(l, WM_SETFONT, (WPARAM)(bold ? g_fontBold : g_font), TRUE);
    SetWindowLongPtrW(l, GWLP_USERDATA, (LONG_PTR)color);
    return l;
}

// 为静态标签注册悬停提示（用于显示被省略的完整路径）
static void RegisterLabelTip(HWND label, const wchar_t* text) {
    if (!label) return;
    if (!g_tip) {
        g_tip = CreateWindowExW(0, TOOLTIPS_CLASS, nullptr,
                                WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                g_hwnd, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (g_tip) {
            SendMessageW(g_tip, TTM_SETTIPBKCOLOR, RGB(45, 45, 45), 0);
            SendMessageW(g_tip, TTM_SETTIPTEXTCOLOR, RGB(235, 235, 235), 0);
            SetWindowPos(g_tip, HWND_TOPMOST, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }
    if (!g_tip) return;

    TOOLINFOW ti{};
    ti.cbSize = sizeof(ti);
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = GetParent(label);
    ti.uId = (UINT_PTR)label;
    ti.lpszText = const_cast<LPWSTR>(text ? text : L"");
    SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
}

static void UpdateLabelTip(HWND label, const wchar_t* text) {
    if (!g_tip || !label) return;
    TOOLINFOW ti{};
    ti.cbSize = sizeof(ti);
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = GetParent(label);
    ti.uId = (UINT_PTR)label;
    ti.lpszText = const_cast<LPWSTR>(text ? text : L"");
    SendMessageW(g_tip, TTM_UPDATETIPTEXTW, 0, (LPARAM)&ti);
}

static HWND MakeCombo(int id, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, WC_COMBOBOX, L"",
                             WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                             S(x), S(y), S(w), S(h * 20), g_hwnd,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}

static HWND MakeEdit(int id, const wchar_t* text, int x, int y, int w, int h) {
    HWND e = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDIT, text,
                             WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                             S(x), S(y), S(w), S(h), g_hwnd,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(e, WM_SETFONT, (WPARAM)g_font, TRUE);
    return e;
}

static void AddComboItems(HWND cmb, const std::vector<std::wstring>& items,
                          int selectIdx) {
    SendMessageW(cmb, CB_RESETCONTENT, 0, 0);
    for (auto& s : items)
        SendMessageW(cmb, CB_ADDSTRING, 0, (LPARAM)s.c_str());
    if (selectIdx >= 0 && selectIdx < (int)items.size())
        SendMessageW(cmb, CB_SETCURSEL, selectIdx, 0);
}

// ---------------- 配置读写 ----------------
static int FindDeviceIndex(const std::vector<AudioDeviceInfo>& devs,
                            const std::wstring& id) {
    if (id.empty()) return 0;
    for (size_t i = 0; i < devs.size(); ++i)
        if (devs[i].id == id) return (int)i;
    return 0;
}

static void SaveConfigFromUi() {
    if (g_init) return;
    wchar_t buf[32] = {0};
    int sel = (int)SendMessageW(g_ui.cmbFps, CB_GETCURSEL, 0, 0);
    if (sel >= 0) {
        SendMessageW(g_ui.cmbFps, CB_GETLBTEXT, sel, (LPARAM)buf);
        g_cfg.fps = _wtoi(buf);
    }
    g_cfg.quality = (int)SendMessageW(g_ui.cmbQuality, CB_GETCURSEL, 0, 0);
    g_cfg.preset = (int)SendMessageW(g_ui.cmbPreset, CB_GETCURSEL, 0, 0);

    wchar_t outBuf[MAX_PATH] = {0};
    GetWindowTextW(g_ui.editOut, outBuf, MAX_PATH);
    g_cfg.outDir = outBuf;

    g_cfg.sysOn = ((CheckStyle*)GetWindowLongPtrW(g_ui.chkSys, GWLP_USERDATA))->checked;
    g_cfg.micOn = ((CheckStyle*)GetWindowLongPtrW(g_ui.chkMic, GWLP_USERDATA))->checked;

    int si = (int)SendMessageW(g_ui.cmbSys, CB_GETCURSEL, 0, 0);
    int mi = (int)SendMessageW(g_ui.cmbMic, CB_GETCURSEL, 0, 0);
    if (si >= 0 && si < (int)g_sysDevs.size()) g_cfg.sysDev = g_sysDevs[si].id;
    if (mi >= 0 && mi < (int)g_micDevs.size()) g_cfg.micDev = g_micDevs[mi].id;

    int sv = (int)SendMessageW(g_ui.cmbSysVol, CB_GETCURSEL, 0, 0);
    int mv = (int)SendMessageW(g_ui.cmbMicVol, CB_GETCURSEL, 0, 0);
    static const int vols[] = {0, 25, 50, 75, 100};
    if (sv >= 0) g_cfg.sysVol = vols[sv];
    if (mv >= 0) g_cfg.micVol = vols[mv];

    g_cfg.hotkeys = ((CheckStyle*)GetWindowLongPtrW(g_ui.chkHotkey, GWLP_USERDATA))->checked;
    cfg::Save(g_cfg);
}

static void RefreshRegionLabel() {
    if (g_cfg.useRegion &&
        g_cfg.region.right > g_cfg.region.left &&
        g_cfg.region.bottom > g_cfg.region.top) {
        wchar_t b[128];
        swprintf_s(b, L"已选区域：(%d,%d)  %d × %d",
                   g_cfg.region.left, g_cfg.region.top,
                   g_cfg.region.right - g_cfg.region.left,
                   g_cfg.region.bottom - g_cfg.region.top);
        SetWindowTextW(g_ui.regionLbl, b);
    } else {
        SetWindowTextW(g_ui.regionLbl, L"未选择区域（开始时框选，或直接全屏录制）");
    }
}

static void SetRecordingUi(bool recording) {
    if (!recording && g_hud) {
        DestroyRecordHud(g_hud);
        g_hud = nullptr;
    }
    for (HWND h : g_ui.configControls) EnableWindow(h, !recording);
    EnableWindow(g_ui.btnStart, TRUE);
    if (recording) {
        SetWindowTextW(g_ui.btnStart, L"■ 停止录制");
        // 切换为红色危险样式
        BtnStyle* st = (BtnStyle*)GetWindowLongPtrW(g_ui.btnStart, GWLP_USERDATA);
        if (st) {
            st->danger = true; st->accent = false;
            st->normal = RGB(196, 64, 64);
            st->hover = RGB(214, 80, 80);
            st->pressed = RGB(160, 48, 48);
            InvalidateRect(g_ui.btnStart, nullptr, TRUE);
        }
        SetWindowTextW(g_ui.lblStatus, L"录制中…");
    } else {
        SetWindowTextW(g_ui.btnStart, L"● 开始录制");
        BtnStyle* st = (BtnStyle*)GetWindowLongPtrW(g_ui.btnStart, GWLP_USERDATA);
        if (st) {
            st->danger = false; st->accent = true;
            st->normal = RGB(0, 120, 215);
            st->hover = RGB(32, 144, 235);
            st->pressed = RGB(0, 100, 190);
            InvalidateRect(g_ui.btnStart, nullptr, TRUE);
        }
        SetWindowTextW(g_ui.lblTime, L"00:00:00");
    }
}

// ---------------- 目录选择 ----------------
static bool BrowseFolder(HWND owner, std::wstring& path) {
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL,
                               IID_PPV_ARGS(&dlg))))
        return false;
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    dlg->SetTitle(L"选择输出目录");
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dlg->GetResult(&item)) && item) {
            PWSTR p = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                path = p;
                CoTaskMemFree(p);
                ok = true;
            }
            item->Release();
        }
    }
    dlg->Release();
    return ok;
}

// ---------------- ffmpeg 下载 ----------------
static void DownloadFfmpeg(HWND hwnd) {
    SetWindowTextW(g_ui.lblFF, L"正在下载 ffmpeg，请稍候…");
    std::thread([hwnd]() {
        std::wstring zip = util::ExeDir() + L"\\ffmpeg.zip";
        std::wstring extractDir = util::ExeDir() + L"\\ffmpeg_dl";
        std::wstring url = L"https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip";

        HRESULT hr = URLDownloadToFileW(nullptr, url.c_str(), zip.c_str(), 0, nullptr);
        if (FAILED(hr)) {
            PostMessageW(hwnd, WM_APP_FF_DONE, 1, 0);
            return;
        }
        CreateDirectoryW(extractDir.c_str(), nullptr);
        std::wstring tarCmd = L"tar -xf \"" + zip + L"\" -C \"" + extractDir + L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        std::vector<wchar_t> buf(tarCmd.begin(), tarCmd.end());
        buf.push_back(0);
        if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 120000);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }

        // 递归查找 ffmpeg.exe
        std::wstring found;
        std::function<void(const std::wstring&)> walk = [&](const std::wstring& dir) {
            if (!found.empty()) return;
            WIN32_FIND_DATAW fd;
            HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) return;
            do {
                if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
                    continue;
                std::wstring full = dir + L"\\" + fd.cFileName;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    walk(full);
                } else if (_wcsicmp(fd.cFileName, L"ffmpeg.exe") == 0) {
                    found = full;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        };
        walk(extractDir);

        if (!found.empty()) {
            std::wstring dst = util::ExeDir() + L"\\ffmpeg.exe";
            CopyFileW(found.c_str(), dst.c_str(), FALSE);
            DeleteFileW(zip.c_str());
        }
        PostMessageW(hwnd, WM_APP_FF_DONE, found.empty() ? 1 : 0, 0);
    }).detach();
}

// ---------------- 开始/停止 ----------------
static void BeginRecording(bool fullScreen) {
    if (g_rec.IsRunning()) return;

    RECT region{};
    if (fullScreen) {
        region = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    } else {
        // 每次点“框选区域并录制”都重新选择
        g_regionOpen = true;
        bool ok = SelectRegion(g_hwnd, region);
        g_regionOpen = false;
        if (!ok) return;
        g_cfg.region = region;
        g_cfg.useRegion = true;
        cfg::Save(g_cfg);
        RefreshRegionLabel();
    }

    SaveConfigFromUi();

    RecordParams p;
    p.region = region;
    p.fps = g_cfg.fps;
    static const int crfs[] = {18, 23, 28};
    p.crf = crfs[g_cfg.quality < 3 ? g_cfg.quality : 2];
    static const wchar_t* presets[] = {L"ultrafast", L"veryfast", L"fast", L"medium"};
    p.preset = presets[g_cfg.preset < 4 ? g_cfg.preset : 0];

    std::wstring dir = g_cfg.outDir;
    if (dir.empty()) dir = util::DefaultOutDir();
    CreateDirectoryW(dir.c_str(), nullptr);
    p.outFile = dir + L"\\rec_" + util::Timestamp() + L".mp4";

    p.hasSys = g_cfg.sysOn && !g_cfg.sysDev.empty();
    p.hasMic = g_cfg.micOn && !g_cfg.micDev.empty();
    p.sysDev = g_cfg.sysDev;
    p.micDev = g_cfg.micDev;
    p.sysVol = g_cfg.sysVol / 100.0;
    p.micVol = g_cfg.micVol / 100.0;

    std::wstring ff = util::FindFfmpeg(g_cfg.ffmpegPath);
    if (ff.empty()) {
        int r = MessageBoxW(g_hwnd,
            L"未找到 ffmpeg.exe。\n\n点「是」自动下载（约 80MB，来自 gyan.dev）；\n"
            L"点「否」手动选择已有的 ffmpeg.exe。",
            L"缺少 ffmpeg", MB_YESNO | MB_ICONQUESTION);
        if (r == IDYES) {
            DownloadFfmpeg(g_hwnd);
            return;
        } else {
            wchar_t path[MAX_PATH] = {0};
            OPENFILENAMEW ofn{sizeof(ofn)};
            ofn.hwndOwner = g_hwnd;
            ofn.lpstrFilter = L"ffmpeg.exe\0ffmpeg.exe\0所有文件\0*.*\0";
            ofn.lpstrFile = path;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
            if (GetOpenFileNameW(&ofn)) {
                g_cfg.ffmpegPath = path;
                cfg::Save(g_cfg);
                ff = path;
            } else {
                return;
            }
        }
    }

    // ffmpeg 启动与音频管道连接可能耗时数百毫秒，先刷新状态避免界面假死观感
    SetWindowTextW(g_ui.lblStatus, L"正在启动录制…");
    SetWindowTextW(g_ui.lblFile, L"");
    UpdateLabelTip(g_ui.lblFile, L"");
    UpdateWindow(g_hwnd);

    std::wstring err;
    if (!g_rec.Start(p, ff, err)) {
        SetWindowTextW(g_ui.lblStatus, L"就绪");
        MessageBoxW(g_hwnd, err.c_str(), L"录制失败", MB_OK | MB_ICONERROR);
        return;
    }

    g_stopping = false;
    SetRecordingUi(true);
    SetTimer(g_hwnd, IDC_TIMER, 500, nullptr);

    // 录制中：选区外侧边框 + 计时/停止条（点击穿透，不会被录进画面）
    if (g_hud) DestroyRecordHud(g_hud);
    g_hud = CreateRecordHud(g_hwnd, p.region, GetTickCount64(),
                            []() { StopRecording(); });
}

struct StoppedInfo {
    std::wstring file;
    DWORD64 ms = 0;
};

static void StopRecording() {
    if (!g_rec.IsRunning() || g_stopping) return;
    g_stopping = true;
    KillTimer(g_hwnd, IDC_TIMER);
    std::wstring file = g_rec.OutputFile();
    DWORD64 ms = g_rec.ElapsedMs();

    SetWindowTextW(g_ui.lblStatus, L"正在停止并保存…");
    EnableWindow(g_ui.btnStart, FALSE);

    // 停止（等待 ffmpeg 写完 MP4 索引）放后台线程，避免界面“未响应”
    std::thread([file, ms]() {
        g_rec.Stop();
        auto* info = new StoppedInfo{file, ms};
        PostMessageW(g_hwnd, WM_APP_REC_STOPPED, 0, (LPARAM)info);
    }).detach();
}

// ---------------- 热键 ----------------
static void RegisterHotkeys() {
    UnregisterHotKey(g_hwnd, 1);
    UnregisterHotKey(g_hwnd, 2);
    UnregisterHotKey(g_hwnd, 3);
    if (!g_cfg.hotkeys) return;
    RegisterHotKey(g_hwnd, 1, MOD_CONTROL | MOD_SHIFT, 'R');
    RegisterHotKey(g_hwnd, 2, MOD_CONTROL | MOD_SHIFT, 'F');
    RegisterHotKey(g_hwnd, 3, MOD_CONTROL | MOD_SHIFT, 'S');
}

// ---------------- GIF 导出对话框 ----------------
static std::wstring g_gifInitSrc, g_gifInitDst;
static std::wstring g_gifLastDst;

static HWND GifLabel(HWND p, const wchar_t* t, int x, int y, int w, int h,
                     bool bold = false, COLORREF c = RGB(225, 225, 225)) {
    HWND l = CreateWindowExW(0, WC_STATIC, t,
                             WS_CHILD | WS_VISIBLE | SS_LEFT,
                             S(x), S(y), S(w), S(h), p, nullptr,
                             GetModuleHandleW(nullptr), nullptr);
    SendMessageW(l, WM_SETFONT, (WPARAM)(bold ? g_fontBold : g_font), TRUE);
    SetWindowLongPtrW(l, GWLP_USERDATA, (LONG_PTR)c);
    return l;
}

static HWND GifEdit(HWND p, int id, const wchar_t* t, int x, int y, int w, int h) {
    HWND e = CreateWindowExW(WS_EX_CLIENTEDGE, WC_EDIT, t,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                             S(x), S(y), S(w), S(h), p, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(nullptr), nullptr);
    SendMessageW(e, WM_SETFONT, (WPARAM)g_font, TRUE);
    return e;
}

static HWND GifCombo(HWND p, int id, int x, int y, int w, int h) {
    HWND c = CreateWindowExW(0, WC_COMBOBOX, L"",
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                             CBS_DROPDOWNLIST | WS_VSCROLL,
                             S(x), S(y), S(w), S(h * 20), p,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(c, WM_SETFONT, (WPARAM)g_font, TRUE);
    return c;
}

static HWND GifButton(HWND p, int id, const wchar_t* t, int x, int y, int w, int h,
                      bool accent = false) {
    HWND b = CreateWindowExW(0, L"DarkButton", t,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                             S(x), S(y), S(w), S(h), p, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(nullptr), nullptr);
    BtnStyle* st = new BtnStyle();
    st->accent = accent;
    if (accent) {
        st->normal = RGB(0, 120, 215);
        st->hover = RGB(32, 144, 235);
        st->pressed = RGB(0, 100, 190);
        st->text = RGB(255, 255, 255);
    } else {
        st->normal = RGB(52, 52, 52);
        st->hover = RGB(68, 68, 68);
        st->pressed = RGB(38, 38, 38);
        st->text = RGB(235, 235, 235);
    }
    SetWindowLongPtrW(b, GWLP_USERDATA, (LONG_PTR)st);
    return b;
}

static bool GifPickVideo(HWND owner, std::wstring& path) {
    wchar_t buf[MAX_PATH] = {0};
    OPENFILENAMEW ofn{sizeof(ofn)};
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"视频文件\0*.mp4;*.mkv;*.avi;*.mov;*.wmv;*.flv;*.webm\0所有文件\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (GetOpenFileNameW(&ofn)) { path = buf; return true; }
    return false;
}

static bool GifPickSave(HWND owner, std::wstring& path) {
    wchar_t buf[MAX_PATH] = {0};
    OPENFILENAMEW ofn{sizeof(ofn)};
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"GIF 图片\0*.gif\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"gif";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (GetSaveFileNameW(&ofn)) { path = buf; return true; }
    return false;
}

static std::wstring LatestVideoInDir(const std::wstring& dir) {
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*.mp4").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return L"";
    std::wstring best;
    FILETIME bestT{};
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if (CompareFileTime(&fd.ftLastWriteTime, &bestT) > 0) {
            bestT = fd.ftLastWriteTime;
            best = dir + L"\\" + fd.cFileName;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return best;
}

static std::wstring DefaultGifOut(const std::wstring& src) {
    size_t dot = src.find_last_of(L'.');
    size_t slash = src.find_last_of(L"\\/");
    if (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash))
        return src.substr(0, dot) + L".gif";
    return src + L".gif";
}

static std::wstring GifGetText(HWND e) {
    wchar_t buf[MAX_PATH] = {0};
    GetWindowTextW(e, buf, MAX_PATH);
    return buf;
}

static void GifSetRunningUi(bool running) {
    g_gifRunning = running;
    EnableWindow(g_gifSrc, !running);
    EnableWindow(g_gifDst, !running);
    EnableWindow(GetDlgItem(g_gifDlg, IDC_GIF_BROWSE_SRC), !running);
    EnableWindow(GetDlgItem(g_gifDlg, IDC_GIF_BROWSE_DST), !running);
    EnableWindow(g_gifWidth, !running);
    EnableWindow(g_gifFps, !running);
    EnableWindow(g_gifBtnStart, !running);
    EnableWindow(g_gifBtnCancel, running);
    if (!running) EnableWindow(g_gifBtnOpen, !g_gifLastDst.empty());
}

static LRESULT CALLBACK GifDlgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        int x = 20, w = 540, y = 16;
        GifLabel(hwnd, L"导出 GIF（调色板优化，适合短视频 / 表情包）",
                 x, y, w, 26, true, RGB(0, 150, 255));
        y += 32;

        GifLabel(hwnd, L"源视频", x, y, 120, 24);
        y += 26;
        g_gifSrc = GifEdit(hwnd, IDC_GIF_SRC, g_gifInitSrc.c_str(), x, y, 420, 30);
        GifButton(hwnd, IDC_GIF_BROWSE_SRC, L"浏览…", x + 432, y - 1, 108, 32);
        y += 40;

        GifLabel(hwnd, L"输出 GIF", x, y, 120, 24);
        y += 26;
        g_gifDst = GifEdit(hwnd, IDC_GIF_DST, g_gifInitDst.c_str(), x, y, 420, 30);
        GifButton(hwnd, IDC_GIF_BROWSE_DST, L"另存…", x + 432, y - 1, 108, 32);
        y += 42;

        GifLabel(hwnd, L"宽度", x, y + 3, 44, 26);
        g_gifWidth = GifCombo(hwnd, IDC_GIF_WIDTH, x + 48, y, 150, 30);
        AddComboItems(g_gifWidth,
                      {L"原始宽度", L"320 px", L"480 px", L"640 px", L"800 px"},
                      g_cfg.gifWidth == 0 ? 0 :
                      g_cfg.gifWidth == 320 ? 1 :
                      g_cfg.gifWidth == 640 ? 3 :
                      g_cfg.gifWidth == 800 ? 4 : 2);

        GifLabel(hwnd, L"帧率", x + 214, y + 3, 44, 26);
        g_gifFps = GifCombo(hwnd, IDC_GIF_FPS, x + 258, y, 120, 30);
        AddComboItems(g_gifFps, {L"10 fps", L"12 fps", L"15 fps", L"20 fps"},
                      g_cfg.gifFps == 10 ? 0 : g_cfg.gifFps == 12 ? 1 :
                      g_cfg.gifFps == 20 ? 3 : 2);
        y += 46;

        g_gifProgRc = {x, y, x + w, y + 16};
        y += 26;
        g_gifStatus = GifLabel(hwnd, L"选择源视频后点击“开始导出”。",
                               x, y, w, 24, false, RGB(180, 180, 180));
        y += 32;

        g_gifBtnStart = GifButton(hwnd, IDC_GIF_START, L"开始导出", x, y, 150, 44, true);
        g_gifBtnCancel = GifButton(hwnd, IDC_GIF_CANCEL, L"取消", x + 164, y, 120, 44);
        g_gifBtnOpen = GifButton(hwnd, IDC_GIF_OPEN, L"打开所在文件夹", x + 298, y, 172, 44);

        EnableWindow(g_gifBtnCancel, FALSE);
        EnableWindow(g_gifBtnOpen, FALSE);

        SendMessageW(hwnd, DM_SETDEFID, IDC_GIF_START, 0);
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        int code = HIWORD(wp);
        if (code != BN_CLICKED) break;

        if (id == IDC_GIF_BROWSE_SRC) {
            std::wstring oldSrc = GifGetText(g_gifSrc);
            std::wstring picked;
            if (GifPickVideo(hwnd, picked)) {
                SetWindowTextW(g_gifSrc, picked.c_str());
                std::wstring curDst = GifGetText(g_gifDst);
                if (curDst.empty() ||
                    _wcsicmp(curDst.c_str(), DefaultGifOut(oldSrc).c_str()) == 0) {
                    SetWindowTextW(g_gifDst, DefaultGifOut(picked).c_str());
                }
            }
        } else if (id == IDC_GIF_BROWSE_DST) {
            std::wstring picked;
            if (GifPickSave(hwnd, picked))
                SetWindowTextW(g_gifDst, picked.c_str());
        } else if (id == IDC_GIF_START) {
            if (g_gifRunning) return 0;

            std::wstring src = GifGetText(g_gifSrc);
            std::wstring dst = GifGetText(g_gifDst);
            if (src.empty() || !util::FileExists(src)) {
                MessageBoxW(hwnd, L"请选择存在的源视频文件。", L"提示", MB_OK | MB_ICONWARNING);
                return 0;
            }
            if (dst.empty()) {
                MessageBoxW(hwnd, L"请指定输出 GIF 路径。", L"提示", MB_OK | MB_ICONWARNING);
                return 0;
            }
            std::wstring ff = util::FindFfmpeg(g_cfg.ffmpegPath);
            if (ff.empty()) {
                MessageBoxW(hwnd,
                            L"未找到 ffmpeg.exe。\n\n请先在主界面点击“下载/选择 ffmpeg”。",
                            L"缺少 ffmpeg", MB_OK | MB_ICONWARNING);
                return 0;
            }

            static const int widths[] = {0, 320, 480, 640, 800};
            static const int fpss[] = {10, 12, 15, 20};
            int wi = (int)SendMessageW(g_gifWidth, CB_GETCURSEL, 0, 0);
            int fi = (int)SendMessageW(g_gifFps, CB_GETCURSEL, 0, 0);
            g_cfg.gifWidth = widths[wi >= 0 ? wi : 2];
            g_cfg.gifFps = fpss[fi >= 0 ? fi : 2];
            cfg::Save(g_cfg);

            GifOptions opt;
            opt.ffmpeg = ff;
            opt.src = src;
            opt.dst = dst;
            opt.width = g_cfg.gifWidth;
            opt.fps = g_cfg.gifFps;

            g_gifLastDst.clear();
            g_gifPct = 0;
            g_gifStatusColor = RGB(120, 200, 255);
            SetWindowTextW(g_gifStatus, L"正在导出…");
            InvalidateRect(hwnd, &g_gifProgRc, FALSE);
            GifSetRunningUi(true);

            g_gifJob.Start(hwnd, opt);
        } else if (id == IDC_GIF_CANCEL) {
            if (g_gifRunning) {
                g_gifJob.Cancel();
                SetWindowTextW(g_gifStatus, L"正在取消…");
                EnableWindow(g_gifBtnCancel, FALSE);
            }
        } else if (id == IDC_GIF_OPEN) {
            if (!g_gifLastDst.empty()) {
                std::wstring param = L"/select,\"" + g_gifLastDst + L"\"";
                ShellExecuteW(hwnd, L"open", L"explorer.exe", param.c_str(),
                              nullptr, SW_SHOWNORMAL);
            }
        }
        return 0;
    }

    case WM_APP_GIF_PROGRESS: {
        auto* s = (std::wstring*)lp;
        g_gifPct = (int)wp;
        if (s) {
            SetWindowTextW(g_gifStatus, s->c_str());
            delete s;
        }
        InvalidateRect(hwnd, &g_gifProgRc, FALSE);
        return 0;
    }

    case WM_APP_GIF_DONE: {
        auto* r = (GifResult*)lp;
        GifSetRunningUi(false);
        g_gifPct = r && r->ok ? 100 : 0;

        if (r && r->ok) {
            g_gifLastDst = r->dst;
            g_gifStatusColor = RGB(120, 220, 140);
            std::wstring name = r->dst;
            size_t slash = name.find_last_of(L"\\/");
            if (slash != std::wstring::npos) name = name.substr(slash + 1);
            SetWindowTextW(g_gifStatus,
                           (L"导出完成：" + name).c_str());
            EnableWindow(g_gifBtnOpen, TRUE);
        } else if (r && r->canceled) {
            g_gifStatusColor = RGB(180, 180, 180);
            SetWindowTextW(g_gifStatus, L"已取消导出。");
        } else {
            g_gifStatusColor = RGB(240, 110, 110);
            SetWindowTextW(g_gifStatus, L"导出失败，详情见弹窗。");
            if (r) MessageBoxW(hwnd, r->message.c_str(), L"GIF 导出失败",
                               MB_OK | MB_ICONERROR);
        }
        InvalidateRect(hwnd, &g_gifProgRc, FALSE);
        delete r;
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT tr = g_gifProgRc;
        HBRUSH track = CreateSolidBrush(RGB(45, 45, 45));
        HRGN rgn = CreateRoundRectRgn(tr.left, tr.top, tr.right + 1, tr.bottom + 1,
                                     S(8), S(8));
        FillRgn(hdc, rgn, track);
        DeleteObject(rgn);
        DeleteObject(track);

        if (g_gifPct > 0) {
            RECT fr = tr;
            fr.right = tr.left + (tr.right - tr.left) * g_gifPct / 100;
            if (fr.right > fr.left) {
                HBRUSH fill = CreateSolidBrush(RGB(0, 120, 215));
                HRGN frgn = CreateRoundRectRgn(fr.left, fr.top, fr.right + 1,
                                              fr.bottom + 1, S(8), S(8));
                FillRgn(hdc, frgn, fill);
                DeleteObject(frgn);
                DeleteObject(fill);
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wp;
        SetBkMode(hdc, TRANSPARENT);
        COLORREF c = (COLORREF)GetWindowLongPtrW((HWND)lp, GWLP_USERDATA);
        if ((HWND)lp == g_gifStatus) c = g_gifStatusColor;
        if (c == 0) c = RGB(225, 225, 225);
        SetTextColor(hdc, c);
        return (LRESULT)g_bgBrush;
    }
    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, RGB(235, 235, 235));
        SetBkColor(hdc, RGB(45, 45, 45));
        return (LRESULT)g_editBrush;
    }

    case WM_CLOSE:
        if (g_gifRunning) {
            if (MessageBoxW(hwnd, L"正在导出 GIF，确定取消并关闭吗？",
                            L"确认", MB_YESNO | MB_ICONQUESTION) != IDYES)
                return 0;
            g_gifJob.CancelAndJoin();
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        g_gifJob.CancelAndJoin();
        g_gifDlg = nullptr;
        EnableWindow(g_hwnd, TRUE);
        SetForegroundWindow(g_hwnd);
        RegisterHotkeys();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void OpenGifDialog() {
    if (g_gifDlg) {
        SetForegroundWindow(g_gifDlg);
        return;
    }

    std::wstring src;
    if (!g_lastFile.empty() && util::FileExists(g_lastFile))
        src = g_lastFile;
    else
        src = LatestVideoInDir(g_cfg.outDir);

    g_gifInitSrc = src;
    g_gifInitDst = src.empty() ? L"" : DefaultGifOut(src);
    g_gifLastDst.clear();
    g_gifPct = 0;
    g_gifStatusColor = RGB(180, 180, 180);

    int W = S(600), H = S(452);
    int sx = (GetSystemMetrics(SM_CXSCREEN) - W) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - H) / 3;

    g_gifDlg = CreateWindowExW(WS_EX_DLGMODALFRAME, L"ScreenRecGifDlg",
                               L"导出 GIF",
                               WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX,
                               sx, sy, W, H, g_hwnd, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    if (!g_gifDlg) return;

    EnableWindow(g_hwnd, FALSE);
    // 导出期间关闭全局热键，避免误触停止/框选
    UnregisterHotKey(g_hwnd, 1);
    UnregisterHotKey(g_hwnd, 2);
    UnregisterHotKey(g_hwnd, 3);

    ShowWindow(g_gifDlg, SW_SHOW);
    UpdateWindow(g_gifDlg);
    SetForegroundWindow(g_gifDlg);
}

// ---------------- 主窗口过程 ----------------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = hwnd;
        g_font = CreateFontW(S(20), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                             L"Microsoft YaHei UI");
        g_fontBold = CreateFontW(S(20), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                                 L"Microsoft YaHei UI");
        g_bgBrush = CreateSolidBrush(RGB(30, 30, 30));
        g_editBrush = CreateSolidBrush(RGB(45, 45, 45));

        int x = 20, w = 520, y = 18;

        MakeLabel(L"录制区域", x, y, 200, 26, true, RGB(0, 150, 255));
        y += 30;
        g_ui.regionLbl = MakeLabel(L"", x, y, w, 26);
        y += 30;
        g_ui.btnRegion = MakeButton(IDC_BTN_REGION, L"框选区域并录制", x, y, 252, 40, true);
        g_ui.btnFull = MakeButton(IDC_BTN_FULL, L"全屏录制", x + 268, y, 252, 40);
        y += 52;

        MakeLabel(L"音频", x, y, 200, 26, true, RGB(0, 150, 255));
        y += 30;
        g_ui.chkSys = MakeCheck(IDC_CHK_SYS, L"系统声音", x, y, 104, 30, g_cfg.sysOn);
        g_ui.cmbSys = MakeCombo(IDC_CMB_SYS, x + 112, y - 3, 284, 30);
        g_ui.cmbSysVol = MakeCombo(IDC_CMB_SYSVOL, x + 404, y - 3, 116, 30);
        y += 40;
        g_ui.chkMic = MakeCheck(IDC_CHK_MIC, L"麦克风", x, y, 104, 30, g_cfg.micOn);
        g_ui.cmbMic = MakeCombo(IDC_CMB_MIC, x + 112, y - 3, 284, 30);
        g_ui.cmbMicVol = MakeCombo(IDC_CMB_MICVOL, x + 404, y - 3, 116, 30);
        y += 46;

        MakeLabel(L"视频", x, y, 200, 26, true, RGB(0, 150, 255));
        y += 30;
        MakeLabel(L"帧率", x, y + 3, 44, 26);
        g_ui.cmbFps = MakeCombo(IDC_CMB_FPS, x + 48, y, 84, 30);
        MakeLabel(L"画质", x + 144, y + 3, 44, 26);
        g_ui.cmbQuality = MakeCombo(IDC_CMB_QUALITY, x + 192, y, 118, 30);
        MakeLabel(L"编码", x + 322, y + 3, 44, 26);
        g_ui.cmbPreset = MakeCombo(IDC_CMB_PRESET, x + 370, y, 150, 30);
        y += 42;

        MakeLabel(L"输出目录", x, y, 200, 26, true, RGB(0, 150, 255));
        y += 30;
        g_ui.editOut = MakeEdit(IDC_EDIT_OUT, g_cfg.outDir.c_str(), x, y, 384, 30);
        g_ui.btnBrowse = MakeButton(IDC_BTN_BROWSE, L"浏览…", x + 392, y - 1, 128, 32);
        y += 40;
        g_ui.btnOpenOut = MakeButton(IDC_BTN_OPENOUT, L"打开输出文件夹", x, y, 176, 34);
        g_ui.btnFF = MakeButton(IDC_BTN_FF, L"下载/选择 ffmpeg", x + 188, y, 184, 34);
        g_ui.lblFF = MakeLabel(L"", x + 384, y + 6, 136, 26);
        y += 48;

        g_ui.btnStart = MakeButton(IDC_BTN_START, L"● 开始录制", x, y, 352, 54, true);
        g_ui.btnGif = MakeButton(IDC_BTN_GIF, L"导出 GIF", x + 364, y, 156, 54);
        y += 64;
        g_ui.lblTime = MakeLabel(L"00:00:00", x, y, 110, 28, true, RGB(120, 200, 255));
        g_ui.lblStatus = MakeLabel(L"就绪", x + 120, y + 4, 400, 26);
        y += 34;
        // 保存路径单独一行：路径感知省略号（保留末尾文件名），悬停显示完整路径
        g_ui.lblFile = MakeLabel(L"", x, y, w, 24, false, RGB(150, 150, 150));
        LONG_PTR fileStyle = GetWindowLongPtrW(g_ui.lblFile, GWL_STYLE);
        SetWindowLongPtrW(g_ui.lblFile, GWL_STYLE, fileStyle | SS_PATHELLIPSIS);
        RegisterLabelTip(g_ui.lblFile, L"");
        y += 32;
        g_ui.chkHotkey = MakeCheck(IDC_CHK_HOTKEY,
            L"全局热键：Ctrl+Shift+R 框选 · F 全屏 · S 停止",
            x, y, w, 30, g_cfg.hotkeys);

        g_ui.configControls = {
            g_ui.btnRegion, g_ui.btnFull, g_ui.chkSys, g_ui.cmbSys,
            g_ui.cmbSysVol, g_ui.chkMic, g_ui.cmbMic, g_ui.cmbMicVol,
            g_ui.cmbFps, g_ui.cmbQuality, g_ui.cmbPreset, g_ui.editOut,
            g_ui.btnBrowse, g_ui.btnOpenOut, g_ui.btnFF, g_ui.chkHotkey,
            g_ui.btnGif
        };

        // 音频设备
        g_sysDevs = EnumAudioDevices(true);
        g_micDevs = EnumAudioDevices(false);
        std::vector<std::wstring> sysNames, micNames, volNames;
        for (auto& d : g_sysDevs) sysNames.push_back(d.name);
        for (auto& d : g_micDevs) micNames.push_back(d.name);
        for (int v : {0, 25, 50, 75, 100}) volNames.push_back(std::to_wstring(v) + L"%");
        AddComboItems(g_ui.cmbSys, sysNames, FindDeviceIndex(g_sysDevs, g_cfg.sysDev));
        AddComboItems(g_ui.cmbMic, micNames, FindDeviceIndex(g_micDevs, g_cfg.micDev));
        int svIdx = 2, mvIdx = 2;
        static const int vols[] = {0, 25, 50, 75, 100};
        for (int i = 0; i < 5; ++i) {
            if (vols[i] == g_cfg.sysVol) svIdx = i;
            if (vols[i] == g_cfg.micVol) mvIdx = i;
        }
        AddComboItems(g_ui.cmbSysVol, volNames, svIdx);
        AddComboItems(g_ui.cmbMicVol, volNames, mvIdx);

        // 视频参数
        AddComboItems(g_ui.cmbFps, {L"15 fps", L"24 fps", L"30 fps", L"60 fps"},
                      g_cfg.fps == 15 ? 0 : g_cfg.fps == 24 ? 1 : g_cfg.fps == 60 ? 3 : 2);
        AddComboItems(g_ui.cmbQuality, {L"高 CRF18", L"中 CRF23", L"低 CRF28"},
                      g_cfg.quality);
        AddComboItems(g_ui.cmbPreset, {L"最快 ultrafast", L"很快 veryfast",
                                       L"快 fast", L"中等 medium"}, g_cfg.preset);

        // 音频控件启用状态
        EnableWindow(g_ui.cmbSys, g_cfg.sysOn);
        EnableWindow(g_ui.cmbSysVol, g_cfg.sysOn);
        EnableWindow(g_ui.cmbMic, g_cfg.micOn);
        EnableWindow(g_ui.cmbMicVol, g_cfg.micOn);

        RefreshRegionLabel();

        std::wstring ff = util::FindFfmpeg(g_cfg.ffmpegPath);
        SetWindowTextW(g_ui.lblFF, ff.empty() ? L"未找到" : L"已就绪");

        RegisterHotkeys();
        g_init = false;
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        int code = HIWORD(wp);
        if (code == BN_CLICKED) {
            switch (id) {
            case IDC_BTN_REGION: BeginRecording(false); break;
            case IDC_BTN_FULL: BeginRecording(true); break;
            case IDC_BTN_START:
                if (g_rec.IsRunning()) StopRecording();
                else BeginRecording(false);
                break;
            case IDC_BTN_GIF:
                OpenGifDialog();
                break;
            case IDC_BTN_BROWSE: {
                std::wstring dir;
                if (BrowseFolder(hwnd, dir)) {
                    SetWindowTextW(g_ui.editOut, dir.c_str());
                    SaveConfigFromUi();
                }
                break;
            }
            case IDC_BTN_OPENOUT: {
                wchar_t buf[MAX_PATH] = {0};
                GetWindowTextW(g_ui.editOut, buf, MAX_PATH);
                if (buf[0]) ShellExecuteW(hwnd, L"explore", buf, nullptr, nullptr, SW_SHOWNORMAL);
                break;
            }
            case IDC_BTN_FF: {
                wchar_t path[MAX_PATH] = {0};
                OPENFILENAMEW ofn{sizeof(ofn)};
                ofn.hwndOwner = hwnd;
                ofn.lpstrFilter = L"ffmpeg.exe\0ffmpeg.exe\0所有文件\0*.*\0";
                ofn.lpstrFile = path;
                ofn.nMaxFile = MAX_PATH;
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
                if (GetOpenFileNameW(&ofn)) {
                    g_cfg.ffmpegPath = path;
                    cfg::Save(g_cfg);
                    SetWindowTextW(g_ui.lblFF, L"已就绪");
                }
                break;
            }
            case IDC_CHK_SYS: {
                bool on = ((CheckStyle*)GetWindowLongPtrW(g_ui.chkSys, GWLP_USERDATA))->checked;
                EnableWindow(g_ui.cmbSys, on);
                EnableWindow(g_ui.cmbSysVol, on);
                SaveConfigFromUi();
                break;
            }
            case IDC_CHK_MIC: {
                bool on = ((CheckStyle*)GetWindowLongPtrW(g_ui.chkMic, GWLP_USERDATA))->checked;
                EnableWindow(g_ui.cmbMic, on);
                EnableWindow(g_ui.cmbMicVol, on);
                SaveConfigFromUi();
                break;
            }
            case IDC_CHK_HOTKEY:
                SaveConfigFromUi();
                RegisterHotkeys();
                break;
            }
        } else if (code == CBN_SELCHANGE || code == EN_CHANGE) {
            SaveConfigFromUi();
        }
        return 0;
    }

    case WM_TIMER:
        if (wp == IDC_TIMER) {
            if (g_stopping) return 0;
            if (g_rec.IsRunning()) {
                SetWindowTextW(g_ui.lblTime,
                               util::FormatDuration((DWORD)g_rec.ElapsedMs()).c_str());
                DWORD ec = 0;
                if (g_rec.HasExited(&ec)) {
                    KillTimer(hwnd, IDC_TIMER);
                    std::wstring log = util::ReadFileTail(g_rec.LogFile());
                    g_rec.Stop();
                    SetRecordingUi(false);
                    SetWindowTextW(g_ui.lblStatus, L"录制异常退出");
                    MessageBoxW(hwnd,
                        (L"ffmpeg 异常退出（码 " + std::to_wstring(ec) + L"）。\n\n" + log).c_str(),
                        L"录制错误", MB_OK | MB_ICONERROR);
                }
            }
        }
        return 0;

    case WM_HOTKEY:
        if (g_regionOpen) return 0;
        if (wp == 1) BeginRecording(false);
        else if (wp == 2) BeginRecording(true);
        else if (wp == 3) StopRecording();
        return 0;

    case WM_APP_FF_DONE:
        if (wp == 0) {
            std::wstring ff = util::FindFfmpeg(L"");
            if (!ff.empty()) {
                g_cfg.ffmpegPath = ff;
                cfg::Save(g_cfg);
                SetWindowTextW(g_ui.lblFF, L"已就绪");
                MessageBoxW(hwnd, L"ffmpeg 下载完成，可以开始录制。", L"完成", MB_OK);
            } else {
                SetWindowTextW(g_ui.lblFF, L"下载失败");
                MessageBoxW(hwnd, L"自动下载失败，请手动选择 ffmpeg.exe。", L"提示", MB_OK);
            }
        } else {
            SetWindowTextW(g_ui.lblFF, L"下载失败");
        }
        return 0;

    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wp;
        SetBkMode(hdc, TRANSPARENT);
        COLORREF c = (COLORREF)GetWindowLongPtrW((HWND)lp, GWLP_USERDATA);
        if (c == 0) c = RGB(225, 225, 225);
        SetTextColor(hdc, c);
        return (LRESULT)g_bgBrush;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, RGB(235, 235, 235));
        SetBkColor(hdc, RGB(45, 45, 45));
        return (LRESULT)g_editBrush;
    }

    case WM_APP_REC_STOPPED: {
        auto* info = (StoppedInfo*)lp;
        g_stopping = false;
        SetRecordingUi(false);
        if (info) {
            g_lastFile = info->file;
            // 保留本次录制的最终时长，而不是清零
            SetWindowTextW(g_ui.lblTime,
                           util::FormatDuration((DWORD)info->ms).c_str());
            SetWindowTextW(g_ui.lblStatus, L"已保存");
            std::wstring shown = L"文件：" + info->file;
            SetWindowTextW(g_ui.lblFile, shown.c_str());
            UpdateLabelTip(g_ui.lblFile, info->file.c_str());
            delete info;
        }
        return 0;
    }

    case WM_CLOSE:
        if (g_stopping) {
            // 等待后台停止完成，保证 MP4 索引写入
            for (int i = 0; i < 100 && g_rec.IsRunning(); ++i) Sleep(100);
        } else if (g_rec.IsRunning()) {
            if (MessageBoxW(hwnd, L"正在录制中，确定停止并退出吗？", L"确认",
                            MB_YESNO | MB_ICONQUESTION) != IDYES)
                return 0;
            g_rec.Stop();
        }
        if (g_hud) {
            DestroyRecordHud(g_hud);
            g_hud = nullptr;
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        SaveConfigFromUi();
        UnregisterHotKey(hwnd, 1);
        UnregisterHotKey(hwnd, 2);
        UnregisterHotKey(hwnd, 3);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int show) {
    // 高分屏 DPI 感知，保证框选坐标与 ffmpeg 采集坐标一致
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        typedef BOOL(WINAPI* PFN_SetCtx)(DPI_AWARENESS_CONTEXT);
        auto pSetCtx = (PFN_SetCtx)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (pSetCtx) {
            pSetCtx((DPI_AWARENESS_CONTEXT)-4); // PER_MONITOR_AWARE_V2
        } else {
            SetProcessDPIAware();
        }
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);

    g_cfg = cfg::Load();
    if (g_cfg.outDir.empty()) g_cfg.outDir = util::DefaultOutDir();

    // DPI
    HDC screen = GetDC(nullptr);
    int dpi = GetDeviceCaps(screen, LOGPIXELSY);
    ReleaseDC(nullptr, screen);
    g_dpiScale = dpi / 96.0;

    // 启动强制更新检查（已是最新 / 离线允许继续时返回 true；用户退出或触发重启时返回 false）
    if (!update::RunStartupCheck(hInst)) return 0;

    // 清理上次自动更新留下的旧版本备份
    DeleteFileW((util::ExeDir() + L"\\ScreenRecorder.exe.old").c_str());

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(30, 30, 30));
    wc.lpszClassName = L"ScreenRecorderMain";
    RegisterClassW(&wc);

    WNDCLASSW btn{};
    btn.lpfnWndProc = DarkBtnProc;
    btn.hInstance = hInst;
    btn.hCursor = LoadCursor(nullptr, IDC_HAND);
    btn.hbrBackground = CreateSolidBrush(RGB(52, 52, 52));
    btn.lpszClassName = L"DarkButton";
    RegisterClassW(&btn);

    WNDCLASSW chk{};
    chk.lpfnWndProc = DarkCheckProc;
    chk.hInstance = hInst;
    chk.hCursor = LoadCursor(nullptr, IDC_HAND);
    chk.hbrBackground = CreateSolidBrush(RGB(30, 30, 30));
    chk.lpszClassName = L"DarkCheck";
    RegisterClassW(&chk);

    WNDCLASSW gif{};
    gif.lpfnWndProc = GifDlgProc;
    gif.hInstance = hInst;
    gif.hCursor = LoadCursor(nullptr, IDC_ARROW);
    gif.hbrBackground = CreateSolidBrush(RGB(30, 30, 30));
    gif.lpszClassName = L"ScreenRecGifDlg";
    RegisterClassW(&gif);

    int W = S(576), H = S(650);
    int sx = (GetSystemMetrics(SM_CXSCREEN) - W) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - H) / 3;

    HWND hwnd = CreateWindowExW(0, L"ScreenRecorderMain",
                                L"电脑录屏工具  v" APP_VERSION_W,
                                WS_OVERLAPPEDWINDOW & ~WS_THICKFRAME & ~WS_MAXIMIZEBOX,
                                sx, sy, W, H, nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 0;

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        if (!IsDialogMessageW(hwnd, &msg) &&
            !(g_gifDlg && IsDialogMessageW(g_gifDlg, &msg))) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    CoUninitialize();
    return (int)msg.wParam;
}
