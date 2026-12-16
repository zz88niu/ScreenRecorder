#pragma once
#include "common.h"
#include <functional>

// 全屏框选录制区域（主显示器）。确认返回 true 并写入屏幕坐标 RECT。
bool SelectRegion(HWND owner, RECT& out);

// 录制中的选区边框 + 计时/停止工具条（非模态，点击穿透，仅停止按钮可点）。
// startTick 为录制开始的 GetTickCount64()；点击停止时回调 onStop。
HWND CreateRecordHud(HWND owner, const RECT& region, DWORD64 startTick,
                     std::function<void()> onStop);
void DestroyRecordHud(HWND hud);
