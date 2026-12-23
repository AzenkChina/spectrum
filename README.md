# 实时频谱分析仪

一个轻量的 Windows 桌面麦克风频谱工具：用原生 Win32 / C 和一段自实现的 FFT，把麦克风输入画成**对数频率轴上的实时频谱**，并在下方显示最近约 30 秒的**频谱瀑布图**。

<img align="right" src="assets/spectrum-256.png" width="160" alt="实时频谱分析仪图标：深蓝底上的青色频谱柱和橙色峰值线">

它不需要 Python、.NET 或浏览器运行时：只有一个 Win32 窗口、一个 EXE，也没有网络代码。适合在 Windows 上快速查看麦克风、耳机麦克风或虚拟输入设备的声音集中在哪些频段。

**界面语言：** 简体中文 · **平台：** Windows x64 · **许可证：** [MIT](LICENSE)

<br clear="right">

![实时频谱分析仪界面：上方是实时频谱和峰值保持，下方是频谱瀑布图](docs/screenshot.png)

*界面截图（1000 × 700 窗口）。为保护本机隐私，标题栏中的输入设备名称已替换为通用示例文字；采样率、底噪和频谱形态随设备及环境变化。*

## 功能

- **实时频谱 + 峰值保持**：青色柱表示当前电平，柱顶亮线便于读数，红色细线保留各频段近期的峰值并缓慢回落。
- **对数频率轴**：横轴从 20 Hz 延伸到 `min(15 kHz, 采样率 / 2)`。低频占用更多可视宽度，50 Hz、60 Hz 电源嗡声等低频细节更容易分辨。
- **频谱瀑布图**：最新一行位于顶部（“现在”），历史向下滚动；颜色由近黑、紫、洋红到橙黄表示电平升高。启动后需要约 30 秒才能填满历史区域。
- **自动协商采样格式**：通过 WinMM `waveIn` 打开 16-bit 单声道 PCM，按采样率从高到低尝试，兼容只接受较低采样率的设备。
- **设备与采集状态可见**：标题栏显示实际输入设备名和有效频率范围；状态栏显示 `LIVE`、速率、FFT 点数、频率间隔、累计缓冲数和输入峰值。
- **自动恢复**：打开失败时在窗口内显示错误码并定时重试；采集中断时尝试重启设备，不会卡住后毫无提示。
- **安静退出的原生界面**：GDI 双缓冲绘制，避免闪烁；按 `Esc` 或标题栏关闭按钮退出，释放音频设备和 GDI 资源。
- **本地处理**：音频只在内存中分析并显示，不录音、不落盘、不上传，无遥测。

## 快速开始

仓库不提交编译产物（`*.exe`、`*.o`），因此从源码构建一次即可使用：

1. 准备 Windows x64 的 MinGW-w64 工具链，并确保 `x86_64-w64-mingw32-gcc`、`windres` 在 `PATH` 中。
2. 在仓库根目录运行：

   ```bat
   build.bat
   ```

3. 双击生成的 `spectrum.exe`。若发布页的 Releases 提供打包好的 EXE，也可以直接下载运行。

程序启动后使用 Windows 当前的**默认输入设备**，不需要命令行参数。如果 Windows 询问麦克风权限，请允许桌面应用访问麦克风；若完全无声，请看[诊断与常见问题](#诊断与常见问题)。

## 界面与读数

状态栏在窗口右上角，按实际状态显示以下三组信息之一：

| 显示 | 含义 |
| --- | --- |
| `LIVE \| SR 48000 Hz \| FFT 4096 \| bin 11.72 Hz \| 113 buf \| IN -50.5dBFS \| ESC = exit` | 正常采集中。`SR` 是实际接受的采样率；`bin` 是 `SR / FFT 点数`，即原始 FFT 的相邻频点间隔（不是对数图每列的宽度）；`buf` 是累计收到的音频缓冲数；`IN` 是**最近一个缓冲**的峰值电平。 |
| `IN SILENT(0)` | 数据仍在流动，但最近缓冲的采样全为零。通常是麦克风静音、输入音量是 0、选错设备或被系统隐私设置拦截。 |
| `OPEN FAILED: code 11 \| devs=1 \| 重试 #1 \| ESC = exit`（红色） | 没有成功打开输入设备或启动采样。`code` 是 WinMM `MMRESULT` 错误码，`devs` 是系统报告的 waveIn 设备数，`重试 #` 是已经发生的恢复次数。程序会每 3 秒左右重试，期间窗口保持可响应。 |
| `STALLED: … - restarting #N` 或 `CAPTURE STALLED (…ms no data) - restarting #N`（橙色） | 设备打开过，但超过约 1.2 秒没有新数据。看门狗会在约 2.5 秒没有数据时停止、复位并重新打开设备；`#N` 是恢复计数。 |

图表读数：

- **纵轴**：`0` 到 `-90` dBFS，网格每 20 dB 一条。`0 dBFS` 对应 16-bit 采样满刻度，所以这是相对数字满刻度的电平，**不是校准后的声压级（dB SPL）**。较小的负值表示更强的信号。
- **横轴**：三组网格统一的刻度（20 / 50 / 100 / … / 10k Hz 以及当前有效上限），标签画在瀑布图下方，同时对齐上方的频谱和下方的瀑布。采样率低于 30 kHz 时上限会低于 15 kHz（例如 8 kHz 采样率时是 4 kHz）。
- **红色峰值线**：每帧下降约 0.4 dB（显示范围下限为 -90 dBFS），新峰值会立即顶上去。
- **瀑布时间轴**：顶部“现在”，底部约 `-30s`。实际行数由采样率决定，约为 30 秒的帧数（48 kHz 时 352 行，8 kHz 时 59 行），所以低采样率下每行对应更长的时间。

## 工作原理

所有信号处理都在 [spectrum.c](spectrum.c) 中，未使用第三方 DSP 库。

1. **采集**：以 `CALLBACK_WINDOW` 模式打开 WinMM 输入，两块各 4096 个采样（8192 字节）的缓冲循环使用。先尝试 `WAVE_MAPPER`，失败后枚举设备；每个设备按以下顺序尝试单声道、16-bit PCM：

   `48000 → 44100 → 32000 → 24000 → 22050 → 16000 → 12000 → 11025 → 8000 Hz`

   使用第一个成功启动的格式，不做软件重采样。默认设备名通过 Core Audio 的 `PKEY_Device_FriendlyName` 读取；失败时回退到 WinMM 设备名。
2. **分帧与 FFT**：4096 点实数输入加汉宁（Hann）窗，自实现迭代基 2 FFT；每消耗 4096 个采样推进一帧。48 kHz 下每帧 85.3 ms（约 11.7 帧/秒），频率间隔约 11.72 Hz；8 kHz 下每帧 512 ms，间隔约 1.95 Hz。
3. **归一化**：谱线幅度按 16-bit 满刻度和汉宁窗相干增益归一化为近似 dBFS，并截断到 `[-90, 0]`。显示采用快攻击、慢释放（释放系数 0.15），峰值保持单独缓慢衰减。
4. **对数分桶**：显示宽度固定为 900 列，每列频率按对数均匀分布；一个显示列覆盖的原始 FFT 频点取**最大值**，再映射到屏幕像素。低频列可能合并多个 bin，高频列通常比一个 bin 更细。
5. **瀑布**：每帧把 32-bit 自管 DIB 的像素下移一行，顶部写入最新一行，再以拉伸方式绘制到下半窗格。颜色映射是内置的黑→紫→洋红→橙→亮黄热力色带，覆盖相同的 -90…0 dB 映射。
6. **生命周期与恢复**：`MM_WIM_DATA` 回调只接受当前设备、当前缓冲且未进入关闭流程的数据。失败清理时先停止/复位、逆准备已排队的缓冲并排空旧消息，避免设备句柄复用后旧回调写入新会话。窗口销毁时恢复原位图后释放 DIB、DC、画笔/字体与输入设备。

## 构建

### 环境

- 目标平台：Windows 10/11 x64。
- 构建工具链：MinGW-w64 x64，需提供 `x86_64-w64-mingw32-gcc` 与 GNU `windres`。
- 在 PowerShell 或终端里若提示找不到编译器，请按所用 MinGW-w64 发行版的说明，把工具链的 `bin` 目录加入该会话的 `PATH`。

### 一键构建（含图标资源）

```bat
build.bat
```

脚本会先用 windres 把 [spectrum.rc](spectrum.rc) 和 [assets/spectrum.ico](assets/spectrum.ico) 编成 COFF 资源对象，再把资源对象与源码链接为静态的窗口程序，最后删除中间 `.o` 文件。失败时打印 `Build FAILED` 并返回非零退出码。

脚本优先查找 `x86_64-w64-mingw32-windres`，找不到时回退到通用名称 `windres`；编译器调用 `x86_64-w64-mingw32-gcc`。

等价的手动步骤（MinGW shell / 已配置好命令的环境）：

```sh
windres -O coff -i spectrum.rc -o spectrum_res.o
x86_64-w64-mingw32-gcc spectrum.c spectrum_res.o -O2 -static -mwindows -lgdi32 -lwinmm -lole32 -o spectrum.exe
rm -f spectrum_res.o
```

请保留资源链接步骤；只编译 `spectrum.c` 得到的 EXE 功能相同，但不会带自定义图标。图标由 [resource.h](resource.h) 中的 `IDI_APP_ICON`、[spectrum.rc](spectrum.rc) 的 `ICON` 条目和 `WinMain` 中的 `LoadIconW` / `LoadImageW` 一起提供，覆盖 EXE 文件图标、标题栏、任务栏和 Alt+Tab。

链接的系统库只有 `gdi32`（绘制）、`winmm`（音频输入）和 `ole32`（Core Audio 设备名称）。无第三方运行时依赖。

### 重新生成图标（可选）

原始图标由 [tools/generate_icon.py](tools/generate_icon.py) 从零绘制，不依赖外部素材；生成结果已经提交到 `assets/`，普通构建**不需要** Python。要改配色、柱子或分辨率时：

```bat
python -m pip install pillow numpy
python tools\generate_icon.py
build.bat
```

脚本在 1024 设计画布上绘制深蓝圆角底、五根渐变青色频谱柱、亮色柱顶和橙色峰值折线，各尺寸独立超采样后以 LANCZOS 缩小，生成：

- [assets/spectrum.ico](assets/spectrum.ico)：多帧 PNG 压缩 ICO，含 **16 / 24 / 32 / 48 / 64 / 128 / 256 px** 七种尺寸，用于资源嵌入和 EXE 图标。
- [assets/spectrum-256.png](assets/spectrum-256.png)、[assets/spectrum-512.png](assets/spectrum-512.png)：带透明通道的 PNG，适合文档、徽章或 GitHub 仓库的 Social preview（设置页可上传 512 px 版本）。

## 自动发布

仓库配有 [.github/workflows/release.yml](.github/workflows/release.yml)：推送 `v*` 标签即自动构建并发布。工作流在 GitHub 的 Windows runner 上复用本仓库的 `build.bat`（MinGW-w64）编译 `spectrum.exe`，把它和 `LICENSE` 打包为 `spectrum-<标签>-win64.zip`，同时生成同名的 `.sha256` 校验文件，然后自动创建 GitHub Release（标题为标签名，说明由 `--generate-notes` 根据提交记录自动生成）。发布使用工作流内置的 `GITHUB_TOKEN`，不需要配置任何 secrets。

发布新版本：

```bat
git tag v1.0.0
git push origin v1.0.0
```

也可以不打标签，到仓库的 **Actions** 页面手动运行 "Release" 工作流（`workflow_dispatch`）来验证构建与打包；手动触发只构建工件，不会创建 Release。

下载后可用 Windows 自带的 `certutil` 核对校验文件：

```bat
certutil -hashfile spectrum-v1.0.0-win64.zip SHA256
```

## 项目结构

```text
.
├─ spectrum.c              主程序：采集、FFT、归一化、频谱/瀑布绘制、窗口过程
├─ spectrum.rc             图标资源脚本
├─ resource.h             资源 ID（IDI_APP_ICON）
├─ build.bat              Windows 一键构建：windres + gcc
├─ micdiag.c              可选的麦克风采集诊断控制台工具
├─ micdiag.exe            本地生成的诊断工具（被 .gitignore 忽略）
├─ spectrum.exe           本地生成的程序（被 .gitignore 忽略）
├─ assets/
│  ├─ spectrum.ico        多尺寸应用图标
│  ├─ spectrum-256.png    图标 PNG（256）
│  └─ spectrum-512.png    图标 PNG（512）
├─ docs/
│  └─ screenshot.png      界面截图（设备名已脱敏为示例）
├─ tools/
│  └─ generate_icon.py    图标生成脚本（仅生成资源时需要 Pillow + NumPy）
├─ .github/
│  └─ workflows/
│     └─ release.yml      推送 v* 标签自动构建并发布 Release
├─ .gitattributes / .editorconfig / .gitignore
├─ LICENSE                MIT
└─ README.md
```

## 诊断与常见问题

### 状态栏显示 `IN SILENT(0)` 或没有频谱柱

1. 在 Windows 的“设置 → 隐私和安全性 → 麦克风”中允许桌面应用访问麦克风，并确认输入设备未被静音、输入音量不是 0。
2. 在“系统 → 声音”里把真正要用的麦克风设为默认输入设备，然后**重新启动** `spectrum.exe`（程序启动时选择设备，界面内没有设备选择器）。
3. 用仓库自带的 `micdiag.c` 进一步确认。它只读输入并打印统计，不保存音频：

   ```bat
   x86_64-w64-mingw32-gcc micdiag.c -O2 -static -o micdiag.exe -lwinmm
   micdiag.exe
   ```

   工具会枚举 waveIn 设备，并依次以 48000 Hz / 5 秒、44100 Hz / 3 秒、16000 Hz / 2 秒、8000 Hz / 2 秒尝试打开和持续采集，打印收到的帧数、字节数、峰值 dBFS、RMS，并区分：

   - `NON-SILENT`：设备有数据且采样幅度非零；检查程序是否使用了别的默认设备或系统音量和静音状态。
   - `SILENT` / `ALL-NEAR-ZERO`：数据在流动但输入近乎全零；检查硬件静音开关、Windows 输入音量和默认设备。
   - `STALLED` / `NO DATA`：打开后无持续数据或中途停流；检查驱动、设备占用、远程桌面重定向的音频设备，或换一个输入设备验证。

   `micdiag.exe` 在有任一速率送来数据时退出码为 0（包括全零静音数据），全部无数据时为 1；最终结论看它输出的 `RESULT` 行。若只需要主程序，也可不构建它。

### 状态栏红色 `OPEN FAILED: code …`

`code` 是 WinMM 的 `MMRESULT`，不是 FFT 错误。常见原因是系统没有录音设备（`devs=0`）、麦克风被隐私设置禁用、设备被其他程序独占、驱动返回不支持的格式，或远程会话没有把音频设备重定向进来。程序已经尝试了默认映射器和各设备、多个采样率；它不会弹模态框阻塞界面，而是每 3 秒左右重试一次。先排除设备/权限问题；例如 `code 11` 是 `MMSYSERR_INVALPARAM`（参数无效），具体原因仍应结合当前设备与驱动排查。

### 状态栏橙色 `STALLED` / `CAPTURE STALLED`

设备曾成功打开并送来过数据，但之后超过约 1.2 秒没有新数据；到约 2.5 秒看门狗会自动重启并再次尝试打开。如果反复出现，检查 USB 麦克风是否掉线、蓝牙设备是否休眠、驱动/独占程序是否冲突。`STALLED:` 后面若有文字，是最近一次 `waveInAddBuffer` 的错误信息；没有文字时显示的是无数据时长。

### 画面只有部分瀑布，或下面大半是黑的

正常。瀑布按真实帧率逐行累积，启动时只有最上面几行有数据，约 30 秒后才填满全部历史；黑/近黑也代表电平接近 -90 dBFS 的本底。

### 右下角数值变化、但某个频率几乎没有柱子

顶部频谱是 20 Hz–15 kHz 的对数分布，每个显示列取覆盖频点的最大值。只出现在很窄频段的信号仍可能显示为细尖峰；另外 `IN` 是最近一个缓冲的时域峰值，不等同于某条 FFT 谱线的高度。低于 -90 dBFS 或被平滑衰减的弱信号可能不显现。

### 重新构建后没有自定义图标

确认用的是 `build.bat`，或手动链接命令里带了 `spectrum_res.o`；并确认 `assets/spectrum.ico` 存在（相对路径在 `spectrum.rc` 中）。Windows 可能缓存旧 EXE 图标，必要时复制改名或重启资源管理器再看。

## 已知限制

- **Windows / Win32 专用**：只构建和验证了 x64 Windows，未提供 Linux/macOS 版本、 installer 或开机自启。界面仅简体中文。
- **默认设备、单声道输入**：不提供应用内设备切换、多声道选择、录音回放、频谱导出或配置保存。启动后更改系统默认设备，需要重启程序才会切换。
- **仅观察，不是声学仪表**：无麦克风频响校准、A/C 计权或 SPL 校准；dBFS 是数字相对电平。FFT 的结果和视觉平滑会掩盖瞬时细节，不适合作为合规的噪声或声学测量依据。
- **Windows 共享采集的局限**：依赖设备驱动对 WinMM 16-bit 单声道 PCM 的支持；只协商代码列出的采样率，不做软件重采样，不保证驱动能提供某个格式时一定成功。极低采样率下频率上限降低、每帧时间变长，瀑布仍约 30 秒但更新明显更慢。
- **瀑布启动预热**：前 30 秒的历史不完整；应用重启后历史清空，不保留上次数据。
- **高 DPI**：未声明 Per-Monitor DPI 感知，高缩放比例下由 Windows 进行位图缩放，可能略显模糊。
- **测试范围**：当前以真实设备运行、强制异常路径和资源检查为主，仓库还没有自动化测试套件；不同声卡/蓝牙/USB 设备的行为可能不同，欢迎在 Issue 中附设备类型、采样率和状态栏错误码。

## 隐私

程序只读取系统默认录音输入（或打开默认设备失败时枚举到的输入设备）来做本地 FFT 和绘图。没有网络请求、统计上报或第三方 SDK；不创建音频文件，不保存截图或设置。`micdiag.exe` 也只在终端打印采集统计。具体权限由 Windows 的麦克风隐私设置控制。

## 参与贡献

欢迎提交 Issue 或 Pull Request。报告问题时请尽量附上：Windows 版本、输入设备类型（内置/蓝牙/USB/虚拟设备）、状态栏显示的 `SR` / `bin` / `code` 或 `STALLED` 文字，以及问题能否用 `micdiag.exe` 复现。提交前请先运行 `build.bat` 确认仍可编译，并保持改动聚焦、不要提交生成物。请勿上传包含个人语音的录音。

## 许可证

本项目采用 [MIT License](LICENSE)，版权归 `spectrum.c contributors` 所有。图标由仓库内的脚本原创生成。你可以自由使用、修改和再分发，请保留许可证及版权声明；软件按“现状”提供，不附带担保。
