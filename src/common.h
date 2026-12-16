#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <string>
#include <vector>
#include <functional>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdarg>

// ================= 版本与自动更新配置 =================
// 发版时修改 APP_VERSION（点分数字），并把 UPDATE_GITHUB_OWNER/REPO 改成你的仓库。
#define APP_VERSION_W L"1.1.0"
#define APP_VERSION_A "1.1.0"

// GitHub Releases 仓库（公开仓库，无需 token）。
// 每次发布需上传：ScreenRecorder.exe、latest.json（见 release.ps1）。
#define UPDATE_GITHUB_OWNER "zz88niu"
#define UPDATE_GITHUB_REPO  "ScreenRecorder"
#define UPDATE_ASSET_NAME   "ScreenRecorder.exe"
// 网络检查失败时是否允许“继续使用旧版”。true=允许（断网不锁死）；false=失败也只能退出/重试。
#define UPDATE_ALLOW_OFFLINE_CONTINUE 1

// GitHub 清单/安装包的镜像前缀，按顺序尝试，拼在原始 URL 前面（如
// https://ghproxy.net/https://github.com/...）。留空 "" 表示只用直连。
// 公共镜像由第三方维护、可能失效；也可用环境变量 SCREENREC_MIRRORS（分号或逗号分隔）覆盖。
#define UPDATE_MIRROR_LIST "https://ghproxy.net/;https://gh-proxy.com/;https://ghfast.top/"

// 全局配置（config.ini 持久化，放在 EXE 同级目录）
struct AppConfig {
    int   fps = 30;                 // 15/24/30/60
    int   quality = 2;              // 0高(CRF18) 1中(23) 2低(28)
    int   preset = 0;              // 0 ultrafast 1 veryfast 2 fast 3 medium
    std::wstring outDir;            // 输出目录
    bool  sysOn = true;             // 系统声音
    bool  micOn = true;             // 麦克风
    std::wstring sysDev;            // 渲染端点 ID（loopback）
    std::wstring micDev;            // 捕获端点 ID
    int   sysVol = 100;
    int   micVol = 100;
    bool  useRegion = false;        // 是否已选择区域
    RECT  region{0,0,0,0};         // 主显示器坐标
    bool  hotkeys = true;
    std::wstring ffmpegPath;        // 手动指定的 ffmpeg.exe
    int   gifWidth = 480;           // GIF 导出宽度，0=原始
    int   gifFps = 15;              // GIF 导出帧率
};

// 录制参数（传给录制引擎）
struct RecordParams {
    RECT  region{};
    int   fps = 30;
    int   crf = 23;
    const wchar_t* preset = L"ultrafast";
    std::wstring outFile;
    bool  hasSys = false;
    bool  hasMic = false;
    std::wstring sysDev;
    std::wstring micDev;
    double sysVol = 1.0;
    double micVol = 1.0;
};

namespace util {

inline std::wstring ExeDir() {
    wchar_t buf[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf);
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : p.substr(0, pos);
}

inline std::wstring ConfigPath() { return ExeDir() + L"\\config.ini"; }

inline std::wstring DefaultOutDir() {
    std::wstring d = ExeDir() + L"\\Recordings";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

inline bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// 在 EXE 目录、third_party 目录、PATH 中查找 ffmpeg.exe
inline std::wstring FindFfmpeg(const std::wstring& manual) {
    if (!manual.empty() && FileExists(manual)) return manual;
    std::wstring dir = ExeDir();
    const wchar_t* candidates[] = {
        L"\\ffmpeg.exe",
        L"\\third_party\\ffmpeg.exe",
        L"\\..\\third_party\\ffmpeg.exe",
    };
    for (auto c : candidates) {
        std::wstring p = dir + c;
        if (FileExists(p)) return p;
    }
    // PATH 查找（手动遍历，避免 SearchPath 签名差异）
    wchar_t pathBuf[32768] = {0};
    DWORD n = GetEnvironmentVariableW(L"PATH", pathBuf, 32768);
    if (n > 0 && n < 32768) {
        const wchar_t* p = pathBuf;
        while (*p) {
            const wchar_t* semi = wcschr(p, L';');
            std::wstring dir2 = semi ? std::wstring(p, semi) : std::wstring(p);
            if (!dir2.empty()) {
                std::wstring cand = dir2 + L"\\ffmpeg.exe";
                if (FileExists(cand)) return cand;
            }
            if (!semi) break;
            p = semi + 1;
        }
    }
    return L"";
}

inline std::wstring Timestamp() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t b[32];
    swprintf_s(b, L"%04d%02d%02d_%02d%02d%02d",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}

inline std::wstring FormatDuration(DWORD ms) {
    DWORD s = ms / 1000;
    wchar_t b[32];
    swprintf_s(b, L"%02lu:%02lu:%02lu", s / 3600, (s % 3600) / 60, s % 60);
    return b;
}

inline std::wstring FormatSize(unsigned long long bytes) {
    const wchar_t* u[] = {L"B", L"KB", L"MB", L"GB"};
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024.0 && i < 3) { v /= 1024.0; ++i; }
    wchar_t b[64];
    swprintf_s(b, L"%.1f %s", v, u[i]);
    return b;
}

// 读取文件尾部文本（ffmpeg 错误日志）
inline std::wstring ReadFileTail(const std::wstring& path, size_t maxChars = 1500) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz)) { CloseHandle(h); return L""; }
    LONGLONG off = sz.QuadPart > (LONGLONG)maxChars * 2
                       ? sz.QuadPart - (LONGLONG)maxChars * 2 : 0;
    SetFilePointerEx(h, *(LARGE_INTEGER*)&off, nullptr, FILE_BEGIN);
    char buf[4096] = {0};
    DWORD read = 0;
    std::string raw;
    while (ReadFile(h, buf, sizeof(buf) - 1, &read, nullptr) && read) {
        raw.append(buf, read);
        if (raw.size() > maxChars * 2) break;
    }
    CloseHandle(h);
    int len = MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), nullptr, 0);
    std::wstring w(len, 0);
    MultiByteToWideChar(CP_UTF8, 0, raw.c_str(), (int)raw.size(), &w[0], len);
    if (w.size() > maxChars) w = w.substr(w.size() - maxChars);
    return w;
}

// 轻量诊断日志（EXE 目录 debug.log）
inline void DbgReset() {
    HANDLE h = CreateFileW((ExeDir() + L"\\debug.log").c_str(), GENERIC_WRITE,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
}

inline void DbgLog(const std::wstring& msg) {
    HANDLE h = CreateFileW((ExeDir() + L"\\debug.log").c_str(),
                           FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME st; GetLocalTime(&st);
    char head[64];
    int n = snprintf(head, sizeof(head), "[%02d:%02d:%02d.%03d] ",
                     st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    DWORD wr = 0;
    if (n > 0) WriteFile(h, head, (DWORD)n, &wr, nullptr);
    int len = WideCharToMultiByte(CP_UTF8, 0, msg.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len > 0) {
        std::string b(len, '\0');
        WideCharToMultiByte(CP_UTF8, 0, msg.c_str(), -1, &b[0], len, nullptr, nullptr);
        WriteFile(h, b.data(), (DWORD)(len - 1), &wr, nullptr);
    }
    WriteFile(h, "\r\n", 2, &wr, nullptr);
    CloseHandle(h);
}

} // namespace util
