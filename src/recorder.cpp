#include "recorder.h"
#include <sstream>
#include <iomanip>

static std::wstring Num(int v) { return std::to_wstring(v); }

void Recorder::CloseHandles() {
    if (m_stdinWrite) { CloseHandle(m_stdinWrite); m_stdinWrite = nullptr; }
    if (m_audioPipe) { CloseHandle(m_audioPipe); m_audioPipe = nullptr; }
    if (m_logFileHandle) { CloseHandle(m_logFileHandle); m_logFileHandle = nullptr; }
    if (m_proc) { CloseHandle(m_proc); m_proc = nullptr; }
}

bool Recorder::Start(const RecordParams& p, const std::wstring& ffmpegExe,
                     std::wstring& err) {
    if (m_running.load()) {
        err = L"已经在录制中";
        return false;
    }
    m_params = p;

    // 输出目录与文件名
    std::wstring dir = p.outFile;
    size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        std::wstring folder = dir.substr(0, slash);
        CreateDirectoryW(folder.c_str(), nullptr);
    }
    m_outFile = p.outFile;
    m_logFile = util::ExeDir() + L"\\ffmpeg_last.log";

    int w = p.region.right - p.region.left;
    int h = p.region.bottom - p.region.top;
    w &= ~1; // yuv420p 要求偶数
    h &= ~1;
    if (w < 2 || h < 2) {
        err = L"录制区域太小（至少 2×2 像素）";
        return false;
    }

    bool hasAudio = p.hasSys || p.hasMic;
    util::DbgReset();
    util::DbgLog(L"Start: region=" + std::to_wstring(p.region.left) + L"," +
                 std::to_wstring(p.region.top) + L" " + std::to_wstring(w) + L"x" +
                 std::to_wstring(h) + L" fps=" + std::to_wstring(p.fps) +
                 L" audio=" + (hasAudio ? L"1" : L"0") +
                 L" sys=" + (p.hasSys ? L"1" : L"0") +
                 L" mic=" + (p.hasMic ? L"1" : L"0"));

    // 音频命名管道
    if (hasAudio) {
        m_pipeName = L"\\\\.\\pipe\\ScreenRecAudio_" +
                     std::to_wstring(GetCurrentProcessId());
        m_audioPipe = CreateNamedPipeW(
            m_pipeName.c_str(),
            PIPE_ACCESS_OUTBOUND,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            1, 1 << 20, 1 << 20, 0, nullptr);
        if (m_audioPipe == INVALID_HANDLE_VALUE) {
            m_audioPipe = nullptr;
            err = L"创建音频管道失败";
            CloseHandles();
            return false;
        }
    }

    // ffmpeg 日志文件（可继承）
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    m_logFileHandle = CreateFileW(m_logFile.c_str(), GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (m_logFileHandle == INVALID_HANDLE_VALUE) {
        m_logFileHandle = nullptr;
    }

    // stdin 管道（用于发送 q 优雅停止）
    HANDLE stdinRead = nullptr;
    if (!CreatePipe(&stdinRead, &m_stdinWrite, &sa, 0)) {
        err = L"创建标准输入管道失败";
        CloseHandles();
        return false;
    }
    SetHandleInformation(m_stdinWrite, HANDLE_FLAG_INHERIT, 0);

    // 组装命令行
    std::wstring cmd;
    cmd += L"\"" + ffmpegExe + L"\" -y -hide_banner -loglevel warning ";
    cmd += L"-f gdigrab -framerate " + Num(p.fps) +
           L" -offset_x " + Num(p.region.left) +
           L" -offset_y " + Num(p.region.top) +
           L" -video_size " + Num(w) + L"x" + Num(h) +
           L" -draw_mouse 1 -i desktop ";

    if (hasAudio) {
        cmd += L"-f s16le -ar 48000 -ac 2 -i \"" +
               m_pipeName + L"\" ";
    }

    cmd += L"-map 0:v:0 ";
    if (hasAudio) cmd += L"-map 1:a:0 ";
    cmd += L"-c:v libx264 -preset " + std::wstring(p.preset) +
           L" -crf " + Num(p.crf) +
           L" -pix_fmt yuv420p -r " + Num(p.fps) + L" ";
    if (hasAudio) {
        cmd += L"-c:a aac -b:a 192k -ar 48000 -ac 2 ";
    }
    cmd += L"-movflags +faststart \"" + m_outFile + L"\"";
    util::DbgLog(L"CMD: " + cmd);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = stdinRead;
    si.hStdOutput = m_logFileHandle ? m_logFileHandle : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = m_logFileHandle ? m_logFileHandle : GetStdHandle(STD_ERROR_HANDLE);

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(0);

    BOOL ok = CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
                              CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(stdinRead);
    if (m_logFileHandle) {
        CloseHandle(m_logFileHandle);
        m_logFileHandle = nullptr;
    }

    if (!ok) {
        err = L"启动 ffmpeg 失败，错误码 " + Num(GetLastError());
        util::DbgLog(L"CreateProcess FAILED err=" + Num(GetLastError()));
        CloseHandles();
        return false;
    }
    util::DbgLog(L"ffmpeg launched pid=" + Num(pi.dwProcessId));

    m_proc = pi.hProcess;
    CloseHandle(pi.hThread);

    // 等待 ffmpeg 连接音频管道（阻塞连接放独立线程，避免 overlapped 写兼容问题）
    if (hasAudio) {
        m_connectedEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        m_connectThread = std::thread([this]() {
            ConnectNamedPipe(m_audioPipe, nullptr);
            if (m_connectedEvent) SetEvent(m_connectedEvent);
        });

        HANDLE waits[2] = {m_proc, m_connectedEvent};
        DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 10000);
        util::DbgLog(L"pipe wait wr=" + Num(wr));

        DWORD exitCode = 0;
        bool exited = GetExitCodeProcess(m_proc, &exitCode) &&
                      exitCode != STILL_ACTIVE;
        if (exited) util::DbgLog(L"ffmpeg exited early code=" + Num(exitCode));

        // 取消阻塞中的 ConnectNamedPipe 并回收线程，避免 UI 线程 join 死等
        auto cancelConnect = [&]() {
            if (m_audioPipe) CancelIoEx(m_audioPipe, nullptr);
            if (m_connectThread.joinable()) m_connectThread.join();
            if (m_connectedEvent) {
                CloseHandle(m_connectedEvent);
                m_connectedEvent = nullptr;
            }
        };

        if (wr == WAIT_OBJECT_0 || exited) {
            cancelConnect();
            if (m_audioPipe) { CloseHandle(m_audioPipe); m_audioPipe = nullptr; }
            err = L"ffmpeg 启动后立即退出。日志：\n" +
                  util::ReadFileTail(m_logFile);
            CloseHandles();
            return false;
        }

        if (wr != WAIT_OBJECT_0 + 1) {
            cancelConnect();
            if (m_audioPipe) { CloseHandle(m_audioPipe); m_audioPipe = nullptr; }
            err = L"ffmpeg 音频管道连接超时";
            if (m_proc) { TerminateProcess(m_proc, 1); WaitForSingleObject(m_proc, 3000); }
            CloseHandles();
            return false;
        }

        if (m_connectThread.joinable()) m_connectThread.join();
        if (m_connectedEvent) { CloseHandle(m_connectedEvent); m_connectedEvent = nullptr; }

        m_mixer = std::make_unique<AudioMixer>();
        m_sinkCalls.store(0);
        bool mixOk = m_mixer->Start(
            p.hasSys ? p.sysDev : L"",
            p.hasMic ? p.micDev : L"",
            p.sysVol, p.micVol, 48000,
            [this](const int16_t* data, size_t frames) {
                if (!m_audioPipe) return;
                DWORD written = 0;
                BOOL wok = WriteFile(m_audioPipe, data,
                          (DWORD)(frames * 2 * sizeof(int16_t)),
                          &written, nullptr);
                int n = ++m_sinkCalls;
                if (!wok) {
                    util::DbgLog(L"sink write FAILED #" + Num(n) +
                                 L" err=" + Num(GetLastError()));
                } else if (n <= 3) {
                    util::DbgLog(L"sink #" + Num(n) + L" frames=" +
                                 Num((int)frames) + L" written=" +
                                 Num((int)written));
                }
            });
        util::DbgLog(L"mixer Start ok=" + std::wstring(mixOk ? L"1" : L"0"));
        if (!mixOk) {
            err = L"音频设备打开失败，请检查系统声音/麦克风选择";
            TerminateProcess(m_proc, 1);
            WaitForSingleObject(m_proc, 3000);
            CloseHandles();
            return false;
        }
    }

    m_startTick = GetTickCount64();
    m_running.store(true);
    return true;
}

void Recorder::Stop() {
    if (!m_running.load() && !m_proc) return;
    util::DbgLog(L"Stop enter, sinkCalls=" + Num(m_sinkCalls.load()));

    if (m_mixer) {
        m_mixer->Stop();
        m_mixer.reset();
        util::DbgLog(L"mixer stopped");
    }

    // 关闭音频管道写端，让 ffmpeg 的音频输入收到 EOF，避免其阻塞在读取上
    if (m_audioPipe) {
        CloseHandle(m_audioPipe);
        m_audioPipe = nullptr;
        util::DbgLog(L"audio pipe closed");
    }

    if (m_stdinWrite) {
        DWORD written = 0;
        SetLastError(0);
        BOOL qok = WriteFile(m_stdinWrite, "q", 1, &written, nullptr);
        if (qok) {
            util::DbgLog(L"write q ok, written=" + Num((int)written));
        } else {
            util::DbgLog(L"write q FAILED err=" + Num(GetLastError()));
        }
    }

    if (m_proc) {
        DWORD wr = WaitForSingleObject(m_proc, 8000);
        util::DbgLog(L"wait ffmpeg wr=" + Num(wr));
        if (wr != WAIT_OBJECT_0) {
            util::DbgLog(L"timeout, TerminateProcess");
            TerminateProcess(m_proc, 1);
            WaitForSingleObject(m_proc, 3000);
        } else {
            DWORD ec = 0;
            GetExitCodeProcess(m_proc, &ec);
            util::DbgLog(L"ffmpeg exited code=" + Num(ec));
        }
    }

    CloseHandles();
    m_running.store(false);
    util::DbgLog(L"Stop done");
}

bool Recorder::HasExited(DWORD* exitCode) {
    if (!m_proc) return true;
    DWORD code = 0;
    if (!GetExitCodeProcess(m_proc, &code)) return true;
    if (exitCode) *exitCode = code;
    return code != STILL_ACTIVE;
}

DWORD64 Recorder::ElapsedMs() const {
    if (!m_running.load()) return 0;
    return GetTickCount64() - m_startTick;
}
