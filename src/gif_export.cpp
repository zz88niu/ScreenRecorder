#include "gif_export.h"

#include <vector>
#include <string>
#include <cstdio>
#include <algorithm>

namespace {

std::wstring Q(const std::wstring& s) { return L"\"" + s + L"\""; }

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(),
                                nullptr, 0, nullptr, nullptr);
    std::string b(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(),
                        &b[0], n, nullptr, nullptr);
    return b;
}

void AppendLog(const std::wstring& path, const std::string& text) {
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(h, text.data(), (DWORD)text.size(), &wr, nullptr);
    CloseHandle(h);
}

// 从 "Duration: 00:00:10.40," 解析秒数
double ParseDuration(const std::string& seg) {
    size_t p = seg.find("Duration:");
    if (p == std::string::npos) return 0.0;
    p += 9;
    while (p < seg.size() && (seg[p] == ' ' || seg[p] == '\t')) ++p;
    int h = 0, m = 0;
    double sec = 0.0;
    if (sscanf_s(seg.c_str() + p, "%d:%d:%lf", &h, &m, &sec) == 3)
        return h * 3600.0 + m * 60.0 + sec;
    return 0.0;
}

// 从 "time=00:00:03.21" 解析秒数
double ParseTime(const std::string& seg) {
    size_t p = seg.find("time=");
    if (p == std::string::npos) return -1.0;
    p += 5;
    int h = 0, m = 0;
    double sec = 0.0;
    if (sscanf_s(seg.c_str() + p, "%d:%d:%lf", &h, &m, &sec) == 3)
        return h * 3600.0 + m * 60.0 + sec;
    return -1.0;
}

struct StepResult {
    DWORD code = 1;
    std::string output;
};

// 运行单个 ffmpeg 步骤，stderr 按 \r/\n 切段回调；返回退出码与全部输出。
StepResult RunFfmpeg(const std::wstring& exe, const std::wstring& args,
                     const std::wstring& logPath,
                     const std::function<void(const std::string&)>& onSegment,
                     std::atomic<HANDLE>& procSlot,
                     const std::atomic<bool>& cancel) {
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return {};
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdError = wr;
    si.hStdOutput = wr;
    si.hStdInput = nullptr;

    PROCESS_INFORMATION pi{};
    std::wstring cmd = Q(exe) + L" " + args;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);

    BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        AppendLog(logPath, "\r\n[CreateProcess failed] " + WideToUtf8(cmd) + "\r\n");
        return {};
    }

    procSlot.store(pi.hProcess);

    std::string all, line;
    char tmp[4096];
    DWORD n = 0;
    while (ReadFile(rd, tmp, sizeof(tmp), &n, nullptr) && n > 0) {
        all.append(tmp, n);
        line.append(tmp, n);
        size_t pos;
        while ((pos = line.find_first_of("\r\n")) != std::string::npos) {
            std::string seg = line.substr(0, pos);
            line.erase(0, pos + 1);
            if (onSegment && !seg.empty()) onSegment(seg);
        }
        if (cancel.load()) {
            TerminateProcess(pi.hProcess, 1);
            break;
        }
    }
    if (!line.empty() && onSegment) onSegment(line);

    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CloseHandle(rd);
    procSlot.store(nullptr);

    AppendLog(logPath, "\r\n> " + WideToUtf8(cmd) + "\r\n" + all + "\r\n");
    return {code, all};
}

std::wstring TailUtf8(const std::string& s, size_t maxBytes = 900) {
    std::string t = s;
    if (t.size() > maxBytes) t = t.substr(t.size() - maxBytes);
    return Utf8ToWide(t);
}

} // namespace

void GifExporter::Start(HWND notify, const GifOptions& opt) {
    if (m_running.load()) return;
    m_notify = notify;
    m_opt = opt;
    m_cancel.store(false);
    m_running.store(true);
    m_thread = std::thread(&GifExporter::Run, this);
}

void GifExporter::Cancel() {
    m_cancel.store(true);
    HANDLE p = m_proc.load();
    if (p) TerminateProcess(p, 1);
}

void GifExporter::CancelAndJoin() {
    Cancel();
    if (m_thread.joinable()) m_thread.join();
    m_running.store(false);
}

void GifExporter::PostProgress(int percent, const wchar_t* stage) {
    if (!m_notify || !IsWindow(m_notify)) return;
    auto* s = new std::wstring(stage ? stage : L"");
    PostMessageW(m_notify, WM_APP_GIF_PROGRESS, (WPARAM)percent, (LPARAM)s);
}

void GifExporter::PostDone(bool ok, bool canceled, const std::wstring& msg) {
    if (!m_notify || !IsWindow(m_notify)) return;
    auto* r = new GifResult;
    r->ok = ok;
    r->canceled = canceled;
    r->message = msg;
    r->dst = m_opt.dst;
    PostMessageW(m_notify, WM_APP_GIF_DONE, ok ? 1 : 0, (LPARAM)r);
}

void GifExporter::Run() {
    const std::wstring logPath = util::ExeDir() + L"\\gif_last.log";
    AppendLog(logPath, "\r\n==== GIF export " +
              WideToUtf8(util::Timestamp()) + " ====\r\n");

    auto fail = [&](const std::wstring& msg) {
        m_running.store(false);
        PostDone(false, false, msg);
    };

    if (m_opt.ffmpeg.empty() || !util::FileExists(m_opt.ffmpeg)) {
        fail(L"未找到 ffmpeg.exe，请先在主界面下载或手动选择。");
        return;
    }
    if (m_opt.src.empty() || !util::FileExists(m_opt.src)) {
        fail(L"源视频不存在，请重新选择。");
        return;
    }
    if (m_opt.dst.empty()) {
        fail(L"请指定输出 GIF 路径。");
        return;
    }

    // 输出目录不存在则尝试创建（只建最后一级）
    {
        size_t slash = m_opt.dst.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            std::wstring dir = m_opt.dst.substr(0, slash);
            if (!dir.empty() && GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES)
                CreateDirectoryW(dir.c_str(), nullptr);
        }
    }

    wchar_t tmp[MAX_PATH] = {0};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring palette = std::wstring(tmp) +
        L"screenrec_gif_" + std::to_wstring(GetCurrentThreadId()) + L".png";

    std::wstring vf = L"fps=" + std::to_wstring(m_opt.fps);
    if (m_opt.width > 0)
        vf += L",scale=" + std::to_wstring(m_opt.width) + L":-2:flags=lanczos";

    double duration = 0.0;
    int lastPct = -1;

    // 第一步：生成调色板
    PostProgress(4, L"正在分析视频并生成调色板…");
    std::wstring args1 =
        L"-y -hide_banner -i " + Q(m_opt.src) +
        L" -vf " + Q(vf + L",palettegen=stats_mode=diff") +
        L" -update 1 " + Q(palette);

    StepResult r1 = RunFfmpeg(
        m_opt.ffmpeg, args1, logPath,
        [&](const std::string& seg) {
            if (duration <= 0.0) {
                double d = ParseDuration(seg);
                if (d > 0.0) duration = d;
            }
        },
        m_proc, m_cancel);

    if (m_cancel.load()) {
        DeleteFileW(palette.c_str());
        m_running.store(false);
        PostDone(false, true, L"已取消导出。");
        return;
    }
    if (r1.code != 0 || !util::FileExists(palette)) {
        DeleteFileW(palette.c_str());
        std::wstring tail = TailUtf8(r1.output);
        fail(L"生成调色板失败（ffmpeg 退出码 " +
             std::to_wstring(r1.code) + L"）。\n\n" + tail);
        return;
    }

    // 第二步：用第一步生成的调色板编码 GIF
    PostProgress(10, L"正在编码 GIF…");
    std::wstring args2 =
        L"-y -hide_banner -i " + Q(m_opt.src) +
        L" -i " + Q(palette) +
        L" -lavfi " +
        Q(vf + L"[x];[x][1:v]paletteuse=dither=bayer:bayer_scale=3") +
        L" " + Q(m_opt.dst);

    StepResult r2 = RunFfmpeg(
        m_opt.ffmpeg, args2, logPath,
        [&](const std::string& seg) {
            if (duration <= 0.0) {
                double d = ParseDuration(seg);
                if (d > 0.0) duration = d;
            }
            double t = ParseTime(seg);
            if (t >= 0.0 && duration > 0.0) {
                int pct = 10 + (int)(89.0 * std::min(1.0, t / duration));
                pct = std::max(10, std::min(99, pct));
                if (pct != lastPct) {
                    lastPct = pct;
                    PostProgress(pct, L"正在编码 GIF…");
                }
            }
        },
        m_proc, m_cancel);

    DeleteFileW(palette.c_str());

    if (m_cancel.load()) {
        DeleteFileW(m_opt.dst.c_str());
        m_running.store(false);
        PostDone(false, true, L"已取消导出。");
        return;
    }

    if (r2.code != 0 || !util::FileExists(m_opt.dst)) {
        std::wstring tail = TailUtf8(r2.output);
        fail(L"GIF 编码失败（ffmpeg 退出码 " +
             std::to_wstring(r2.code) + L"）。\n\n" + tail);
        return;
    }

    ULARGE_INTEGER sz{};
    HANDLE hf = CreateFileW(m_opt.dst.c_str(), GENERIC_READ, FILE_SHARE_READ,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        GetFileSizeEx(hf, (LARGE_INTEGER*)&sz);
        CloseHandle(hf);
    }
    if (sz.QuadPart == 0) {
        fail(L"导出的 GIF 文件为空。");
        return;
    }

    PostProgress(100, L"完成");
    m_running.store(false);
    PostDone(true, false,
             L"GIF 已导出：" + m_opt.dst + L"（" +
             util::FormatSize(sz.QuadPart) + L"）");
}
