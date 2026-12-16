#pragma once
#include "common.h"

namespace update {

// 启动时强制检查更新。
// 返回 true ：可以继续启动主程序（已是最新，或网络失败且允许离线继续）。
// 返回 false：进程应退出（用户选择退出，或已触发下载替换并重启）。
bool RunStartupCheck(HINSTANCE hInst);

} // namespace update
