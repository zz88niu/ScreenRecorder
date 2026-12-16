#include "config.h"

namespace cfg {

static std::wstring IniPath() { return util::ConfigPath(); }

static std::wstring GetStr(const wchar_t* sec, const wchar_t* key, const wchar_t* def) {
    wchar_t buf[1024] = {0};
    GetPrivateProfileStringW(sec, key, def, buf, 1024, IniPath().c_str());
    return buf;
}
static int GetInt(const wchar_t* sec, const wchar_t* key, int def) {
    return GetPrivateProfileIntW(sec, key, def, IniPath().c_str());
}
static void SetStr(const wchar_t* sec, const wchar_t* key, const std::wstring& v) {
    WritePrivateProfileStringW(sec, key, v.c_str(), IniPath().c_str());
}
static void SetInt(const wchar_t* sec, const wchar_t* key, int v) {
    WritePrivateProfileStringW(sec, key, std::to_wstring(v).c_str(), IniPath().c_str());
}

AppConfig Load() {
    AppConfig c;
    c.fps       = GetInt(L"video", L"fps", 30);
    c.quality   = GetInt(L"video", L"quality", 2);
    c.preset    = GetInt(L"video", L"preset", 0);
    c.outDir    = GetStr(L"output", L"dir", util::DefaultOutDir().c_str());

    c.sysOn     = GetInt(L"audio", L"sysOn", 1) != 0;
    c.micOn     = GetInt(L"audio", L"micOn", 1) != 0;
    c.sysDev    = GetStr(L"audio", L"sysDev", L"");
    c.micDev    = GetStr(L"audio", L"micDev", L"");
    c.sysVol    = GetInt(L"audio", L"sysVol", 100);
    c.micVol    = GetInt(L"audio", L"micVol", 100);

    c.useRegion = GetInt(L"region", L"use", 0) != 0;
    c.region.left   = GetInt(L"region", L"x", 0);
    c.region.top    = GetInt(L"region", L"y", 0);
    c.region.right  = GetInt(L"region", L"w", 0); // 存宽，下面换算
    c.region.bottom = GetInt(L"region", L"h", 0);
    if (c.region.right > 0 && c.region.bottom > 0) {
        int w = c.region.right, h = c.region.bottom;
        c.region.right = c.region.left + w;
        c.region.bottom = c.region.top + h;
    } else {
        c.useRegion = false;
    }

    c.hotkeys    = GetInt(L"general", L"hotkeys", 1) != 0;
    c.ffmpegPath = GetStr(L"general", L"ffmpeg", L"");

    c.gifWidth   = GetInt(L"gif", L"width", 480);
    c.gifFps     = GetInt(L"gif", L"fps", 15);
    return c;
}

void Save(const AppConfig& c) {
    SetInt(L"video", L"fps", c.fps);
    SetInt(L"video", L"quality", c.quality);
    SetInt(L"video", L"preset", c.preset);
    SetStr(L"output", L"dir", c.outDir);

    SetInt(L"audio", L"sysOn", c.sysOn ? 1 : 0);
    SetInt(L"audio", L"micOn", c.micOn ? 1 : 0);
    SetStr(L"audio", L"sysDev", c.sysDev);
    SetStr(L"audio", L"micDev", c.micDev);
    SetInt(L"audio", L"sysVol", c.sysVol);
    SetInt(L"audio", L"micVol", c.micVol);

    SetInt(L"region", L"use", c.useRegion ? 1 : 0);
    SetInt(L"region", L"x", c.region.left);
    SetInt(L"region", L"y", c.region.top);
    SetInt(L"region", L"w", c.region.right - c.region.left);
    SetInt(L"region", L"h", c.region.bottom - c.region.top);

    SetInt(L"general", L"hotkeys", c.hotkeys ? 1 : 0);
    SetStr(L"general", L"ffmpeg", c.ffmpegPath);

    SetInt(L"gif", L"width", c.gifWidth);
    SetInt(L"gif", L"fps", c.gifFps);
}

} // namespace cfg
