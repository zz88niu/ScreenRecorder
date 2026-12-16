#pragma once
#include "common.h"
#include <vector>
#include <string>
#include <thread>
#include <mutex>
#include <deque>
#include <atomic>
#include <functional>
#include <memory>

struct AudioDeviceInfo {
    std::wstring id;
    std::wstring name;
};

// render=true 枚举播放设备（用于系统声 loopback）；false 枚举录音设备（麦克风）
std::vector<AudioDeviceInfo> EnumAudioDevices(bool render);

// 线性重采样 + 声道下混，输入任意声道/采样率的 float，输出立体声目标采样率
class LinearResampler {
public:
    LinearResampler(int srcCh, int dstCh, int srcRate, int dstRate);
    void Process(const float* in, int frames, std::vector<float>& out);
private:
    int m_srcCh, m_dstCh;
    double m_ratio; // 每个输出帧消耗的输入帧数
    std::vector<float> m_buf; // 交错输入
    double m_pos = 0.0;       // 下一输出对应的输入位置
};

// 单路 WASAPI 采集（loopback 或麦克风），输出 48k 立体声 float 队列
class AudioSource {
public:
    AudioSource() = default;
    ~AudioSource() { Stop(); }

    bool Open(const std::wstring& deviceId, bool loopback, int dstRate);
    void Start();
    void Stop();
    void SetVolume(double v) { m_volume = v; }

    std::mutex queueMtx;
    std::deque<float> queue; // 交错立体声

private:
    void ThreadProc();
    void AppendResampled(const float* data, int frames, int srcCh, int srcRate);

    std::wstring m_id;
    bool m_loopback = false;
    int m_dstRate = 48000;
    double m_volume = 1.0;
    std::atomic<bool> m_running{false};
    std::thread m_thread;
};

// 系统声 + 麦克风混音，输出 s16le 交错 PCM 到 sink（通常是命名管道写句柄）
class AudioMixer {
public:
    using Sink = std::function<void(const int16_t*, size_t frames)>;

    bool Start(const std::wstring& sysId, const std::wstring& micId,
               double sysVol, double micVol, int rate, Sink sink);
    void Stop();
    bool Running() const { return m_running.load(); }

private:
    void MixLoop();

    std::unique_ptr<AudioSource> m_sys, m_mic;
    std::thread m_mixThread;
    std::atomic<bool> m_running{false};
    int m_rate = 48000;
    Sink m_sink;
};
