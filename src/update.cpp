#include "update.h"

#include <windows.h>
#include <winhttp.h>
#include <urlmon.h>
#include <bcrypt.h>
#include <shellapi.h>

#include <vector>
#include <string>
#include <thread>
#include <atomic>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "urlmon.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")

namespace update {

// ---------------- 消息 ----------------
#define WM_APP_UPD_CHECK   (WM_APP + 5) // wParam=1成功/0失败；lParam=UpdateInfo* 或 std::wstring*
#define WM_APP_UPD_PROGRESS (WM_APP + 6) // wParam=百分比；lParam=new std::wstring(阶段)
#define WM_APP_UPD_DL      (WM_APP + 7) // wParam=1成功/0失败；lParam=new std::wstring(路径或错误)
#define WM_APP_UPD_STATUS  (WM_APP + 8) // lParam=new std::wstring(状态文本)

// ---------------- 工具 ----------------
static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(),
                                nullptr, 0, nullptr, nullptr);
    std::string b(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &b[0], n,
                        nullptr, nullptr);
    return b;
}

static int CmpVersion(const std::wstring& a, const std::wstring& b) {
    auto parts = [](std::wstring s) {
        std::vector<int> v;
        std::wstring cur;
        for (wchar_t c : s) {
            if (c == L'.') { v.push_back(_wtoi(cur.c_str())); cur.clear(); }
            else if (c >= L'0' && c <= L'9') cur += c;
        }
        if (!cur.empty()) v.push_back(_wtoi(cur.c_str()));
        return v;
    };
    auto x = parts(a), y = parts(b);
    size_t n = (std::max)(x.size(), y.size());
    for (size_t i = 0; i < n; ++i) {
        int xi = i < x.size() ? x[i] : 0;
        int yi = i < y.size() ? y[i] : 0;
        if (xi != yi) return xi < yi ? -1 : 1;
    }
    return 0;
}

// 从 JSON 中取一个字符串字段（处理 \" \\ \n \t \uXXXX，含代理对）
static std::wstring JsonString(const std::wstring& json, const wchar_t* key) {
    std::wstring pat = L"\"" + std::wstring(key) + L"\"";
    size_t p = json.find(pat);
    if (p == std::wstring::npos) return L"";
    p += pat.size();
    while (p < json.size() && (json[p] == L' ' || json[p] == L'\t' ||
                               json[p] == L'\r' || json[p] == L'\n')) ++p;
    if (p >= json.size() || json[p] != L':') return L"";
    ++p;
    while (p < json.size() && (json[p] == L' ' || json[p] == L'\t' ||
                               json[p] == L'\r' || json[p] == L'\n')) ++p;
    if (p >= json.size() || json[p] != L'"') return L"";
    ++p;

    std::wstring out;
    auto hexVal = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c >= L'a' && c <= L'f') return c - L'a' + 10;
        if (c >= L'A' && c <= L'F') return c - L'A' + 10;
        return -1;
    };
    while (p < json.size()) {
        wchar_t c = json[p];
        if (c == L'"') break;
        if (c == L'\\' && p + 1 < json.size()) {
            wchar_t e = json[++p];
            switch (e) {
                case L'n': out += L'\n'; break;
                case L't': out += L'\t'; break;
                case L'r': out += L'\r'; break;
                case L'"': out += L'"'; break;
                case L'\\': out += L'\\'; break;
                case L'/': out += L'/'; break;
                case L'u': {
                    if (p + 4 < json.size()) {
                        int code = 0;
                        for (int k = 1; k <= 4; ++k) {
                            int hv = hexVal(json[p + k]);
                            if (hv < 0) { code = -1; break; }
                            code = (code << 4) | hv;
                        }
                        if (code >= 0) {
                            p += 4;
                            if (code >= 0xD800 && code <= 0xDBFF &&
                                p + 6 < json.size() && json[p + 1] == L'\\' &&
                                json[p + 2] == L'u') {
                                int lo = 0;
                                bool ok = true;
                                for (int k = 3; k <= 6; ++k) {
                                    int hv = hexVal(json[p + k]);
                                    if (hv < 0) { ok = false; break; }
                                    lo = (lo << 4) | hv;
                                }
                                if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                                    p += 6;
                                    unsigned full = 0x10000 +
                                        ((unsigned)(code - 0xD800) << 10) +
                                        (unsigned)(lo - 0xDC00);
                                    out += (wchar_t)(0xD800 + ((full - 0x10000) >> 10));
                                    out += (wchar_t)(0xDC00 + ((full - 0x10000) & 0x3FF));
                                } else {
                                    out += (wchar_t)code;
                                }
                            } else {
                                out += (wchar_t)code;
                            }
                        }
                    }
                    break;
                }
                default: out += e; break;
            }
            ++p;
        } else {
            out += c;
            ++p;
        }
    }
    return out;
}

static std::wstring TrimW(std::wstring s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

// 去掉代理地址里的协议前缀和结尾斜杠
static std::wstring StripProxyScheme(std::wstring p) {
    p = TrimW(p);
    if (p.rfind(L"http://", 0) == 0) p = p.substr(7);
    else if (p.rfind(L"https://", 0) == 0) p = p.substr(8);
    while (!p.empty() && (p.back() == L'/' || p.back() == L';')) p.pop_back();
    return p;
}

// 从 "http=h:p;https=h:p" 或单个 "h:p" 中取指定协议的代理
static std::wstring PickProxy(const std::wstring& list, const wchar_t* scheme) {
    std::wstring first;
    size_t start = 0;
    while (start <= list.size()) {
        size_t semi = list.find(L';', start);
        std::wstring seg = TrimW(list.substr(
            start, semi == std::wstring::npos ? std::wstring::npos : semi - start));
        if (!seg.empty()) {
            if (first.empty()) first = seg;
            size_t eq = seg.find(L'=');
            if (eq != std::wstring::npos) {
                std::wstring key = TrimW(seg.substr(0, eq));
                if (_wcsicmp(key.c_str(), scheme) == 0)
                    return StripProxyScheme(seg.substr(eq + 1));
            } else {
                return StripProxyScheme(seg); // 无协议前缀，直接可用
            }
        }
        if (semi == std::wstring::npos) break;
        start = semi + 1;
    }
    return first.empty() ? L"" : StripProxyScheme(first);
}

// 解析访问 url 应使用的代理：环境变量 -> IE 静态代理 -> PAC/自动检测
static std::wstring ResolveProxy(const std::wstring& url) {
    wchar_t buf[1024] = {0};
    DWORD n = GetEnvironmentVariableW(L"HTTPS_PROXY", buf, 1024);
    if (n > 0 && n < 1024) return StripProxyScheme(buf);
    n = GetEnvironmentVariableW(L"HTTP_PROXY", buf, 1024);
    if (n > 0 && n < 1024) return StripProxyScheme(buf);

    std::wstring scheme = (url.rfind(L"https://", 0) == 0) ? L"https" : L"http";

    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG ie{};
    if (WinHttpGetIEProxyConfigForCurrentUser(&ie)) {
        std::wstring result;
        if (ie.lpszProxy) {
            result = PickProxy(ie.lpszProxy, scheme.c_str());
        } else if (ie.lpszAutoConfigUrl || ie.fAutoDetect) {
            HINTERNET hs = WinHttpOpen(L"ScreenRecorder-Updater/1.0",
                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS, 0);
            if (hs) {
                WINHTTP_AUTOPROXY_OPTIONS ao{};
                WINHTTP_PROXY_INFO pi{};
                if (ie.lpszAutoConfigUrl) {
                    ao.dwFlags = WINHTTP_AUTOPROXY_CONFIG_URL;
                    ao.lpszAutoConfigUrl = ie.lpszAutoConfigUrl;
                } else {
                    ao.dwFlags = WINHTTP_AUTOPROXY_AUTO_DETECT;
                    ao.dwAutoDetectFlags =
                        WINHTTP_AUTO_DETECT_TYPE_DHCP | WINHTTP_AUTO_DETECT_TYPE_DNS_A;
                }
                ao.fAutoLogonIfChallenged = TRUE;
                if (WinHttpGetProxyForUrl(hs, url.c_str(), &ao, &pi)) {
                    if (pi.lpszProxy) result = PickProxy(pi.lpszProxy, scheme.c_str());
                    if (pi.lpszProxy) GlobalFree(pi.lpszProxy);
                    if (pi.lpszProxyBypass) GlobalFree(pi.lpszProxyBypass);
                }
                WinHttpCloseHandle(hs);
            }
        }
        if (ie.lpszProxy) GlobalFree(ie.lpszProxy);
        if (ie.lpszProxyBypass) GlobalFree(ie.lpszProxyBypass);
        if (ie.lpszAutoConfigUrl) GlobalFree(ie.lpszAutoConfigUrl);
        return result;
    }
    return L"";
}

// 按分隔符切分并去除空白
static std::vector<std::wstring> SplitAny(const std::wstring& s, const wchar_t* delims) {
    std::vector<std::wstring> out;
    size_t start = 0;
    while (start <= s.size()) {
        size_t p = s.find_first_of(delims, start);
        std::wstring tok = TrimW(s.substr(
            start, p == std::wstring::npos ? std::wstring::npos : p - start));
        if (!tok.empty()) out.push_back(tok);
        if (p == std::wstring::npos) break;
        start = p + 1;
    }
    return out;
}

// 镜像前缀统一补成以 / 结尾，便于直接拼接原始 URL
static std::wstring NormalizePrefix(std::wstring p) {
    p = TrimW(p);
    if (!p.empty() && p.back() != L'/') p.push_back(L'/');
    return p;
}

static bool IsGitHubReleaseUrl(const std::wstring& u) {
    return u.rfind(L"https://github.com/", 0) == 0 ||
           u.rfind(L"http://github.com/", 0) == 0 ||
           u.find(L"github.com/") != std::wstring::npos;
}

// 构造候选地址：原始地址优先（系统代理已在 HttpGet 内处理），其后依次尝试镜像。
// 内置镜像只对 GitHub 官方地址自动套用；自定义地址（如 SCREENREC_UPDATE_URL 指向
// 本地/私有服务器）仅在显式设置 SCREENREC_MIRRORS 时才套镜像，避免误代理。
static std::vector<std::wstring> BuildCandidates(const std::wstring& base) {
    std::vector<std::wstring> out;
    auto add = [&](const std::wstring& u) {
        if (u.empty()) return;
        for (const auto& x : out)
            if (_wcsicmp(x.c_str(), u.c_str()) == 0) return;
        out.push_back(u);
    };
    add(base);

    std::vector<std::wstring> mirrors;
    wchar_t env[2048] = {0};
    DWORD n = GetEnvironmentVariableW(L"SCREENREC_MIRRORS", env, 2048);
    if (n > 0 && n < 2048) {
        mirrors = SplitAny(env, L";,");
    } else if (IsGitHubReleaseUrl(base)) {
        mirrors = SplitAny(Utf8ToWide(UPDATE_MIRROR_LIST), L";,");
    }

    for (auto m : mirrors) {
        m = NormalizePrefix(m);
        if (!m.empty()) add(m + base);
    }
    return out;
}

static bool HttpGet(const std::wstring& url, std::string& body) {
    std::wstring proxy = ResolveProxy(url);
    DWORD access = proxy.empty() ? WINHTTP_ACCESS_TYPE_DEFAULT_PROXY
                                 : WINHTTP_ACCESS_TYPE_NAMED_PROXY;
    LPCWSTR proxyName = proxy.empty() ? WINHTTP_NO_PROXY_NAME : proxy.c_str();
    HINTERNET hs = WinHttpOpen(L"ScreenRecorder-Updater/1.0",
        access, proxyName, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hs) return false;
    WinHttpSetTimeouts(hs, 10000, 10000, 10000, 15000);

    URL_COMPONENTS uc{sizeof(uc)};
    wchar_t host[256] = {0}, path[4096] = {0};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 4096;
    bool ok = false;
    if (WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) {
        HINTERNET hc = WinHttpConnect(hs, host, uc.nPort, 0);
        DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET hr = WinHttpOpenRequest(hc, L"GET", path, nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
        WinHttpSetOption(hr, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));

        if (WinHttpSendRequest(hr, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(hr, nullptr)) {
            DWORD code = 0, clen = sizeof(code);
            WinHttpQueryHeaders(hr,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &code, &clen,
                WINHTTP_NO_HEADER_INDEX);
            if (code == 200) {
                DWORD avail = 0;
                do {
                    avail = 0;
                    WinHttpQueryDataAvailable(hr, &avail);
                    if (!avail) break;
                    std::vector<char> buf(avail);
                    DWORD read = 0;
                    WinHttpReadData(hr, buf.data(), avail, &read);
                    body.append(buf.data(), read);
                } while (avail > 0);
                ok = true;
            }
        }
        WinHttpCloseHandle(hr);
        WinHttpCloseHandle(hc);
    }
    WinHttpCloseHandle(hs);
    return ok;
}

static std::wstring Sha256File(const std::wstring& path) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::wstring hex;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        return hex;
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        HANDLE hf = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf != INVALID_HANDLE_VALUE) {
            char buf[65536];
            DWORD rd = 0;
            while (ReadFile(hf, buf, sizeof(buf), &rd, nullptr) && rd)
                BCryptHashData(hash, (PUCHAR)buf, rd, 0);
            CloseHandle(hf);
        }
        UCHAR digest[32];
        if (BCryptFinishHash(hash, digest, 32, 0) == 0) {
            wchar_t tmp[4];
            for (int i = 0; i < 32; ++i) {
                swprintf_s(tmp, L"%02x", digest[i]);
                hex += tmp;
            }
        }
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return hex;
}

// ---------------- 下载回调 ----------------
class DownloadCallback : public IBindStatusCallback {
public:
    explicit DownloadCallback(HWND hwnd) : m_hwnd(hwnd) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_IBindStatusCallback) {
            *ppv = static_cast<IBindStatusCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG r = InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE OnStartBinding(DWORD, IBinding*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetPriority(LONG*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OnLowResource(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnProgress(ULONG progress, ULONG max, ULONG, LPCWSTR) override {
        if (max > 0) {
            int pct = (int)(100.0 * progress / max);
            if (pct != m_last) {
                m_last = pct;
                if (m_hwnd && IsWindow(m_hwnd)) {
                    auto* s = new std::wstring(L"正在下载更新…");
                    PostMessageW(m_hwnd, WM_APP_UPD_PROGRESS, (WPARAM)pct, (LPARAM)s);
                }
            }
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnStopBinding(HRESULT, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetBindInfo(DWORD*, BINDINFO*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE OnDataAvailable(DWORD, DWORD, FORMATETC*, STGMEDIUM*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnObjectAvailable(REFIID, IUnknown*) override { return S_OK; }

private:
    LONG m_ref = 1;
    HWND m_hwnd;
    int m_last = -1;
};

// ---------------- 窗口状态 ----------------
enum class Phase { Checking, CheckFailed, Available, Downloading,
                    Verify, Replacing, DownloadFailed };

struct UpdateInfo {
    std::wstring version;
    std::wstring notes;
    std::wstring sha256;
    std::wstring url; // 可选：安装包直链；为空则用 GitHub Releases 固定资产名拼接
};

// 解析清单；缺少 version 或内容不是合法 JSON 时返回 nullptr（调用方据此切换镜像）
static UpdateInfo* ParseUpdateInfo(const std::wstring& json) {
    auto* info = new UpdateInfo;
    info->version = JsonString(json, L"version");
    info->notes = JsonString(json, L"notes");
    info->sha256 = JsonString(json, L"sha256");
    info->url = JsonString(json, L"url");
    if (info->version.empty()) {
        delete info;
        return nullptr;
    }
    return info;
}

struct Dlg {
    HINSTANCE inst = nullptr;
    HWND hwnd = nullptr;
    HFONT font = nullptr;
    HFONT bold = nullptr;
    HBRUSH bg = nullptr;
    Phase phase = Phase::Checking;
    UpdateInfo info;
    std::wstring downloadUrl;
    std::wstring newExePath;
    int pct = 0;
    bool done = false;
    bool continueToMain = false;

    HWND title = nullptr;
    HWND notes = nullptr;
    HWND progress = nullptr;
    HWND status = nullptr;
    HWND btnPrimary = nullptr;
    HWND btnExit = nullptr;
};

struct BtnStyle {
    COLORREF normal, hover, pressed, text;
    bool accent = false;
    bool down = false;
    HFONT font = nullptr;
};

static int UScale(int v) {
    static int dpi = [] {
        HDC s = GetDC(nullptr);
        int d = s ? GetDeviceCaps(s, LOGPIXELSY) : 96;
        if (s) ReleaseDC(nullptr, s);
        return d;
    }();
    return MulDiv(v, dpi, 96);
}

static LRESULT CALLBACK UpdBtnProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    BtnStyle* st = (BtnStyle*)GetWindowLongPtrW(h, GWLP_USERDATA);
    switch (msg) {
    case WM_ERASEBKGND:
        return 1; // 自绘按钮，全部在 WM_PAINT 填充，避免闪烁
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        bool enabled = IsWindowEnabled(h);
        COLORREF bg = RGB(52, 52, 52);
        if (st) {
            if (!enabled) bg = RGB(40, 40, 40);
            else if (st->down) bg = st->pressed;
            else if (st->hover) bg = st->hover;
            else bg = st->normal;
        }
        HBRUSH br = CreateSolidBrush(bg);
        HRGN rgn = CreateRoundRectRgn(0, 0, rc.right + 1, rc.bottom + 1,
                                     UScale(6), UScale(6));
        FillRgn(hdc, rgn, br);
        DeleteObject(rgn);
        DeleteObject(br);

        wchar_t text[128] = {0};
        GetWindowTextW(h, text, 128);
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, enabled && st ? st->text : RGB(130, 130, 130));
        HFONT old = (HFONT)SelectObject(hdc, st && st->font ? st->font :
                                            (HFONT)GetStockObject(DEFAULT_GUI_FONT));
        DrawTextW(hdc, text, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(hdc, old);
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
    case WM_LBUTTONDOWN:
        if (st && IsWindowEnabled(h)) { st->down = true; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONUP:
        if (st) {
            bool wasDown = st->down;
            st->down = false;
            InvalidateRect(h, nullptr, FALSE);
            if (wasDown && IsWindowEnabled(h)) {
                RECT rc; GetClientRect(h, &rc);
                if (PtInRect(&rc, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}))
                    SendMessageW(GetParent(h), WM_COMMAND,
                                 MAKEWPARAM(GetDlgCtrlID(h), BN_CLICKED), (LPARAM)h);
            }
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

static HWND MakeUpdButton(HWND parent, int id, const wchar_t* text,
                          int x, int y, int w, int h, bool accent, HFONT font) {
    HWND b = CreateWindowExW(0, L"UpdButton", text,
                             WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                             UScale(x), UScale(y), UScale(w), UScale(h),
                             parent, (HMENU)(INT_PTR)id,
                             GetModuleHandleW(nullptr), nullptr);
    BtnStyle* st = new BtnStyle();
    st->font = font;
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

static HWND MakeUpdLabel(HWND parent, const wchar_t* text, int x, int y,
                         int w, int h, HFONT font, COLORREF color,
                         bool wordBreak = false) {
    DWORD style = WS_CHILD | WS_VISIBLE | SS_LEFT;
    if (wordBreak) style |= SS_EDITCONTROL; // 多行文本按宽度自动换行
    HWND l = CreateWindowExW(0, L"Static", text, style,
                             UScale(x), UScale(y), UScale(w), UScale(h),
                             parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    SendMessageW(l, WM_SETFONT, (WPARAM)font, TRUE);
    SetWindowLongPtrW(l, GWLP_USERDATA, (LONG_PTR)color);
    return l;
}

static void SetStatus(Dlg* d, const wchar_t* text, COLORREF color) {
    SetWindowTextW(d->status, text);
    SetWindowLongPtrW(d->status, GWLP_USERDATA, (LONG_PTR)color);
    InvalidateRect(d->status, nullptr, TRUE);
}

static void StartCheck(Dlg* d);
static void StartDownload(Dlg* d);

static void ApplyReplaceAndExit(Dlg* d) {
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring exeDir = exe;
    size_t slash = exeDir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) exeDir = exeDir.substr(0, slash);

    wchar_t tmp[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring bat = std::wstring(tmp) + L"screenrec_update.bat";

    // 全 ASCII 内容；工作目录设为 EXE 目录，故用相对文件名，避免中文路径编码问题。
    // 1) 等待旧 EXE 可改名（运行中的映像通常可直接重命名，失败则重试）；
    // 2) 移入新 EXE 并启动；3) 旧进程退出后删除 .old 备份；4) 批处理自删。
    const char* content =
        "@echo off\r\n"
        "setlocal\r\n"
        "set /a waits=0\r\n"
        ":wait\r\n"
        "ren \"ScreenRecorder.exe\" \"ScreenRecorder.exe.old\" 2>nul\r\n"
        "if not errorlevel 1 goto moved\r\n"
        "set /a waits+=1\r\n"
        "if %waits% geq 30 goto finish\r\n"
        "timeout /t 1 /nobreak >nul\r\n"
        "goto wait\r\n"
        ":moved\r\n"
        "move /y \"%~1\" \"ScreenRecorder.exe\" >nul\r\n"
        "start \"\" \"ScreenRecorder.exe\"\r\n"
        "set /a tries=0\r\n"
        ":delold\r\n"
        "del /q \"ScreenRecorder.exe.old\" 2>nul\r\n"
        "if not exist \"ScreenRecorder.exe.old\" goto finish\r\n"
        "set /a tries+=1\r\n"
        "if %tries% geq 10 goto finish\r\n"
        "timeout /t 1 /nobreak >nul\r\n"
        "goto delold\r\n"
        ":finish\r\n"
        "del /q \"%~f0\"\r\n";

    HANDLE hf = CreateFileW(bat.c_str(), GENERIC_WRITE, 0, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        WriteFile(hf, content, (DWORD)strlen(content), &wr, nullptr);
        CloseHandle(hf);

        std::wstring cmd = L"cmd.exe /c \"\"" + bat + L"\" \"" +
                           d->newExePath + L"\"\"";
        STARTUPINFOW si{sizeof(si)};
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};
        CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW, nullptr, exeDir.c_str(), &si, &pi);
        if (pi.hProcess) { CloseHandle(pi.hProcess); CloseHandle(pi.hThread); }
    }

    d->continueToMain = false;
    d->done = true;
    PostMessageW(d->hwnd, WM_NULL, 0, 0);
}

static LRESULT CALLBACK UpdDlgProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Dlg* d = (Dlg*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);

    switch (msg) {
    case WM_CREATE: {
        auto* cs = (CREATESTRUCTW*)lp;
        d = (Dlg*)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)d);
        d->hwnd = hwnd;

        d->font = CreateFontW(UScale(20), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                              L"Microsoft YaHei UI");
        d->bold = CreateFontW(UScale(22), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                              L"Microsoft YaHei UI");
        d->bg = CreateSolidBrush(RGB(30, 30, 30));

        int x = 24, w = 492, y = 18;
        d->title = MakeUpdLabel(hwnd, L"正在检查更新…", x, y, w, 30,
                                d->bold, RGB(0, 150, 255));
        y += 38;
        d->notes = MakeUpdLabel(hwnd, L"", x, y, w, 130, d->font,
                               RGB(225, 225, 225), true);
        y += 138;
        d->status = MakeUpdLabel(hwnd, L"", x, y, w, 26, d->font,
                                RGB(180, 180, 180));
        y += 34; // 进度条区域（仅下载阶段绘制）
        y += 18; // 按钮行
        d->btnExit = MakeUpdButton(hwnd, 2, L"退出程序", x, y, 140, 44,
                                   false, d->font);
        d->btnPrimary = MakeUpdButton(hwnd, 1, L"请稍候…", x + w - 150, y,
                                      150, 44, true, d->font);
        EnableWindow(d->btnPrimary, FALSE);

        StartCheck(d);
        return 0;
    }

    case WM_COMMAND: {
        int id = LOWORD(wp);
        int code = HIWORD(wp);
        if (code != BN_CLICKED || !d) return 0;

        if (id == 1) { // 主按钮
            if (d->phase == Phase::CheckFailed) {
                d->phase = Phase::Checking;
                SetWindowTextW(d->title, L"正在检查更新…");
                SetWindowTextW(d->notes, L"");
                SetStatus(d, L"正在连接更新服务器…", RGB(180, 180, 180));
                EnableWindow(d->btnPrimary, FALSE);
                EnableWindow(d->btnExit, FALSE);
                StartCheck(d);
            } else if (d->phase == Phase::Available ||
                       d->phase == Phase::DownloadFailed) {
                StartDownload(d);
            }
        } else if (id == 2) { // 退出 / 离线继续
            if (d->phase == Phase::CheckFailed &&
                UPDATE_ALLOW_OFFLINE_CONTINUE) {
                d->continueToMain = true;
            } else {
                d->continueToMain = false;
            }
            d->done = true;
            PostMessageW(hwnd, WM_NULL, 0, 0);
        }
        return 0;
    }

    case WM_APP_UPD_CHECK: {
        if (!d) return 0;
        if (wp == 1) {
            auto* info = (UpdateInfo*)lp;
            if (info && CmpVersion(info->version, APP_VERSION_W) > 0) {
                d->phase = Phase::Available;
                d->info = *info;
                if (!info->url.empty()) {
                    d->downloadUrl = info->url;
                } else {
                    std::wstring owner = Utf8ToWide(UPDATE_GITHUB_OWNER);
                    std::wstring repo = Utf8ToWide(UPDATE_GITHUB_REPO);
                    d->downloadUrl =
                        L"https://github.com/" + owner + L"/" + repo +
                        L"/releases/latest/download/" +
                        Utf8ToWide(UPDATE_ASSET_NAME);
                }

                std::wstring newTitle = L"发现新版本 " + info->version;
                SetWindowTextW(d->title, newTitle.c_str());
                std::wstring body = info->notes;
                if (body.empty()) body = L"修复问题并优化体验。";
                SetWindowTextW(d->notes, body.c_str());
                SetStatus(d, L"检测到新版本，必须更新后才能继续使用。",
                          RGB(240, 180, 90));
                SetWindowTextW(d->btnPrimary, L"立即更新");
                EnableWindow(d->btnPrimary, TRUE);
                SetWindowTextW(d->btnExit, L"退出程序");
                EnableWindow(d->btnExit, TRUE);
            } else {
                // 已是最新：直接进入主程序
                d->continueToMain = true;
                d->done = true;
                PostMessageW(hwnd, WM_NULL, 0, 0);
            }
            delete info;
        } else {
            auto* err = (std::wstring*)lp;
            d->phase = Phase::CheckFailed;
            SetWindowTextW(d->title, L"无法检查更新");
            std::wstring errMsg = (err && !err->empty())
                ? *err
                : std::wstring(L"无法连接更新服务器。");
            SetWindowTextW(d->notes, errMsg.c_str());
            SetStatus(d, L"可重试；离线时也可继续使用当前版本。",
                      RGB(240, 110, 110));
            SetWindowTextW(d->btnPrimary, L"重试");
            EnableWindow(d->btnPrimary, TRUE);
            if (UPDATE_ALLOW_OFFLINE_CONTINUE)
                SetWindowTextW(d->btnExit, L"继续使用旧版");
            else
                SetWindowTextW(d->btnExit, L"退出程序");
            EnableWindow(d->btnExit, TRUE);
            delete err;
        }
        return 0;
    }

    case WM_APP_UPD_PROGRESS: {
        if (!d) return 0;
        d->pct = (int)wp;
        auto* s = (std::wstring*)lp;
        if (s) {
            SetStatus(d, (L"正在下载更新… " + std::to_wstring(d->pct) + L"%").c_str(),
                      RGB(120, 200, 255));
            delete s;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_APP_UPD_STATUS: {
        if (!d) return 0;
        auto* s = (std::wstring*)lp;
        if (s) {
            SetStatus(d, s->c_str(), RGB(180, 180, 180));
            delete s;
        }
        return 0;
    }

    case WM_APP_UPD_DL: {
        if (!d) return 0;
        if (wp == 1) {
            auto* path = (std::wstring*)lp;
            d->newExePath = path ? *path : L"";
            delete path;
            d->phase = Phase::Replacing;
            d->pct = 100;
            SetStatus(d, L"下载完成，正在替换并重启…", RGB(120, 220, 140));
            EnableWindow(d->btnPrimary, FALSE);
            EnableWindow(d->btnExit, FALSE);
            InvalidateRect(hwnd, nullptr, FALSE);
            ApplyReplaceAndExit(d);
        } else {
            auto* err = (std::wstring*)lp;
            d->phase = Phase::DownloadFailed;
            std::wstring dlErr = (err && !err->empty())
                ? *err
                : std::wstring(L"下载失败。");
            SetStatus(d, dlErr.c_str(), RGB(240, 110, 110));
            SetWindowTextW(d->btnPrimary, L"重新下载");
            EnableWindow(d->btnPrimary, TRUE);
            SetWindowTextW(d->btnExit, L"退出程序");
            EnableWindow(d->btnExit, TRUE);
            delete err;
        }
        return 0;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc; GetClientRect(hwnd, &rc);

        // 进度条仅在下载/校验/替换阶段显示（状态文字下方）
        bool showBar = d && (d->phase == Phase::Downloading ||
                             d->phase == Phase::Verify ||
                             d->phase == Phase::Replacing);
        if (showBar) {
            RECT track{UScale(24), UScale(218), UScale(516), UScale(232)};
            HBRUSH trackBr = CreateSolidBrush(RGB(45, 45, 45));
            HRGN rgn = CreateRoundRectRgn(track.left, track.top, track.right + 1,
                                         track.bottom + 1, UScale(7), UScale(7));
            FillRgn(hdc, rgn, trackBr);
            DeleteObject(rgn);
            DeleteObject(trackBr);

            if (d->pct > 0) {
                RECT fill = track;
                fill.right = track.left +
                    (track.right - track.left) * d->pct / 100;
                if (fill.right > fill.left) {
                    HBRUSH fb = CreateSolidBrush(RGB(0, 120, 215));
                    HRGN fr = CreateRoundRectRgn(fill.left, fill.top, fill.right + 1,
                                                 fill.bottom + 1, UScale(7), UScale(7));
                    FillRgn(hdc, fr, fb);
                    DeleteObject(fr);
                    DeleteObject(fb);
                }
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wp;
        SetBkMode(hdc, TRANSPARENT);
        COLORREF c = (COLORREF)GetWindowLongPtrW((HWND)lp, GWLP_USERDATA);
        if (c == 0) c = RGB(225, 225, 225);
        SetTextColor(hdc, c);
        return (LRESULT)d->bg;
    }

    case WM_CLOSE:
        // 下载/替换过程中禁止关闭，避免半途而废
        if (d && (d->phase == Phase::Downloading ||
                  d->phase == Phase::Verify ||
                  d->phase == Phase::Replacing))
            return 0;
        if (d) {
            d->continueToMain = false;
            d->done = true;
            PostMessageW(hwnd, WM_NULL, 0, 0);
        }
        return 0;

    case WM_DESTROY:
        if (d) {
            if (d->font) DeleteObject(d->font);
            if (d->bold) DeleteObject(d->bold);
            if (d->bg) DeleteObject(d->bg);
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void StartCheck(Dlg* d) {
    HWND hwnd = d->hwnd;
    std::wstring owner = Utf8ToWide(UPDATE_GITHUB_OWNER);
    std::wstring repo = Utf8ToWide(UPDATE_GITHUB_REPO);
    std::wstring url =
        L"https://github.com/" + owner + L"/" + repo +
        L"/releases/latest/download/latest.json";

    // 可选覆盖：设置环境变量 SCREENREC_UPDATE_URL 可指向自建更新清单（测试/私有部署用）。
    wchar_t envUrl[1024] = {0};
    DWORD envLen = GetEnvironmentVariableW(L"SCREENREC_UPDATE_URL", envUrl, 1024);
    if (envLen > 0 && envLen < 1024) url = envUrl;

    std::thread([hwnd, url]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

        std::vector<std::wstring> candidates = BuildCandidates(url);
        UpdateInfo* info = nullptr;
        bool httpSucceeded = false; // 至少有一个源返回了 HTTP 200 且有内容
        for (size_t i = 0; i < candidates.size() && !info; ++i) {
            if (IsWindow(hwnd)) {
                auto* st = new std::wstring(
                    L"正在检查更新（源 " + std::to_wstring(i + 1) + L"/" +
                    std::to_wstring(candidates.size()) + L"）…");
                PostMessageW(hwnd, WM_APP_UPD_STATUS, 0, (LPARAM)st);
            }

            std::string body;
            if (HttpGet(candidates[i], body) && !body.empty()) {
                httpSucceeded = true;
                info = ParseUpdateInfo(Utf8ToWide(body));
            }
        }

        if (info) {
            if (IsWindow(hwnd))
                PostMessageW(hwnd, WM_APP_UPD_CHECK, 1, (LPARAM)info);
            else
                delete info;
        } else {
            std::wstring msg;
            if (httpSucceeded)
                msg = L"更新服务器返回的内容无法识别（可能是镜像缓存了错误页面），请稍后重试。";
            else
                msg = L"无法连接更新服务器（已尝试直连和镜像源）。请检查网络；"
                      L"也可设置环境变量 SCREENREC_MIRRORS 指定可用镜像。";
            auto* e = new std::wstring(msg);
            if (IsWindow(hwnd))
                PostMessageW(hwnd, WM_APP_UPD_CHECK, 0, (LPARAM)e);
            else
                delete e;
        }
        CoUninitialize();
    }).detach();
}

static void StartDownload(Dlg* d) {
    d->phase = Phase::Downloading;
    d->pct = 0;
    SetWindowTextW(d->title, L"正在下载更新…");
    SetStatus(d, L"正在下载更新… 0%", RGB(120, 200, 255));
    EnableWindow(d->btnPrimary, FALSE);
    EnableWindow(d->btnExit, FALSE);
    InvalidateRect(d->hwnd, nullptr, FALSE);

    HWND hwnd = d->hwnd;
    std::wstring url = d->downloadUrl;
    std::wstring sha = d->info.sha256;

    std::thread([hwnd, url, sha]() {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

        std::vector<std::wstring> candidates = BuildCandidates(url);

        wchar_t tmp[MAX_PATH] = {0};
        GetTempPathW(MAX_PATH, tmp);
        std::wstring out = std::wstring(tmp) +
            L"ScreenRecorder_update_" +
            std::to_wstring(GetTickCount64()) + L".exe";

        bool ok = false;
        std::wstring lastErr = L"未知错误";
        for (size_t i = 0; i < candidates.size(); ++i) {
            if (IsWindow(hwnd)) {
                auto* st = new std::wstring(
                    L"正在下载更新（源 " + std::to_wstring(i + 1) + L"/" +
                    std::to_wstring(candidates.size()) + L"）…");
                PostMessageW(hwnd, WM_APP_UPD_STATUS, 0, (LPARAM)st);
            }

            DeleteFileW(out.c_str()); // 清掉上一个源的残留，避免误判

            DownloadCallback* cb = new DownloadCallback(hwnd);
            HRESULT hr = URLDownloadToFileW(nullptr, candidates[i].c_str(),
                                            out.c_str(), 0, cb);
            cb->Release();

            if (FAILED(hr)) {
                lastErr = L"下载失败（错误码 " +
                          std::to_wstring((unsigned long)hr) + L"）";
                continue;
            }

            if (!sha.empty()) {
                std::wstring actual = Sha256File(out);
                if (actual.empty() ||
                    _wcsicmp(actual.c_str(), sha.c_str()) != 0) {
                    // 镜像可能返回 HTML 错误页/缓存了旧包：删除并尝试下一个源
                    lastErr = L"安装包校验失败（SHA256 不一致，可能是镜像返回了错误页面）";
                    DeleteFileW(out.c_str());
                    continue;
                }
            }

            ok = true;
            break;
        }

        if (!ok) {
            std::wstring msg =
                L"所有下载源均失败（" + lastErr + L"）。请检查网络后重试。";
            auto* e = new std::wstring(msg);
            if (IsWindow(hwnd))
                PostMessageW(hwnd, WM_APP_UPD_DL, 0, (LPARAM)e);
            else
                delete e;
            CoUninitialize();
            return;
        }

        auto* path = new std::wstring(out);
        if (IsWindow(hwnd))
            PostMessageW(hwnd, WM_APP_UPD_DL, 1, (LPARAM)path);
        else
            delete path;
        CoUninitialize();
    }).detach();
}

bool RunStartupCheck(HINSTANCE hInst) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = UpdDlgProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = CreateSolidBrush(RGB(30, 30, 30));
        wc.lpszClassName = L"ScreenRecUpdateDlg";
        RegisterClassW(&wc);

        WNDCLASSW bc{};
        bc.lpfnWndProc = UpdBtnProc;
        bc.hInstance = hInst;
        bc.hCursor = LoadCursor(nullptr, IDC_HAND);
        bc.hbrBackground = nullptr;
        bc.lpszClassName = L"UpdButton";
        RegisterClassW(&bc);

        registered = true;
    }

    Dlg d;
    d.inst = hInst;

    int W = UScale(560), H = UScale(360);
    int sx = (GetSystemMetrics(SM_CXSCREEN) - W) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - H) / 3;

    d.hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, L"ScreenRecUpdateDlg",
                             L"软件更新",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                             sx, sy, W, H, nullptr, nullptr, hInst, &d);
    if (!d.hwnd) return true; // 创建失败不阻塞启动

    ShowWindow(d.hwnd, SW_SHOW);
    UpdateWindow(d.hwnd);

    MSG msg;
    while (!d.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(d.hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (d.hwnd && IsWindow(d.hwnd)) DestroyWindow(d.hwnd);
    return d.continueToMain;
}

} // namespace update
