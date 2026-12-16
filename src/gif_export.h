#pragma once
#include "common.h"
#include <atomic>
#include <thread>

// GIF 导出参数
struct GifOptions {
    std::wstring ffmpeg;          // ffmpeg.exe 完整路径
    std::wstring src;             // 源视频
    std::wstring dst;             // 输出 .gif
    int width = 480;             // 输出宽度，0 = 保持原始宽度
    int fps = 15;                // 帧率
};

struct GifResult {
    bool ok = false;
    bool canceled = false;
    std::wstring message;        // 成功/失败/取消的说明
    std::wstring dst;
};

// 后台线程 -> 对话框
// wParam=百分比 0..100，lParam=new std::wstring(阶段文案)，接收方 delete
#define WM_APP_GIF_PROGRESS (WM_APP + 3)
// wParam=1 成功 / 0 失败或取消，lParam=new GifResult，接收方 delete
#define WM_APP_GIF_DONE     (WM_APP + 4)

// 单任务 GIF 导出器：内部用 ffmpeg 调色板两步法，可取消。
// 所有 UI 通知都通过 PostMessage 发到 notify 窗口。
class GifExporter {
public:
    GifExporter() = default;
    ~GifExporter() { CancelAndJoin(); }

    void Start(HWND notify, const GifOptions& opt);
    void Cancel();
    void CancelAndJoin();
    bool Running() const { return m_running.load(); }

private:
    void Run();
    void PostProgress(int percent, const wchar_t* stage);
    void PostDone(bool ok, bool canceled, const std::wstring& msg);

    HWND m_notify = nullptr;
    GifOptions m_opt;
    std::thread m_thread;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_cancel{false};
    std::atomic<HANDLE> m_proc{nullptr}; // 当前 ffmpeg 进程，用于取消
};
