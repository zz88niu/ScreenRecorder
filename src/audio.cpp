#include "audio.h"
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <cmath>
#include <cstring>
#include <chrono>
#include <algorithm>

#pragma comment(lib, "ole32.lib")

// ---------------- 设备枚举 ----------------

std::vector<AudioDeviceInfo> EnumAudioDevices(bool render) {
    std::vector<AudioDeviceInfo> result;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool needUninit = SUCCEEDED(hr);

    IMMDeviceEnumerator* en = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator), (void**)&en)) && en) {
        IMMDeviceCollection* coll = nullptr;
        EDataFlow flow = render ? eRender : eCapture;
        if (SUCCEEDED(en->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &coll)) && coll) {
            UINT count = 0;
            coll->GetCount(&count);
            for (UINT i = 0; i < count; ++i) {
                IMMDevice* dev = nullptr;
                if (FAILED(coll->Item(i, &dev)) || !dev) continue;

                LPWSTR id = nullptr;
                if (SUCCEEDED(dev->GetId(&id)) && id) {
                    AudioDeviceInfo info;
                    info.id = id;
                    IPropertyStore* props = nullptr;
                    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
                        PROPVARIANT pv;
                        PropVariantInit(&pv);
                        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) &&
                            pv.vt == VT_LPWSTR && pv.pwszVal) {
                            info.name = pv.pwszVal;
                        }
                        PropVariantClear(&pv);
                        props->Release();
                    }
                    if (info.name.empty()) info.name = id;
                    result.push_back(std::move(info));
                    CoTaskMemFree(id);
                }
                dev->Release();
            }
            coll->Release();
        }
        en->Release();
    }

    if (needUninit) CoUninitialize();
    return result;
}

// ---------------- 线性重采样 ----------------

LinearResampler::LinearResampler(int srcCh, int dstCh, int srcRate, int dstRate)
    : m_srcCh(srcCh), m_dstCh(dstCh), m_ratio((double)srcRate / dstRate) {}

void LinearResampler::Process(const float* in, int frames, std::vector<float>& out) {
    if (frames <= 0 || !in) return;
    size_t oldFrames = m_buf.size() / m_srcCh;
    m_buf.insert(m_buf.end(), in, in + (size_t)frames * m_srcCh);

    int total = (int)(m_buf.size() / m_srcCh);
    while (true) {
        int i0 = (int)std::floor(m_pos);
        double frac = m_pos - i0;
        if (i0 + 1 >= total) break;

        for (int c = 0; c < m_dstCh; ++c) {
            double a = 0, b = 0;
            if (m_srcCh == 1) {
                a = m_buf[(size_t)i0 * m_srcCh];
                b = m_buf[(size_t)(i0 + 1) * m_srcCh];
            } else {
                // 先下混为单声道
                double sa = 0, sb = 0;
                for (int k = 0; k < m_srcCh; ++k) {
                    sa += m_buf[(size_t)i0 * m_srcCh + k];
                    sb += m_buf[(size_t)(i0 + 1) * m_srcCh + k];
                }
                a = sa / m_srcCh;
                b = sb / m_srcCh;
            }
            double v = a + (b - a) * frac;
            out.push_back((float)v);
        }
        m_pos += m_ratio;
    }

    // 压缩已消费的输入，避免无限增长
    int consumed = (int)std::floor(m_pos);
    if (consumed > 0) {
        size_t eraseFloats = (size_t)consumed * m_srcCh;
        if (eraseFloats < m_buf.size()) {
            m_buf.erase(m_buf.begin(), m_buf.begin() + eraseFloats);
        } else {
            m_buf.clear();
        }
        m_pos -= consumed;
    }
    (void)oldFrames;
}

// ---------------- 单路采集 ----------------

bool AudioSource::Open(const std::wstring& deviceId, bool loopback, int dstRate) {
    m_id = deviceId;
    m_loopback = loopback;
    m_dstRate = dstRate;
    return !deviceId.empty();
}

void AudioSource::Start() {
    if (m_running.load()) return;
    m_running.store(true);
    m_thread = std::thread(&AudioSource::ThreadProc, this);
}

void AudioSource::Stop() {
    m_running.store(false);
    if (m_thread.joinable()) m_thread.join();
    std::lock_guard<std::mutex> lk(queueMtx);
    queue.clear();
}

static void ConvertToFloat(const BYTE* data, UINT32 frames, const WAVEFORMATEX* fmt,
                           std::vector<float>& out) {
    int ch = fmt->nChannels;
    bool isFloat = false;
    if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) {
        isFloat = true;
    } else if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
        auto* ext = (const WAVEFORMATEXTENSIBLE*)fmt;
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT)) isFloat = true;
    }

    out.resize((size_t)frames * ch);
    if (isFloat && fmt->wBitsPerSample == 32) {
        std::memcpy(out.data(), data, (size_t)frames * ch * sizeof(float));
    } else if (fmt->wBitsPerSample == 16) {
        const int16_t* p = (const int16_t*)data;
        for (size_t i = 0; i < out.size(); ++i) out[i] = p[i] / 32768.0f;
    } else if (fmt->wBitsPerSample == 24) {
        for (UINT32 f = 0; f < frames; ++f) {
            for (int c = 0; c < ch; ++c) {
                const BYTE* q = data + ((size_t)f * ch + c) * 3;
                int32_t v = (int32_t)(q[0] | (q[1] << 8) | (q[2] << 16));
                if (v & 0x800000) v |= ~0xFFFFFF;
                out[(size_t)f * ch + c] = v / 8388608.0f;
            }
        }
    } else if (fmt->wBitsPerSample == 32) {
        const int32_t* p = (const int32_t*)data;
        for (size_t i = 0; i < out.size(); ++i) out[i] = p[i] / 2147483648.0f;
    } else {
        std::fill(out.begin(), out.end(), 0.0f);
    }
}

void AudioSource::ThreadProc() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool needUninit = SUCCEEDED(hr);

    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    IAudioCaptureClient* capture = nullptr;
    WAVEFORMATEX* fmt = nullptr;
    HANDLE event = nullptr;

    auto hrStr = [](HRESULT h) {
        wchar_t b[16]; swprintf_s(b, L"0x%08X", (unsigned)h); return std::wstring(b);
    };
    const wchar_t* tag = m_loopback ? L"sys-loopback" : L"mic-capture";

    do {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator), (void**)&en)) || !en) {
            util::DbgLog(std::wstring(tag) + L": CoCreateEnumerator failed"); break;
        }
        if (FAILED(en->GetDevice(m_id.c_str(), &dev)) || !dev) {
            util::DbgLog(std::wstring(tag) + L": GetDevice failed id=" + m_id); break;
        }
        if (FAILED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client)) ||
            !client) {
            util::DbgLog(std::wstring(tag) + L": Activate IAudioClient failed"); break;
        }

        if (FAILED(client->GetMixFormat(&fmt)) || !fmt) {
            util::DbgLog(std::wstring(tag) + L": GetMixFormat failed"); break;
        }

        DWORD flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
        if (m_loopback) flags |= AUDCLNT_STREAMFLAGS_LOOPBACK;

        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 0, 0, fmt, nullptr);
        if (FAILED(hr)) {
            util::DbgLog(std::wstring(tag) + L": Initialize failed " + hrStr(hr) +
                         L" (若为 0x8889000E 表示设备被独占)");
            break;
        }

        if (FAILED(client->GetService(__uuidof(IAudioCaptureClient), (void**)&capture)) || !capture) {
            util::DbgLog(std::wstring(tag) + L": GetService capture failed"); break;
        }

        event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) {
            util::DbgLog(std::wstring(tag) + L": CreateEvent failed"); break;
        }
        client->SetEventHandle(event);

        hr = client->Start();
        if (FAILED(hr)) {
            util::DbgLog(std::wstring(tag) + L": Start failed " + hrStr(hr)); break;
        }
        util::DbgLog(std::wstring(tag) + L": started, " +
                     std::to_wstring(fmt->nChannels) + L"ch " +
                     std::to_wstring(fmt->nSamplesPerSec) + L"Hz");

        LinearResampler rs(fmt->nChannels, 2, fmt->nSamplesPerSec, m_dstRate);
        std::vector<float> converted, resampled;

        while (m_running.load()) {
            WaitForSingleObject(event, 200);
            if (!m_running.load()) break;

            UINT32 packet = 0;
            while (m_running.load()) {
                if (FAILED(capture->GetNextPacketSize(&packet))) break;
                if (packet == 0) break;

                BYTE* data = nullptr;
                UINT32 numFrames = 0;
                DWORD flags2 = 0;
                if (FAILED(capture->GetBuffer(&data, &numFrames, &flags2, nullptr, nullptr)))
                    break;

                if (flags2 & AUDCLNT_BUFFERFLAGS_SILENT) {
                    converted.assign((size_t)numFrames * fmt->nChannels, 0.0f);
                } else {
                    ConvertToFloat(data, numFrames, fmt, converted);
                }

                resampled.clear();
                rs.Process(converted.data(), (int)numFrames, resampled);

                if (m_volume != 1.0) {
                    for (float& v : resampled) v *= (float)m_volume;
                }

                if (!resampled.empty()) {
                    std::lock_guard<std::mutex> lk(queueMtx);
                    queue.insert(queue.end(), resampled.begin(), resampled.end());
                    // 最多缓存约 1 秒，防止消费不及时导致延迟堆积
                    size_t maxFloats = (size_t)m_dstRate * 2;
                    if (queue.size() > maxFloats) {
                        size_t drop = queue.size() - maxFloats;
                        queue.erase(queue.begin(), queue.begin() + drop);
                    }
                }

                capture->ReleaseBuffer(numFrames);
            }
        }
    } while (false);

    if (client) {
        client->Stop();
        client->Release();
    }
    if (capture) capture->Release();
    if (fmt) CoTaskMemFree(fmt);
    if (event) CloseHandle(event);
    if (dev) dev->Release();
    if (en) en->Release();
    if (needUninit) CoUninitialize();
}

// ---------------- 混音器 ----------------

bool AudioMixer::Start(const std::wstring& sysId, const std::wstring& micId,
                        double sysVol, double micVol, int rate, Sink sink) {
    m_rate = rate;
    m_sink = std::move(sink);

    if (!sysId.empty()) {
        m_sys = std::make_unique<AudioSource>();
        if (m_sys->Open(sysId, true, rate)) {
            m_sys->SetVolume(sysVol);
            m_sys->Start();
        } else {
            m_sys.reset();
        }
    }
    if (!micId.empty()) {
        m_mic = std::make_unique<AudioSource>();
        if (m_mic->Open(micId, false, rate)) {
            m_mic->SetVolume(micVol);
            m_mic->Start();
        } else {
            m_mic.reset();
        }
    }

    if (!m_sys && !m_mic) return false;

    m_running.store(true);
    m_mixThread = std::thread(&AudioMixer::MixLoop, this);
    return true;
}

void AudioMixer::Stop() {
    m_running.store(false);
    if (m_mixThread.joinable()) m_mixThread.join();
    if (m_sys) m_sys->Stop();
    if (m_mic) m_mic->Stop();
    m_sys.reset();
    m_mic.reset();
}

static void PopFrames(AudioSource* src, int frames, std::vector<float>& out) {
    out.assign((size_t)frames * 2, 0.0f);
    if (!src) return;
    std::lock_guard<std::mutex> lk(src->queueMtx);
    size_t need = (size_t)frames * 2;
    size_t avail = std::min(need, src->queue.size());
    for (size_t i = 0; i < avail; ++i) out[i] = src->queue[i];
    if (avail > 0) src->queue.erase(src->queue.begin(), src->queue.begin() + avail);
}

void AudioMixer::MixLoop() {
    const int chunk = m_rate / 100; // 10ms
    std::vector<float> sysBuf, micBuf, mixed;
    std::vector<int16_t> pcm;
    mixed.resize((size_t)chunk * 2);
    pcm.resize((size_t)chunk * 2);

    auto nextTick = std::chrono::steady_clock::now();

    while (m_running.load()) {
        PopFrames(m_sys.get(), chunk, sysBuf);
        PopFrames(m_mic.get(), chunk, micBuf);

        for (int i = 0; i < chunk * 2; ++i) {
            float v = sysBuf[i] + micBuf[i]; // 音量已在采集端设置
            if (v > 1.0f) v = 1.0f;
            if (v < -1.0f) v = -1.0f;
            mixed[i] = v;
            pcm[i] = (int16_t)(v * 32767.0f);
        }

        if (m_sink) m_sink(pcm.data(), chunk);

        nextTick += std::chrono::milliseconds(10);
        std::this_thread::sleep_until(nextTick);
    }
}
