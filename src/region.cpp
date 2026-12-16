#include "region.h"
#include <cmath>
#include <algorithm>

namespace {

enum Mode { M_IDLE, M_DRAG, M_SELECTED, M_MOVE, M_RESIZE };

// 角索引：0 左上 1 右上 2 左下 3 右下
struct SelState {
    POINT start{0, 0};
    POINT cur{0, 0};
    POINT grab{0, 0};      // 移动选区时鼠标相对左上角的偏移
    POINT resizeMouse{0, 0};
    RECT sel{};
    RECT resizeStart{};
    Mode mode = M_IDLE;
    int hover = -1;        // 工具条按钮 hover
    int corner = -1;       // 正在拖拽的角
    bool done = false;
    bool confirmed = false;
    RECT result{};
};

const int kHandleHalf = 6;   // 手柄绘制半尺寸（总 12px）
const int kHandleHit = 13;   // 命中半范围（方便点）
const int kMinSel = 24;     // 选区最小宽高

const wchar_t* kClassName = L"ScreenRecRegionOverlay";

// 逐像素渲染资源
HDC g_memDC = nullptr;
HBITMAP g_dib = nullptr;
void* g_bits = nullptr;
int g_W = 0, g_H = 0;
HFONT g_fontHint = nullptr;
HFONT g_fontBtn = nullptr;

// BGRA（小端），预乘 alpha
const DWORD kDim = 0xA00C0C0C;      // 深色遮罩 alpha=160
const DWORD kAccent = 0xFF0096FF;   // RGB(0,150,255)
const DWORD kWhite = 0xFFFFFFFF;
const DWORD kBarBg = 0xFF1C1C1C;
const DWORD kBarBorder = 0xFF3D3D3D;
const DWORD kBtnBg = 0xFF2E2E2E;
const DWORD kBtnHover = 0xFF3D3D3D;
const DWORD kStartBg = 0xFF0096FF;
const DWORD kStartHover = 0xFF33A6FF;
const DWORD kText = 0xFFEAEAEA;

// 工具条布局（Render 时计算，供鼠标命中）
struct BarLayout {
    RECT bar{};
    RECT label{};
    RECT btn[3]{}; // 0 开始 1 重选 2 取消
};
BarLayout g_bar;

RECT Normalize(const POINT& a, const POINT& b) {
    RECT r;
    r.left = (std::min)(a.x, b.x);
    r.top = (std::min)(a.y, b.y);
    r.right = (std::max)(a.x, b.x);
    r.bottom = (std::max)(a.y, b.y);
    return r;
}

void ClampRect(RECT& r) {
    LONG w = r.right - r.left, h = r.bottom - r.top;
    if (w > g_W) w = g_W;
    if (h > g_H) h = g_H;
    r.left = (std::max)(0L, (std::min)(r.left, (LONG)g_W - w));
    r.top = (std::max)(0L, (std::min)(r.top, (LONG)g_H - h));
    r.right = r.left + w;
    r.bottom = r.top + h;
}

void FillRectPx(RECT r, DWORD color) {
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > g_W) r.right = g_W;
    if (r.bottom > g_H) r.bottom = g_H;
    if (r.right <= r.left || r.bottom <= r.top) return;
    for (int y = r.top; y < r.bottom; ++y) {
        DWORD* row = (DWORD*)g_bits + (size_t)y * g_W;
        for (int x = r.left; x < r.right; ++x) row[x] = color;
    }
}

// 圆角实心矩形（COLORREF 低 24 位为 BGR）
void FillRoundRectPx(RECT r, COLORREF rgb, int rad) {
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > g_W) r.right = g_W;
    if (r.bottom > g_H) r.bottom = g_H;
    if (r.right <= r.left || r.bottom <= r.top) return;
    if (rad > (r.right - r.left) / 2) rad = (r.right - r.left) / 2;
    if (rad > (r.bottom - r.top) / 2) rad = (r.bottom - r.top) / 2;
    DWORD col = 0xFF000000u | (rgb & 0x00FFFFFF);

    for (int y = r.top; y < r.bottom; ++y) {
        DWORD* row = (DWORD*)g_bits + (size_t)y * g_W;
        for (int x = r.left; x < r.right; ++x) {
            int cx = -1, cy = -1;
            if (x < r.left + rad && y < r.top + rad) { cx = r.left + rad; cy = r.top + rad; }
            else if (x >= r.right - rad && y < r.top + rad) { cx = r.right - rad - 1; cy = r.top + rad; }
            else if (x < r.left + rad && y >= r.bottom - rad) { cx = r.left + rad; cy = r.bottom - rad - 1; }
            else if (x >= r.right - rad && y >= r.bottom - rad) { cx = r.right - rad - 1; cy = r.bottom - rad - 1; }
            if (cx >= 0) {
                int dx = x - cx, dy = y - cy;
                if (dx * dx + dy * dy > rad * rad) continue;
            }
            row[x] = col;
        }
    }
}

void DrawTextOnDib(const wchar_t* text, RECT box, COLORREF rgb, HFONT font,
                   bool center) {
    if (!g_memDC || !font) return;
    HFONT old = (HFONT)SelectObject(g_memDC, font);
    SetBkMode(g_memDC, TRANSPARENT);
    SetTextColor(g_memDC, rgb);
    UINT fmt = DT_SINGLELINE | DT_VCENTER;
    if (center) fmt |= DT_CENTER;
    else fmt |= DT_LEFT;
    DrawTextW(g_memDC, text, -1, &box, fmt);
    SelectObject(g_memDC, old);

    // GDI 文字边缘 alpha 可能不为 255，强制整个文字框不透明
    for (int y = box.top; y < box.bottom; ++y) {
        if (y < 0 || y >= g_H) continue;
        DWORD* row = (DWORD*)g_bits + (size_t)y * g_W;
        for (int x = box.left; x < box.right; ++x) {
            if (x < 0 || x >= g_W) continue;
            row[x] |= 0xFF000000;
        }
    }
}

BarLayout ComputeBar(const RECT& sel) {
    BarLayout b{};
    const int barW = 500, barH = 54;
    int barX = (sel.left + sel.right) / 2 - barW / 2;
    barX = (std::max)(6, (std::min)(barX, g_W - barW - 6));

    int barY = sel.bottom + 10;
    if (barY + barH > g_H - 6) barY = sel.top - 10 - barH;
    if (barY < 6) barY = 6;

    b.bar = {barX, barY, barX + barW, barY + barH};
    b.label = {barX + 18, barY, barX + 156, barY + barH};

    const int btnH = 40, btnY = barY + (barH - btnH) / 2;
    int x = barX + barW - 12;
    // 从右往左：取消、重选、开始
    b.btn[2] = {x - 88, btnY, x, btnY + btnH}; x -= 88 + 8;
    b.btn[1] = {x - 104, btnY, x, btnY + btnH}; x -= 104 + 8;
    b.btn[0] = {x - 116, btnY, x, btnY + btnH};
    return b;
}

int HitButton(const POINT& pt) {
    for (int i = 0; i < 3; ++i) {
        if (PtInRect(&g_bar.btn[i], pt)) return i;
    }
    return -1;
}

// 返回命中的角（0左上 1右上 2左下 3右下），-1 未命中
int HitHandle(const RECT& sel, const POINT& pt) {
    POINT c[4] = {
        {sel.left, sel.top}, {sel.right, sel.top},
        {sel.left, sel.bottom}, {sel.right, sel.bottom}
    };
    for (int i = 0; i < 4; ++i) {
        if (std::abs(pt.x - c[i].x) <= kHandleHit &&
            std::abs(pt.y - c[i].y) <= kHandleHit)
            return i;
    }
    return -1;
}

void DrawSelectionBorder(const RECT& sel) {
    const int blue = 4;  // 外侧蓝色厚度
    const int white = 1; // 紧贴选区的白色描边
    // 蓝（选区外 blue 像素，四角重叠无妨）
    FillRectPx(RECT{sel.left - blue, sel.top - blue, sel.right + blue, sel.top}, kAccent);
    FillRectPx(RECT{sel.left - blue, sel.bottom, sel.right + blue, sel.bottom + blue}, kAccent);
    FillRectPx(RECT{sel.left - blue, sel.top - blue, sel.left, sel.bottom + blue}, kAccent);
    FillRectPx(RECT{sel.right, sel.top - blue, sel.right + blue, sel.bottom + blue}, kAccent);
    // 白（覆盖蓝色最内侧 white 像素，紧贴选区）
    FillRectPx(RECT{sel.left - white, sel.top - white, sel.right + white, sel.top}, kWhite);
    FillRectPx(RECT{sel.left - white, sel.bottom, sel.right + white, sel.bottom + white}, kWhite);
    FillRectPx(RECT{sel.left - white, sel.top - white, sel.left, sel.bottom + white}, kWhite);
    FillRectPx(RECT{sel.right, sel.top - white, sel.right + white, sel.bottom + white}, kWhite);
}

void DrawHandles(const RECT& sel) {
    POINT c[4] = {
        {sel.left, sel.top}, {sel.right, sel.top},
        {sel.left, sel.bottom}, {sel.right, sel.bottom}
    };
    for (int i = 0; i < 4; ++i) {
        int x = c[i].x, y = c[i].y;
        // 白色外框 + 蓝色内芯
        FillRectPx(RECT{x - kHandleHalf, y - kHandleHalf,
                        x + kHandleHalf + 1, y + kHandleHalf + 1}, kWhite);
        FillRectPx(RECT{x - kHandleHalf + 1, y - kHandleHalf + 1,
                        x + kHandleHalf, y + kHandleHalf}, kAccent);
    }
}

void Render(HWND hwnd, const RECT& sel, Mode mode, int hover) {
    if (!g_bits) return;

    // 1) 整屏暗色遮罩
    DWORD* px = (DWORD*)g_bits;
    for (int i = 0; i < g_W * g_H; ++i) px[i] = kDim;

    bool hasSel = sel.right > sel.left && sel.bottom > sel.top;

    if (hasSel) {
        // 2) 选区挖空（完全透明，看清录制内容）
        for (int y = sel.top; y < sel.bottom; ++y) {
            if (y < 0 || y >= g_H) continue;
            DWORD* row = px + (size_t)y * g_W;
            for (int x = sel.left; x < sel.right; ++x) {
                if (x >= 0 && x < g_W) row[x] = 0;
            }
        }

        // 3) 高对比边框（画在选区外侧，不会被 gdigrab 录到）
        DrawSelectionBorder(sel);

        // 4) 四角缩放手柄（仅确认阶段）
        if (mode == M_SELECTED) DrawHandles(sel);

        // 5) 松开后：尺寸 + 操作工具条
        if (mode == M_SELECTED) {
            g_bar = ComputeBar(sel);

            // 工具条背景（圆角 + 描边）
            FillRoundRectPx(g_bar.bar, kBarBorder, 8);
            RECT inner = {g_bar.bar.left + 1, g_bar.bar.top + 1,
                          g_bar.bar.right - 1, g_bar.bar.bottom - 1};
            FillRoundRectPx(inner, kBarBg, 7);

            wchar_t txt[64];
            swprintf_s(txt, L"%d × %d", sel.right - sel.left,
                        sel.bottom - sel.top);
            DrawTextOnDib(txt, g_bar.label, RGB(235, 235, 235), g_fontBtn, false);

            const wchar_t* names[3] = {L"开始录制", L"重新选择", L"取消"};
            for (int i = 0; i < 3; ++i) {
                bool isStart = (i == 0);
                COLORREF fill = isStart
                    ? (hover == i ? kStartHover : kStartBg)
                    : (hover == i ? kBtnHover : kBtnBg);
                FillRoundRectPx(g_bar.btn[i], fill, 6);
                DrawTextOnDib(names[i], g_bar.btn[i], RGB(255, 255, 255),
                               g_fontBtn, true);
            }
        }
    }

    // 5) 顶部操作提示
    const wchar_t* hint;
    if (mode == M_SELECTED)
        hint = L"回车开始录制 · 拖动选区可移动 · 在选区外拖选可重画 · ESC 取消";
    else
        hint = L"按住鼠标左键拖动选择录制区域 · ESC 取消";

    SIZE hs{0, 0};
    HFONT oldF2 = (HFONT)SelectObject(g_memDC, g_fontHint);
    GetTextExtentPoint32W(g_memDC, hint, (int)wcslen(hint), &hs);
    SelectObject(g_memDC, oldF2);
    int hw = hs.cx + 28, hh = hs.cy + 12;
    int hx = (g_W - hw) / 2, hy = 14;
    FillRoundRectPx(RECT{hx, hy, hx + hw, hy + hh}, kBarBg, 8);
    DrawTextOnDib(hint, RECT{hx, hy, hx + hw, hy + hh}, RGB(235, 235, 235),
                  g_fontHint, true);

    // 6) 提交到分层窗口
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    POINT ptPos{0, 0};
    SIZE sz{g_W, g_H};
    POINT ptSrc{0, 0};
    UpdateLayeredWindow(hwnd, nullptr, &ptPos, &sz, g_memDC, &ptSrc, 0, &bf, ULW_ALPHA);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    SelState* st = (SelState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_CREATE: {
        auto* cs = (CREATESTRUCTW*)lp;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);

        g_W = GetSystemMetrics(SM_CXSCREEN);
        g_H = GetSystemMetrics(SM_CYSCREEN);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = g_W;
        bmi.bmiHeader.biHeight = -g_H;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        g_memDC = CreateCompatibleDC(nullptr);
        g_dib = CreateDIBSection(g_memDC, &bmi, DIB_RGB_COLORS, &g_bits, nullptr, 0);
        SelectObject(g_memDC, g_dib);

        g_fontHint = CreateFontW(20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                                 L"Microsoft YaHei UI");
        g_fontBtn = CreateFontW(20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                                L"Microsoft YaHei UI");

        Render(hwnd, RECT{0, 0, 0, 0}, M_IDLE, -1);
        return 0;
    }

    case WM_SETCURSOR: {
        if (LOWORD(lp) == HTCLIENT && st) {
            POINT pt; GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            int corner = -1;
            if (st->mode == M_SELECTED || st->mode == M_RESIZE)
                corner = (st->mode == M_RESIZE) ? st->corner
                                                : HitHandle(st->sel, pt);
            if (st->mode == M_SELECTED && HitButton(pt) >= 0) {
                SetCursor(LoadCursor(nullptr, IDC_HAND));
            } else if (corner == 0 || corner == 3) {
                SetCursor(LoadCursor(nullptr, IDC_SIZENWSE));
            } else if (corner == 1 || corner == 2) {
                SetCursor(LoadCursor(nullptr, IDC_SIZENESW));
            } else if (st->mode == M_SELECTED && PtInRect(&st->sel, pt)) {
                SetCursor(LoadCursor(nullptr, IDC_SIZEALL));
            } else {
                SetCursor(LoadCursor(nullptr, IDC_CROSS));
            }
            return TRUE;
        }
        break;
    }

    case WM_LBUTTONDOWN: {
        if (!st) return 0;
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};

        // 已选状态：优先命中工具条按钮
        if (st->mode == M_SELECTED) {
            int hit = HitButton(pt);
            if (hit == 0) { // 开始录制
                if (st->sel.right - st->sel.left >= 4 &&
                    st->sel.bottom - st->sel.top >= 4) {
                    st->result = st->sel;
                    st->confirmed = true;
                    st->done = true;
                    PostMessageW(hwnd, WM_NULL, 0, 0); // 唤醒模态循环
                }
                return 0;
            }
            if (hit == 1) { // 重新选择
                st->mode = M_IDLE;
                st->sel = RECT{0, 0, 0, 0};
                st->hover = -1;
                Render(hwnd, st->sel, M_IDLE, -1);
                return 0;
            }
            if (hit == 2) { // 取消
                st->confirmed = false;
                st->done = true;
                PostMessageW(hwnd, WM_NULL, 0, 0); // 唤醒模态循环
                return 0;
            }
            // 命中四角手柄：缩放
            int h = HitHandle(st->sel, pt);
            if (h >= 0) {
                st->mode = M_RESIZE;
                st->corner = h;
                st->resizeStart = st->sel;
                st->resizeMouse = pt;
                SetCapture(hwnd);
                return 0;
            }
            // 点在选区内：移动选区
            if (PtInRect(&st->sel, pt)) {
                st->mode = M_MOVE;
                st->grab.x = pt.x - st->sel.left;
                st->grab.y = pt.y - st->sel.top;
                SetCapture(hwnd);
                return 0;
            }
            // 点在选区外：开始画新选区（覆盖旧的）
        }

        SetCapture(hwnd);
        st->mode = M_DRAG;
        st->start = st->cur = pt;
        st->sel = RECT{0, 0, 0, 0};
        Render(hwnd, st->sel, M_DRAG, -1);
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (!st) return 0;
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};

        if (st->mode == M_DRAG) {
            st->cur = pt;
            st->sel = Normalize(st->start, st->cur);
            Render(hwnd, st->sel, M_DRAG, -1);
        } else if (st->mode == M_MOVE) {
            int w = st->sel.right - st->sel.left;
            int h = st->sel.bottom - st->sel.top;
            int nx = pt.x - st->grab.x;
            int ny = pt.y - st->grab.y;
            nx = (std::max)(0, (std::min)(nx, g_W - w));
            ny = (std::max)(0, (std::min)(ny, g_H - h));
            st->sel = {nx, ny, nx + w, ny + h};
            Render(hwnd, st->sel, M_MOVE, -1);
        } else if (st->mode == M_RESIZE) {
            int dx = pt.x - st->resizeMouse.x;
            int dy = pt.y - st->resizeMouse.y;
            RECT r = st->resizeStart;
            switch (st->corner) {
            case 0: r.left = st->resizeStart.left + dx;
                    r.top = st->resizeStart.top + dy; break;
            case 1: r.right = st->resizeStart.right + dx;
                    r.top = st->resizeStart.top + dy; break;
            case 2: r.left = st->resizeStart.left + dx;
                    r.bottom = st->resizeStart.bottom + dy; break;
            case 3: r.right = st->resizeStart.right + dx;
                    r.bottom = st->resizeStart.bottom + dy; break;
            }
            // 最小尺寸约束（按正在拖动的边调整）
            if (r.right - r.left < kMinSel) {
                if (st->corner == 0 || st->corner == 2)
                    r.left = r.right - kMinSel;
                else
                    r.right = r.left + kMinSel;
            }
            if (r.bottom - r.top < kMinSel) {
                if (st->corner == 0 || st->corner == 1)
                    r.top = r.bottom - kMinSel;
                else
                    r.bottom = r.top + kMinSel;
            }
            ClampRect(r);
            st->sel = r;
            Render(hwnd, st->sel, M_RESIZE, -1);
        } else if (st->mode == M_SELECTED) {
            int hb = HitButton(pt);
            if (hb != st->hover) {
                st->hover = hb;
                Render(hwnd, st->sel, M_SELECTED, hb);
            }
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (!st) return 0;
        if (st->mode == M_DRAG) {
            ReleaseCapture();
            st->cur = POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT sel = Normalize(st->start, st->cur);
            if (sel.right - sel.left >= 4 && sel.bottom - sel.top >= 4) {
                st->sel = sel;
                st->mode = M_SELECTED;
                st->hover = -1;
            } else {
                st->sel = RECT{0, 0, 0, 0};
                st->mode = M_IDLE;
            }
            Render(hwnd, st->sel, st->mode, st->hover);
        } else if (st->mode == M_MOVE || st->mode == M_RESIZE) {
            ReleaseCapture();
            st->mode = M_SELECTED;
            st->corner = -1;
            Render(hwnd, st->sel, M_SELECTED, -1);
        }
        return 0;
    }

    case WM_KEYDOWN: {
        if (wp == VK_ESCAPE) {
            st->confirmed = false;
            st->done = true;
            PostMessageW(hwnd, WM_NULL, 0, 0); // 唤醒模态循环
        } else if (wp == VK_RETURN && st) {
            if (st->mode == M_SELECTED &&
                st->sel.right - st->sel.left >= 4 &&
                st->sel.bottom - st->sel.top >= 4) {
                st->result = st->sel;
                st->confirmed = true;
                st->done = true;
                PostMessageW(hwnd, WM_NULL, 0, 0); // 唤醒模态循环
            }
        } else if (wp == 'R' && st) {
            st->mode = M_IDLE;
            st->sel = RECT{0, 0, 0, 0};
            st->hover = -1;
            Render(hwnd, st->sel, M_IDLE, -1);
        }
        return 0;
    }

    case WM_DESTROY:
        if (g_fontHint) { DeleteObject(g_fontHint); g_fontHint = nullptr; }
        if (g_fontBtn) { DeleteObject(g_fontBtn); g_fontBtn = nullptr; }
        if (g_dib) { DeleteObject(g_dib); g_dib = nullptr; }
        if (g_memDC) { DeleteDC(g_memDC); g_memDC = nullptr; }
        g_bits = nullptr;
        // 注意：这里不能 PostQuitMessage。框选是模态循环，退出由 st.done
        // 驱动；若投递线程级 WM_QUIT，会在后续阻塞（如等待 ffmpeg 管道）
        // 结束、主消息循环恢复时误退出整个程序。
        return 0;
    }

    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

bool SelectRegion(HWND owner, RECT& out) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_CROSS);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kClassName;
        RegisterClassW(&wc);
        registered = true;
    }

    SelState st;
    int cx = GetSystemMetrics(SM_CXSCREEN);
    int cy = GetSystemMetrics(SM_CYSCREEN);

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW,
        kClassName, L"选择录制区域",
        WS_POPUP | WS_VISIBLE,
        0, 0, cx, cy, owner, nullptr, GetModuleHandleW(nullptr), &st);
    if (!hwnd) return false;

    SetForegroundWindow(hwnd);
    SetFocus(hwnd);

    if (owner) EnableWindow(owner, FALSE);

    // 由 st.done + WM_NULL 唤醒退出；不使用 WM_QUIT，避免污染主消息循环。
    MSG msg;
    while (!st.done) {
        BOOL gr = GetMessageW(&msg, nullptr, 0, 0);
        if (gr <= 0) break; // WM_QUIT 或错误（正常不会发生）
        if (!IsWindow(hwnd)) break;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (IsWindow(hwnd)) DestroyWindow(hwnd);

    if (owner) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }

    if (st.confirmed) {
        out = st.result;
        return true;
    }
    return false;
}

// ================= 录制中 HUD =================
namespace {

struct HudState {
    RECT region{};
    DWORD64 startTick = 0;
    std::function<void()> onStop;
    RECT bar{};
    RECT stopBtn{};
};

const wchar_t* kHudClass = L"ScreenRecRecordHud";

RECT ComputeHudBar(const RECT& sel, RECT& stopBtn) {
    const int barW = 264, barH = 54;
    int barX = (sel.left + sel.right) / 2 - barW / 2;
    barX = (std::max)(6, (std::min)(barX, g_W - barW - 6));
    int barY = sel.bottom + 10;
    if (barY + barH > g_H - 6) barY = sel.top - 10 - barH;
    if (barY < 6) barY = 6;

    RECT bar{barX, barY, barX + barW, barY + barH};
    const int bw = 96, bh = 40;
    int by = barY + (barH - bh) / 2;
    stopBtn = {bar.right - 12 - bw, by, bar.right - 12, by + bh};
    return bar;
}

void RenderHud(HWND hwnd, HudState* st) {
    if (!g_bits || !st) return;
    memset(g_bits, 0, (size_t)g_W * g_H * sizeof(DWORD));

    DrawSelectionBorder(st->region);

    st->bar = ComputeHudBar(st->region, st->stopBtn);

    FillRoundRectPx(st->bar, kBarBorder, 8);
    RECT inner{st->bar.left + 1, st->bar.top + 1,
               st->bar.right - 1, st->bar.bottom - 1};
    FillRoundRectPx(inner, kBarBg, 7);

    // 红色录制圆点
    int dotX = st->bar.left + 24;
    int dotY = st->bar.top + (st->bar.bottom - st->bar.top) / 2;
    FillRoundRectPx(RECT{dotX - 6, dotY - 6, dotX + 6, dotY + 6},
                    RGB(229, 72, 77), 6);

    DWORD64 elapsed = GetTickCount64() - st->startTick;
    std::wstring timeText = util::FormatDuration((DWORD)elapsed);
    RECT lbl{st->bar.left + 38, st->bar.top, st->stopBtn.left - 8, st->bar.bottom};
    DrawTextOnDib(timeText.c_str(), lbl, RGB(235, 235, 235), g_fontBtn, false);

    // 停止按钮（hover 高亮）
    POINT cur;
    GetCursorPos(&cur);
    ScreenToClient(hwnd, &cur);
    bool hover = PtInRect(&st->stopBtn, cur) != 0;
    FillRoundRectPx(st->stopBtn,
                    hover ? RGB(240, 86, 91) : RGB(200, 58, 64), 6);
    DrawTextOnDib(L"停止", st->stopBtn, RGB(255, 255, 255), g_fontBtn, true);

    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    POINT ptPos{0, 0};
    SIZE sz{g_W, g_H};
    POINT ptSrc{0, 0};
    UpdateLayeredWindow(hwnd, nullptr, &ptPos, &sz, g_memDC, &ptSrc, 0, &bf, ULW_ALPHA);
}

LRESULT CALLBACK HudWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    HudState* st = (HudState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_CREATE: {
        auto* cs = (CREATESTRUCTW*)lp;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        st = (HudState*)cs->lpCreateParams;

        g_W = GetSystemMetrics(SM_CXSCREEN);
        g_H = GetSystemMetrics(SM_CYSCREEN);

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = g_W;
        bmi.bmiHeader.biHeight = -g_H;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        g_memDC = CreateCompatibleDC(nullptr);
        g_dib = CreateDIBSection(g_memDC, &bmi, DIB_RGB_COLORS, &g_bits, nullptr, 0);
        SelectObject(g_memDC, g_dib);

        g_fontHint = nullptr;
        g_fontBtn = CreateFontW(20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                                L"Microsoft YaHei UI");

        SetTimer(hwnd, 1, 500, nullptr);
        RenderHud(hwnd, st);
        return 0;
    }

    case WM_TIMER:
        if (wp == 1) RenderHud(hwnd, st);
        return 0;

    case WM_NCHITTEST: {
        // 仅停止按钮可交互，其余区域点击穿透到下层窗口
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        if (st && PtInRect(&st->stopBtn, pt)) return HTCLIENT;
        return HTTRANSPARENT;
    }

    case WM_MOUSEMOVE:
        RenderHud(hwnd, st);
        return 0;

    case WM_LBUTTONDOWN: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (st && PtInRect(&st->stopBtn, pt) && st->onStop) {
            st->onStop();
        }
        return 0;
    }

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        if (g_fontBtn) { DeleteObject(g_fontBtn); g_fontBtn = nullptr; }
        if (g_dib) { DeleteObject(g_dib); g_dib = nullptr; }
        if (g_memDC) { DeleteDC(g_memDC); g_memDC = nullptr; }
        g_bits = nullptr;
        delete st;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

HWND CreateRecordHud(HWND owner, const RECT& region, DWORD64 startTick,
                     std::function<void()> onStop) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = HudWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = kHudClass;
        RegisterClassW(&wc);
        registered = true;
    }

    auto* st = new HudState();
    st->region = region;
    st->startTick = startTick;
    st->onStop = std::move(onStop);

    int cx = GetSystemMetrics(SM_CXSCREEN);
    int cy = GetSystemMetrics(SM_CYSCREEN);

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kHudClass, L"", WS_POPUP, 0, 0, cx, cy,
        owner, nullptr, GetModuleHandleW(nullptr), st);
    if (!hwnd) {
        delete st;
        return nullptr;
    }
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    return hwnd;
}

void DestroyRecordHud(HWND hud) {
    if (hud && IsWindow(hud)) DestroyWindow(hud);
}
