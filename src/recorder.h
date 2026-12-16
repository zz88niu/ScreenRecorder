#pragma once
#include "common.h"
#include "audio.h"
#include <memory>
#include <thread>
#include <atomic>

class Recorder {
public:
    Recorder() = default;
    ~Recorder() { Stop(); }

    bool Start(const RecordParams& p, const std::wstring& ffmpegExe, std::wstring& err);
    void Stop();

    bool IsRunning() const { return m_running.load(); }
    bool HasExited(DWORD* exitCode = nullptr);
    DWORD64 ElapsedMs() const;
    std::wstring OutputFile() const { return m_outFile; }
    std::wstring LogFile() const { return m_logFile; }

private:
    void CloseHandles();

    RecordParams m_params;
    std::wstring m_outFile;
    std::wstring m_logFile;
    std::wstring m_pipeName;

    HANDLE m_proc = nullptr;
    HANDLE m_stdinWrite = nullptr;
    HANDLE m_audioPipe = nullptr;
    HANDLE m_logFileHandle = nullptr;
    HANDLE m_connectedEvent = nullptr;
    std::thread m_connectThread;

    std::unique_ptr<AudioMixer> m_mixer;
    std::atomic<bool> m_running{false};
    std::atomic<int> m_sinkCalls{0};
    DWORD64 m_startTick = 0;
};
