# 电脑录屏工具 v1.1.0

仿 ShareX 的轻量 Windows 区域录屏工具，纯 Win32 C++ 开发，无控制台窗口、暗色界面。
支持**区域框选 / 全屏录制**，并可同时录制**系统声音（WASAPI loopback）+ 麦克风**，
输出 H.264 + AAC 的 MP4。

## 功能

- 框选录制区域（半透明遮罩、蓝白描边、实时尺寸）；松开后保持选区，可拖动移动、拖四角手柄缩放、
  在选区外重画，并通过工具条「开始录制 / 重新选择 / 取消」或回车确认、ESC 取消
- 录制中始终显示选区蓝白边框和底部工具条（红点计时 + 停止按钮）；工具条点击穿透，
  不会被录进画面，也不影响在选区外操作其他窗口
- 全屏录制
- 系统声音内录 + 麦克风同时录制，各自独立音量
- 帧率 15/24/30/60、画质（CRF 18/23/28）、编码预设
- 输出目录选择、录制计时、一键打开输出文件夹
- 一键把录像导出为 GIF：ffmpeg 调色板两步法（画质更好、体积可控），可选宽度与帧率，
  后台转换并显示进度、可取消，完成后可直接打开所在文件夹；宽度/帧率自动记忆
- 全局热键：`Ctrl+Shift+R` 框选录制、`Ctrl+Shift+F` 全屏录制、`Ctrl+Shift+S` 停止
- 所有设置（设备、区域、目录、参数、热键开关）自动保存到 EXE 同级 `config.ini`
- 首次缺少 ffmpeg 时可在界面内自动下载，也可手动指定 `ffmpeg.exe`
- 启动时自动检查 GitHub Releases：发现新版本为**强制更新**（只能「立即更新」或「退出程序」，
  无跳过/稍后），下载后校验 SHA256、自动替换 EXE 并重启；清单与安装包均按「直连 → 镜像」
  顺序自动回退，镜像返回错误页或哈希不符会自动切换下一个源；网络失败可重试，或在允许时离线继续

## 运行

1. 直接运行 `build\ScreenRecorder.exe`。
2. `ffmpeg.exe` 需与 EXE 同目录（已随项目放在 `build\ffmpeg.exe`，约 105MB）；
   若缺失，点界面上的「下载/选择 ffmpeg」。
3. 选择系统声音设备（通常是默认扬声器/耳机）和麦克风，点「框选区域并录制」。
4. 停止后 MP4 保存在输出目录（默认 `build\Recordings\`），文件名带时间戳。

> 系统声音不需要安装任何虚拟声卡：程序通过 WASAPI loopback 直接抓取默认播放设备。

## 编译

需要 Visual Studio 2022/2026（C++ 桌面开发 workload）。双击或命令行执行：

```bat
build.bat
```

产物：`build\ScreenRecorder.exe`。

## 自动更新与发布

更新源为 GitHub Releases，固定资产名 `ScreenRecorder.exe` 与 `latest.json`。

### 1. 配置更新源

打开 `src\common.h`，改成你自己的仓库：

```cpp
#define APP_VERSION_W L"1.0.0"                 // 每次发版递增（点分数字）
#define UPDATE_GITHUB_OWNER "zz88niu"
#define UPDATE_GITHUB_REPO  "ScreenRecorder"
#define UPDATE_ASSET_NAME   "ScreenRecorder.exe"
#define UPDATE_ALLOW_OFFLINE_CONTINUE 1        // 1=断网可“继续使用旧版”；0=只能重试或退出
#define UPDATE_MIRROR_LIST "https://ghproxy.net/;https://gh-proxy.com/;https://ghfast.top/"
                                               // 镜像前缀，分号分隔；留空 "" 表示只用直连
```

### 2. latest.json 格式

发布时把 `latest.json` 作为 Release 资产上传，客户端从
`https://github.com/<owner>/<repo>/releases/latest/download/latest.json` 读取：

```json
{
  "version": "1.1.0",
  "notes": "1. 新增xxx\n2. 修复yyy",
  "sha256": "安装包的 SHA256（小写十六进制，建议填写）",
  "url": "可选：安装包直链；不填则自动使用 Releases 固定资产地址"
}
```

`notes` 支持 `\n` 换行；`sha256` 留空则跳过完整性校验（不建议）。

### 3. 一键发版

```powershell
# 编译 + 计算 SHA256 + 生成 build\latest.json
.\release.ps1 -Version 1.1.0 -Notes "1. 新增xxx`n2. 修复yyy"

# 若已安装并登录 gh CLI，可直接创建 Release 并上传 exe 与 latest.json
.\release.ps1 -Version 1.1.0 -Upload
```

也可以手动在 GitHub 网页创建 Release（tag 如 `v1.1.0`），上传 `ScreenRecorder.exe` 和
`latest.json`。客户端下次启动即会检测到新版本并强制更新。

> - `ffmpeg.exe`（约 105MB）不随更新包分发，自动更新只替换 `ScreenRecorder.exe`。
> - 测试或自建更新源时，可用环境变量 `SCREENREC_UPDATE_URL` 覆盖更新清单地址。
> - 可用环境变量 `SCREENREC_MIRRORS`（分号或逗号分隔）覆盖内置镜像列表；对非 github.com 的
>   自定义清单地址默认不套公共镜像，只有显式设置该变量时才追加。
> - 公共镜像由第三方维护、可能失效；客户端会自动跳过连接失败、返回错误页或 SHA256 不符的源。
> - 替换原理：隐藏批处理把运行中的旧 EXE 改名为 `.old`、移入新 EXE、启动新版，
>   再删除 `.old` 与批处理自身；因此更新过程无需管理员权限（安装在 Program Files 等
>   受保护目录时除外，那种情况建议装到用户目录）。

## 实现结构

| 文件 | 作用 |
|---|---|
| `src\main.cpp` | 暗色主界面、自绘按钮/复选框、热键、配置读写、ffmpeg 下载 |
| `src\region.cpp` | 全屏分层窗口（UpdateLayeredWindow 逐像素半透明遮罩）+ 区域框选/四角缩放 + 录制中 HUD |
| `src\audio.cpp` | WASAPI 设备枚举、loopback/麦克风采集、线性重采样、双路混音 |
| `src\recorder.cpp` | 启动 ffmpeg（gdigrab 区域采集 + 命名管道接收混音 PCM）、优雅停止 |
| `src\gif_export.cpp` | GIF 导出：调色板生成/应用两步转换、stderr 进度解析、取消与临时调色板清理 |
| `src\update.cpp` | GitHub Releases 检查（WinHTTP 跟随重定向、系统/PAC 代理识别）、多镜像自动回退、极简 JSON 解析、版本比较、SHA256 校验、下载进度、隐藏批处理替换重启 |
| `src\config.cpp` | config.ini 持久化 |
| `src\common.h` | 公共类型、路径/时间/日志工具 |

音频链路：

```
扬声器(loopback) ─┐
                  ├─ WASAPI 采集 → 重采样 48k 立体声 → 混音/限幅 → s16le PCM
麦克风 ───────────┘                                              │
                                                                 ▼
                          ffmpeg 命名管道 \\.\pipe\ScreenRecAudio_<pid>
gdigrab 区域画面 ───────────────────────────────► ffmpeg libx264 + AAC → MP4
```

停止时先关闭音频管道写端（让 ffmpeg 音频输入收到 EOF，避免阻塞在读取上），
再向 ffmpeg stdin 发送 `q`，等待其写完 MP4 索引（faststart）后退出；
停止过程在后台线程执行，界面不会“未响应”。

## 故障排查

- **录像文件很小、无法播放（提示 `moov atom not found`）**：说明 ffmpeg 被强杀、MP4 索引没写完。
  正常点「停止录制」或按 `Ctrl+Shift+S` 即可；停止时会等待几秒写入索引，请勿在“正在停止…”时结束进程。
- **没有系统声音**：确认界面里勾选了「系统声音」并选择了正在发声的扬声器/耳机；
  若播放设备被独占，关闭 Windows 声音设置里的「允许应用程序独占控制该设备」。
- **没有麦克风声音**：确认勾选「麦克风」、选择正确的录音设备，且麦克风未被静音/占用。
- **排查日志**：每次录制会在 EXE 目录生成 `debug.log`，记录区域、ffmpeg 命令行、
  音频设备初始化结果、管道写入与停止退出码；`ffmpeg_last.log` 是 ffmpeg 自身输出。
- 早期异常退出留下的、无法播放的 MP4（通常只有几十 KB）可直接删除。

## 已知限制（v1.0）

- 区域采集基于 gdigrab，目前只支持**主显示器**；多显示器/高 DPI 缩放场景后续可换 WGC。
- 麦克风与系统声的时间对齐依赖实时采集，极端卡顿下可能有轻微漂移。
- 输出 MP4 与 GIF；摄像头叠加、鼠标点击高亮等可在后续版本加入。
- 若系统播放设备为独占模式，个别应用声音可能无法被 loopback 捕获，可在
  声音设置中关闭「允许应用程序独占控制该设备」。
