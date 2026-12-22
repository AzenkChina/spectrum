/* =====================================================================
 * spectrum.c — Win32 麦克风实时频谱分析仪
 *
 *  - 音频输入 : Windows waveIn API（默认麦克风；48k→44.1k→…→8k 自动回退，16bit 单声道）
 *  - 分析     : 自实现 4096 点迭代 FFT（汉宁窗），bin 分辨率 ≈ 11.7 Hz @48kHz
 *  - 显示     : GDI 柱状频谱 + 峰值保持 + 30 秒频谱瀑布图；横轴对数频率（20Hz ~ min(15kHz, Nyquist)）
 *  - 编译     : x86_64-w64-mingw32-gcc spectrum.c -O2 -static -mwindows
 *               -lgdi32 -lwinmm -lole32 -o spectrum.exe
 *               （-lole32 用于 Core Audio 读取默认录音设备名称）
 *               完整构建（含图标资源）请运行 build.bat，见 README.md。
 * ===================================================================== */

#define COBJMACROS
#include <windows.h>
#include <mmsystem.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "resource.h"

#define FFT_N        4096          /* FFT 点数 */
#define CHUNK        4096          /* 每次 waveIn 回调的采样数 */
#define RES_X        900           /* 频谱显示列数（固定分辨率，与窗口宽度无关） */
#define F_MIN        20.0          /* 频谱下限 Hz */
#define F_MAX        15000.0       /* 频谱上限 Hz */
#define DB_TOP       0.0           /* 显示量程上限 dB */
#define DB_BOT      -90.0          /* 显示量程下限 dB */

static HWND    g_hwnd   = NULL;
static HWAVEIN g_hWave  = NULL;
static WAVEHDR g_hdr[2];
static BYTE    g_buf[2][CHUNK * 2];   /* 16bit 单声道: CHUNK * 2 字节 */
static int     g_closing = 0;
static int     g_capOK   = 0;
static int     g_acceptData = 0;       /* 仅在设备已启动且未进入关闭流程时接收回调 */
static double  g_sr      = 48000.0;
static double  g_fMax    = F_MAX;      /* 有效频率上限：不超过 Nyquist，也不超过设计上限 */

/* 对数轴刻度和标签随采样率变化（低采样率时上限低于 15 kHz） */
#define GRID_MAX 12
static double  g_gridF[GRID_MAX];
static wchar_t g_gridLab[GRID_MAX][16];
static int     g_gridN = 0;

/* 采集状态监视 */
static DWORD    g_lastDataTick = 0;    /* 最近一次收到数据的时间 */
static long     g_bufCount     = 0;    /* 累计收到的缓冲数 */
static int      g_recoveries   = 0;    /* 自动重启次数 */
static MMRESULT g_addErr       = MMSYSERR_NOERROR;
static wchar_t  g_devName[128] = L"";  /* 默认输入设备名 */
static long     g_peakIn       = 0;     /* 最近缓冲的输入峰值采样（判断有无真实声音） */

/* 瀑布图（spectrogram）：DIB 自管像素缓冲，每帧写入一行并向上滚动 */
static HBITMAP g_waterDib  = NULL;
static HDC     g_waterDC   = NULL;
static HGDIOBJ g_waterOldBmp = NULL;  /* 选中 DIB 前的原位图，销毁时先恢复 */
static DWORD  *g_waterBits = NULL;
static int     g_rows      = 350;   /* 行数 = 30 秒对应的 FFT 帧数 */
static DWORD   g_palette[256];      /* inferno 风格热力色带查找表 */
static MMRESULT g_openErr  = MMSYSERR_NOERROR; /* 最近一次 waveInOpen 错误码（诊断用） */
static int      g_devCount = 0;                /* 当前会话可见的 waveIn 设备数 */
static UINT     g_usedDev  = (UINT)WAVE_MAPPER;/* 成功打开的设备 ID */

static void waterfall_push(void);   /* 前向声明：analyze() 在函数定义之前调用 */

/* ---------------- FFT 表与数据 ---------------- */
static double tw_re[FFT_N / 2], tw_im[FFT_N / 2];
static int    rev[FFT_N];
static double hann[FFT_N];

static double acc[FFT_N + CHUNK];     /* 采样累积缓冲 */
static int    accN = 0;

static double dispDb[RES_X];          /* 平滑后的显示值 */
static double peakDb[RES_X];          /* 峰值保持 */

static void fft_init(void)
{
    int i, j, r;
    const double PI2 = 6.283185307179586476925286766559;
    for (i = 0; i < FFT_N; i++) {
        r = 0;
        for (j = 0; j < 12; j++)          /* 12 = log2(4096) */
            r = (r << 1) | ((i >> j) & 1);
        rev[i] = r;
    }
    for (i = 0; i < FFT_N / 2; i++) {
        double a = -PI2 * i / FFT_N;
        tw_re[i] = cos(a);
        tw_im[i] = sin(a);
    }
    for (i = 0; i < FFT_N; i++)
        hann[i] = 0.5 * (1.0 - cos(PI2 * i / (FFT_N - 1)));
}

static void fft_run(double *re, double *im)
{
    int i, j, len, half, k;
    for (i = 0; i < FFT_N; i++) {
        int r = rev[i];
        if (r > i) {
            double t = re[i]; re[i] = re[r]; re[r] = t;
            t = im[i]; im[i] = im[r]; im[r] = t;
        }
    }
    for (len = 2; len <= FFT_N; len <<= 1) {
        half = len >> 1;
        for (i = 0; i < FFT_N; i += len) {
            for (j = 0; j < half; j++) {
                k = j * (FFT_N / len);
                double wr = tw_re[k], wi = tw_im[k];
                double tr = wr * re[i + j + half] - wi * im[i + j + half];
                double ti = wr * im[i + j + half] + wi * re[i + j + half];
                re[i + j + half] = re[i + j] - tr;
                im[i + j + half] = im[i + j] - ti;
                re[i + j] += tr;
                im[i + j] += ti;
            }
        }
    }
}

/* 对数频率映射：第 col 列对应的频率 */
static double freq_at(int col)
{
    return F_MIN * pow(g_fMax / F_MIN, (double)col / (RES_X - 1));
}

/* 保留固定刻度（20/50/100/.../10k），再用当前有效上限作右端点。 */
static void build_grid(void)
{
    static const double base[] = { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000 };
    size_t i;

    g_gridN = 0;
    for (i = 0; i < sizeof(base) / sizeof(base[0]); i++) {
        if (base[i] >= g_fMax - 0.5 || g_gridN >= GRID_MAX - 1) break;
        g_gridF[g_gridN] = base[i];
        if (base[i] >= 1000.0)
            swprintf(g_gridLab[g_gridN], 16, L"%gk", base[i] / 1000.0);
        else
            swprintf(g_gridLab[g_gridN], 16, L"%.0f", base[i]);
        g_gridN++;
    }
    if (g_gridN < GRID_MAX && g_fMax > F_MIN) {
        g_gridF[g_gridN] = g_fMax;
        if (g_fMax >= 1000.0)
            swprintf(g_gridLab[g_gridN], 16, L"%gk", g_fMax / 1000.0);
        else
            swprintf(g_gridLab[g_gridN], 16, L"%.0f", g_fMax);
        g_gridN++;
    }
}

/* 对一帧采样做 FFT 并更新显示数组 */
static void analyze(void)
{
    static double re[FFT_N], im[FFT_N];
    int i, c, b;
    double binHz = g_sr / FFT_N;

    for (i = 0; i < FFT_N; i++) {
        re[i] = acc[i] * hann[i];
        im[i] = 0.0;
    }
    fft_run(re, im);

    for (c = 0; c < RES_X; c++) {
        double fA = freq_at(c);
        double fB = (c == RES_X - 1) ? g_fMax : freq_at(c + 1);
        int b0 = (int)(fA / binHz);
        int b1 = (int)(fB / binHz);
        double m = 0.0, mm, db;

        if (b0 < 1) b0 = 1;
        if (b1 < b0) b1 = b0;
        if (b1 > FFT_N / 2 - 1) b1 = FFT_N / 2 - 1;
        for (b = b0; b <= b1; b++) {           /* 频带内取最大值，避免低频欠采样 */
            mm = sqrt(re[b] * re[b] + im[b] * im[b]);
            if (mm > m) m = mm;
        }
        /* 归一化到 dBFS（满刻度=32767），并补偿汉宁窗相干增益 0.5：
         * 满刻度正弦 ≈ 0 dBFS，正常语音 ≈ -30 ~ -10 dBFS，底噪 ≈ -60 ~ -80 dBFS。 */
        db = 20.0 * log10(m / (FFT_N / 4.0) / 32768.0 + 1e-12);
        if (db > DB_TOP) db = DB_TOP;
        if (db < DB_BOT) db = DB_BOT;

        /* 快攻击、慢释放，视觉更像频谱仪 */
        if (db > dispDb[c]) dispDb[c] = db;
        else                dispDb[c] += (db - dispDb[c]) * 0.15;

        if (db > peakDb[c]) peakDb[c] = db;
        else {
            peakDb[c] -= 0.4;                  /* 每帧缓慢下落 */
            if (peakDb[c] < DB_BOT) peakDb[c] = DB_BOT;
        }
    }

    memmove(acc, acc + FFT_N, (accN - FFT_N) * sizeof(double));
    accN -= FFT_N;
    waterfall_push();   /* 写入瀑布图一行 */
}

/* ---------------- 音频采集 ---------------- */
/* WAVE_MAPPER 的 WinMM caps 名称只是映射器别名。默认设备成功打开时，通过
 * Core Audio 读取默认捕获端点的友好名称；失败则返回 0，由调用者回退。 */
static int get_default_capture_name(wchar_t *out, size_t cch)
{
    IMMDeviceEnumerator *enumerator = NULL;
    IMMDevice *device = NULL;
    IPropertyStore *store = NULL;
    PROPVARIANT var;
    HRESULT hr, co;
    int got = 0;
    int didInit = 0;

    if (!out || cch < 2) return 0;
    out[0] = 0;
    co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(co)) didInit = 1;
    else if (co != RPC_E_CHANGED_MODE) return 0;

    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                          &IID_IMMDeviceEnumerator, (void **)&enumerator);
    if (SUCCEEDED(hr) && enumerator) {
        hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(
                 enumerator, eCapture, eConsole, &device);
        if (SUCCEEDED(hr) && device) {
            hr = IMMDevice_OpenPropertyStore(device, STGM_READ, &store);
            if (SUCCEEDED(hr) && store) {
                ZeroMemory(&var, sizeof(var));
                hr = IPropertyStore_GetValue(store, &PKEY_Device_FriendlyName, &var);
                if (SUCCEEDED(hr) && var.vt == VT_LPWSTR && var.pwszVal && var.pwszVal[0]) {
                    wcsncpy(out, var.pwszVal, cch - 1);
                    out[cch - 1] = 0;
                    got = out[0] != 0;
                }
                PropVariantClear(&var);
            }
        }
    }

    if (store) IPropertyStore_Release(store);
    if (device) IMMDevice_Release(device);
    if (enumerator) IMMDeviceEnumerator_Release(enumerator);
    if (didInit) CoUninitialize();
    return got;
}

/* 关闭/放弃设备后清掉已投递但尚未处理的回调。否则句柄值被系统复用时，
 * 旧设备的延迟 MM_WIM_DATA 可能通过下面的 wp==g_hWave 检查。 */
static void drain_wavein_messages(void)
{
    MSG m;
    if (!g_hwnd) return;
    while (PeekMessageW(&m, g_hwnd, MM_WIM_DATA, MM_WIM_DATA, PM_REMOVE))
        ;
}

/* 放弃一次未完成的打开：停止/复位已入队缓冲，逆准备所有已准备的头，再关闭。
 * waveInReset 可能回调缓冲完成消息，此时 g_acceptData==0 会让窗口过程直接忽略。 */
static void abort_capture_open(HWAVEIN h, int prepared, int queued)
{
    int i;
    if (!h) return;
    g_acceptData = 0;
    if (queued) {
        waveInReset(h);
        for (i = 0; i < prepared; i++)
            waveInUnprepareHeader(h, &g_hdr[i], sizeof(WAVEHDR));
    } else {
        /* 只有已 prepare 但从未入队的头需要逆准备。 */
        for (i = 0; i < prepared; i++)
            waveInUnprepareHeader(h, &g_hdr[i], sizeof(WAVEHDR));
    }
    waveInClose(h);
    drain_wavein_messages();
}

static int init_capture(HWND hwnd)
{
    WAVEFORMATEX wf;
    MMRESULT r;
    int i, dev, numDevs, prepared, queued;
    const int rates[] = { 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000 };
    const int nRates = (int)(sizeof(rates) / sizeof(rates[0]));

    g_openErr  = MMSYSERR_NOERROR;
    g_acceptData = 0;
    numDevs    = waveInGetNumDevs();
    g_devCount = numDevs;

    ZeroMemory(&wf, sizeof(wf));
    wf.wFormatTag   = WAVE_FORMAT_PCM;
    wf.nChannels    = 1;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign  = 2;

    /* 先试默认输入设备（WAVE_MAPPER），失败后逐个设备尝试。
     * RDP 会话中被重定向的 "Remote Audio" 录音设备可能不是默认设备；
     * 完全没有录音设备时 waveInGetNumDevs()=0，映射器也会失败。 */
    for (dev = -1; dev < numDevs && !g_hWave; dev++) {
        UINT devId = (dev < 0) ? (UINT)WAVE_MAPPER : (UINT)dev;
        for (i = 0; i < nRates; i++) {
            wf.nSamplesPerSec   = rates[i];
            wf.nAvgBytesPerSec  = wf.nSamplesPerSec * wf.nBlockAlign;
            r = waveInOpen(&g_hWave, devId, &wf, (DWORD_PTR)hwnd, 0, CALLBACK_WINDOW);
            if (r == MMSYSERR_NOERROR) {
                g_sr = rates[i];
                g_fMax = g_sr * 0.5;
                if (g_fMax > F_MAX) g_fMax = F_MAX;
                g_usedDev = devId;
                break;
            }
            g_openErr = r;
            g_hWave = NULL;
        }
    }
    if (!g_hWave) return 0;

    prepared = 0;
    queued = 0;
    for (i = 0; i < 2; i++) {
        ZeroMemory(&g_hdr[i], sizeof(WAVEHDR));
        g_hdr[i].lpData         = (LPSTR)g_buf[i];
        g_hdr[i].dwBufferLength = sizeof(g_buf[i]);
        r = waveInPrepareHeader(g_hWave, &g_hdr[i], sizeof(WAVEHDR));
        if (r) {
            g_openErr = r;
            abort_capture_open(g_hWave, prepared, queued);
            g_hWave = NULL;
            return 0;
        }
        prepared++;
        r = waveInAddBuffer(g_hWave, &g_hdr[i], sizeof(WAVEHDR));
        if (r) {
            g_openErr = r;
            abort_capture_open(g_hWave, prepared, queued);
            g_hWave = NULL;
            return 0;
        }
        queued++;
    }
    r = waveInStart(g_hWave);
    if (r) {
        g_openErr = r;
        abort_capture_open(g_hWave, prepared, queued);
        g_hWave = NULL;
        return 0;
    }
    g_acceptData = 1;
    build_grid();
    /* 记录设备名并更新标题栏，便于确认当前使用的输入设备 */
    {
        WAVEINCAPSW caps;
        wchar_t title[320];
        wchar_t range[40];
        int k;
        ZeroMemory(&caps, sizeof(caps));
        g_devName[0] = 0;
        if (g_usedDev == (UINT)WAVE_MAPPER) {
            if (!get_default_capture_name(g_devName, 128)) {
                /* Core Audio 不可用时，仍可显示 WinMM 映射器名称。 */
                if (waveInGetDevCapsW(g_usedDev, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
                    for (k = 0; k < 127 && caps.szPname[k]; k++)
                        g_devName[k] = caps.szPname[k];
                    g_devName[k] = 0;
                }
            }
        } else if (waveInGetDevCapsW(g_usedDev, &caps, sizeof(caps)) == MMSYSERR_NOERROR) {
            for (k = 0; k < 127 && caps.szPname[k]; k++)
                g_devName[k] = caps.szPname[k];
            g_devName[k] = 0;
        }
        swprintf(range, 40, L"%g kHz", g_fMax / 1000.0);
        if (g_devName[0])
            swprintf(title, 320, L"实时频谱分析仪 - %s (20Hz–%s, 对数轴)", g_devName, range);
        else
            swprintf(title, 320, L"实时频谱分析仪 (20Hz–%s, 对数轴)", range);
        SetWindowTextW(hwnd, title);
    }
    return 1;
}

static void close_capture(void)
{
    int i;
    HWAVEIN h = g_hWave;
    if (!h) return;
    g_acceptData = 0;          /* Reset 触发的完成回调不再回填缓冲 */
    waveInStop(h);
    waveInReset(h);
    for (i = 0; i < 2; i++)
        waveInUnprepareHeader(h, &g_hdr[i], sizeof(WAVEHDR));
    waveInClose(h);
    g_hWave = NULL;
    drain_wavein_messages();
}

/* ---------------- 绘制 ---------------- */
static const double GRID_DB[5]   = { 0, -20, -40, -60, -80 };
/* inferno 风格热力色带：黑 → 紫 → 洋红 → 橙 → 亮黄 */
static void build_palette(void)
{
    static const double st[5][4] = {
        { 0.00,   0,   0,   0 },
        { 0.25,  76,   0, 110 },
        { 0.50, 190,  40,  80 },
        { 0.75, 250, 140,  20 },
        { 1.00, 255, 250, 200 }
    };
    int i, s;
    for (i = 0; i < 256; i++) {
        double t = i / 255.0;
        double t0, t1, f, r, g, b;
        s = 0;
        while (s < 3 && t > st[s + 1][0]) s++;
        t0 = st[s][0];
        t1 = st[s + 1][0];
        f = (t1 > t0) ? (t - t0) / (t1 - t0) : 0.0;
        if (f < 0.0) f = 0.0;
        if (f > 1.0) f = 1.0;
        r = st[s][1] + (st[s + 1][1] - st[s][1]) * f;
        g = st[s][2] + (st[s + 1][2] - st[s][2]) * f;
        b = st[s][3] + (st[s + 1][3] - st[s][3]) * f;
        g_palette[i] = ((DWORD)(r + 0.5) << 16) | ((DWORD)(g + 0.5) << 8) | (DWORD)(b + 0.5);
    }
}

/* 创建瀑布图 DIB（top-down，行 0 在顶部），高度 g_rows 行 */
static void waterfall_init(void)
{
    BITMAPINFO bmi;
    ZeroMemory(&bmi, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(bmi.bmiHeader);
    bmi.bmiHeader.biWidth       = RES_X;
    bmi.bmiHeader.biHeight      = -g_rows;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    g_waterDC = CreateCompatibleDC(NULL);
    if (!g_waterDC) return;
    g_waterDib = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS,
                                  (VOID **)&g_waterBits, NULL, 0);
    if (!g_waterDib) {
        DeleteDC(g_waterDC);
        g_waterDC = NULL;
        return;
    }
    g_waterOldBmp = SelectObject(g_waterDC, g_waterDib);
    if (!g_waterOldBmp || g_waterOldBmp == HGDI_ERROR) {
        if (g_waterOldBmp == HGDI_ERROR) g_waterOldBmp = NULL;
        DeleteObject(g_waterDib);
        g_waterDib = NULL;
        g_waterBits = NULL;
        DeleteDC(g_waterDC);
        g_waterDC = NULL;
        return;
    }
    memset(g_waterBits, 0, (size_t)g_rows * RES_X * sizeof(DWORD));
}

/* 每帧 FFT 后调用：像素缓冲下滚一行，顶部写入当前频谱颜色行（瀑布自上而下流动） */
static void waterfall_push(void)
{
    int c;
    DWORD *row;
    if (!g_waterBits || g_rows < 2) return;
    memmove(g_waterBits + RES_X, g_waterBits,
            (size_t)(g_rows - 1) * RES_X * sizeof(DWORD));
    row = g_waterBits;
    for (c = 0; c < RES_X; c++) {
        double t = (dispDb[c] - DB_BOT) / (DB_TOP - DB_BOT);
        int idx;
        if (t < 0.0) t = 0.0;
        if (t > 1.0) t = 1.0;
        idx = (int)(t * 255.0 + 0.5);
        row[c] = g_palette[idx];
    }
}

/* 下半窗格：拉伸瀑布图 DIB + 边框 + 时间/频率标注 */
static void draw_waterfall(HDC mem, int x0, int y0, int x1, int y1)
{
    int plotW = x1 - x0, plotH = y1 - y0;
    int i;
    if (plotW < 60 || plotH < 30) return;

    if (g_waterDib && g_waterDC && g_waterBits) {
        SetStretchBltMode(mem, HALFTONE);
        StretchBlt(mem, x0, y0, plotW, plotH,
                   g_waterDC, 0, 0, RES_X, g_rows, SRCCOPY);
    }

    {
        HPEN framePen = CreatePen(PS_SOLID, 1, RGB(120, 130, 140));
        if (framePen) {
            HGDIOBJ oldPen = SelectObject(mem, framePen);
            HGDIOBJ oldBrush = SelectObject(mem, GetStockObject(NULL_BRUSH));
            if (oldPen && oldPen != HGDI_ERROR && oldBrush && oldBrush != HGDI_ERROR)
                Rectangle(mem, x0, y0, x1, y1);
            /* 先把 DC 里的对象换回来，才能删除自建画笔。 */
            if (oldBrush && oldBrush != HGDI_ERROR) SelectObject(mem, oldBrush);
            if (oldPen && oldPen != HGDI_ERROR) SelectObject(mem, oldPen);
            DeleteObject(framePen);
        }
    }

    /* 左侧时间标注：顶部 = 现在，底部 = secs 秒前（瀑布自上而下流动） */
    {
        wchar_t tlab[24];
        RECT r;
        int secs = (g_sr > 0) ? (int)((double)g_rows * CHUNK / g_sr + 0.5) : 30;
        SetTextColor(mem, RGB(150, 160, 172));
        swprintf(tlab, 24, L"-%ds", secs);
        r.left = 0; r.top = y1 - 16; r.right = x0 - 6; r.bottom = y1;
        DrawTextW(mem, tlab, -1, &r, DT_RIGHT | DT_SINGLELINE);
        r.top = y0 + 2; r.bottom = y0 + 18;
        DrawTextW(mem, L"现在", -1, &r, DT_RIGHT | DT_SINGLELINE);
    }

    /* 频率标签（上下窗格共用，画在瀑布图下方） */
    SetTextColor(mem, RGB(150, 160, 172));
    for (i = 0; i < g_gridN; i++) {
        int x = x0 + (int)(log(g_gridF[i] / F_MIN) / log(g_fMax / F_MIN) * plotW + 0.5);
        RECT r = { x - 30, y1 + 6, x + 30, y1 + 26 };
        DrawTextW(mem, g_gridLab[i], -1, &r,
                  DT_CENTER | DT_TOP | DT_SINGLELINE);
    }
}

static void paint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    HDC mem;
    HBITMAP bmp;
    HGDIOBJ bmpOld;
    int W, H, x0, y0, x1, y1, wy0, wy1, plotW, plotH, i, titleRight;

    GetClientRect(hwnd, &rc);
    W = rc.right; H = rc.bottom;

    mem    = CreateCompatibleDC(dc);
    bmp    = CreateCompatibleBitmap(dc, W, H);
    bmpOld = SelectObject(mem, bmp);

    /* 背景 */
    {
        HBRUSH bg = CreateSolidBrush(RGB(8, 8, 12));
        FillRect(mem, &rc, bg);
        DeleteObject(bg);
    }

    x0 = 58; x1 = W - 16;
    /* 上下窗格布局：上 = 实时频谱（约 52%），下 = 瀑布图，中间 24px 画瀑布图标题 */
    {
        int availTop = 34, availBot = H - 46;
        int totalH = availBot - availTop;
        y0  = availTop;
        y1  = y0 + (int)(totalH * 0.52);
        wy0 = y1 + 24;
        wy1 = availBot;
    }
    plotW = x1 - x0; plotH = y1 - y0;

    HFONT font = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HFONT oldFont = (HFONT)SelectObject(mem, font);
    SetBkMode(mem, TRANSPARENT);

    /* 标题与状态栏 */
    SetTextColor(mem, RGB(225, 230, 235));
    {
        wchar_t title[160];
        SIZE ts = { 0, 0 };
        swprintf(title, 160, L"麦克风实时频谱  20 Hz – %g kHz（对数频率轴）",
                 g_fMax / 1000.0);
        /* TextOutW 的最后一个参数是字符数，不是 DrawTextW 那种 -1 哨兵。 */
        TextOutW(mem, x0, 8, title, (int)wcslen(title));
        GetTextExtentPoint32W(mem, title, (int)wcslen(title), &ts);
        titleRight = x0 + ts.cx;
    }
    {
        wchar_t wst[192];
        /* 状态栏只占标题右侧的空间；失败时错误串较长，用省略号裁切而不是
         * 覆盖左边的程序标题。 */
        RECT tr = { titleRight + 16, 6, x1, 26 };
        DWORD age = (DWORD)(GetTickCount() - g_lastDataTick);
        COLORREF color;
        if (!g_capOK) {
            swprintf(wst, 192,
                     L"OPEN FAILED: code %u | devs=%d | 重试 #%d | ESC = exit",
                     (unsigned)g_openErr, g_devCount, g_recoveries);
            color = RGB(255, 90, 90);
        } else if (age > 1200) {
            wchar_t we[160];
            we[0] = 0;
            if (g_addErr != MMSYSERR_NOERROR)
                waveInGetErrorTextW(g_addErr, we, 160);
            if (we[0])
                swprintf(wst, 192, L"STALLED: %s - restarting #%d", we, g_recoveries);
            else
                swprintf(wst, 192, L"CAPTURE STALLED (%lums no data) - restarting #%d | ESC = exit",
                         (unsigned long)age, g_recoveries);
            color = RGB(255, 170, 60);
        } else {
            wchar_t inStr[40];
            if (g_peakIn <= 0)
                swprintf(inStr, 40, L"SILENT(0)");
            else
                swprintf(inStr, 40, L"%.1fdBFS", 20.0 * log10((double)g_peakIn / 32767.0));
            swprintf(wst, 192, L"%s | SR %.0f Hz | FFT %d | bin %.2f Hz | %ld buf | IN %s | ESC = exit",
                     L"LIVE",
                     g_sr, FFT_N, g_sr / FFT_N, g_bufCount, inStr);
            color = RGB(150, 160, 170);
        }
        SetTextColor(mem, color);
        DrawTextW(mem, wst, -1, &tr,
                  DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    if (plotW >= 60 && plotH >= 60) {
        HPEN gridPen  = CreatePen(PS_SOLID, 1, RGB(42, 48, 58));
        HPEN framePen = CreatePen(PS_SOLID, 1, RGB(120, 130, 140));
        HBRUSH barBrush  = CreateSolidBrush(RGB(0, 190, 255));   /* 亮青色：与近黑背景高对比 */
        HBRUSH capBrush  = CreateSolidBrush(RGB(180, 245, 255)); /* 柱顶亮线，增强可读性 */
        HBRUSH peakBrush = CreateSolidBrush(RGB(255, 82, 62));
        HPEN oldPen = (HPEN)SelectObject(mem, gridPen);

        SetTextColor(mem, RGB(150, 160, 172));

        /* 水平 dB 网格 */
        for (i = 0; i < 5; i++) {
            int y = y0 + (int)((DB_TOP - GRID_DB[i]) / (DB_TOP - DB_BOT) * plotH + 0.5);
            MoveToEx(mem, x0, y, NULL);
            LineTo(mem, x1, y);
            {
                wchar_t lab[16];
                RECT r = { 0, y - 9, x0 - 6, y + 9 };
                swprintf(lab, 16, L"%d", (int)GRID_DB[i]);
                DrawTextW(mem, lab, -1, &r, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
        }

        /* 垂直频率网格（对数分布；文字标签统一画在瀑布图底部） */
        for (i = 0; i < g_gridN; i++) {
            int x = x0 + (int)(log(g_gridF[i] / F_MIN) / log(g_fMax / F_MIN) * plotW + 0.5);
            MoveToEx(mem, x, y0, NULL);
            LineTo(mem, x, y1);
        }

        /* 频谱柱 + 峰值保持 */
        for (i = 0; i < plotW; i++) {
            int c = (int)((double)i / (plotW - 1) * (RES_X - 1));
            int h, py;
            RECT r;

            h = (int)((dispDb[c] - DB_BOT) / (DB_TOP - DB_BOT) * plotH + 0.5);
            if (h > 0) {
                r.left = x0 + i; r.right = x0 + i + 1;
                r.top = y1 - h; r.bottom = y1;
                FillRect(mem, &r, barBrush);
                if (h > 2) {   /* 柱顶 2px 亮线 */
                    r.top = y1 - h; r.bottom = y1 - h + 2;
                    FillRect(mem, &r, capBrush);
                }
            }
            if (peakDb[c] > DB_BOT + 0.5) {
                py = y0 + (int)((DB_TOP - peakDb[c]) / (DB_TOP - DB_BOT) * plotH);
                r.left = x0 + i; r.top = py; r.right = x0 + i + 1; r.bottom = py + 1;
                FillRect(mem, &r, peakBrush);
            }
        }

        SelectObject(mem, oldPen);
        DeleteObject(gridPen);
        DeleteObject(barBrush);
        DeleteObject(capBrush);
        DeleteObject(peakBrush);
        /* 边框选入 NULL_BRUSH，使 Rectangle 只描边不填充内部（内存 DC 默认
         * 画刷是白色）。用完先恢复旧画笔/画刷，再删除自建画笔。 */
        if (framePen) {
            HGDIOBJ oldFramePen = SelectObject(mem, framePen);
            HGDIOBJ oldBrush = SelectObject(mem, GetStockObject(NULL_BRUSH));
            if (oldFramePen && oldFramePen != HGDI_ERROR && oldBrush && oldBrush != HGDI_ERROR)
                Rectangle(mem, x0, y0, x1, y1);
            if (oldBrush && oldBrush != HGDI_ERROR) SelectObject(mem, oldBrush);
            if (oldFramePen && oldFramePen != HGDI_ERROR) SelectObject(mem, oldFramePen);
            DeleteObject(framePen);
        }
    }

    /* 下半窗格：频谱瀑布图 */
    if (plotW >= 60 && wy1 - wy0 >= 30) {
        wchar_t wlab[64];
        int secs = (g_sr > 0) ? (int)((double)g_rows * CHUNK / g_sr + 0.5) : 30;
        swprintf(wlab, 64, L"频谱瀑布图 · 最近 %d 秒 · 时间向下滚动", secs);
        SetTextColor(mem, RGB(170, 180, 190));
        TextOutW(mem, x0, y1 + 5, wlab, (int)wcslen(wlab));
        draw_waterfall(mem, x0, wy0, x1, wy1);
    }

    SelectObject(mem, oldFont);
    DeleteObject(font);
    BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, bmpOld);   /* HGDIOBJ，恢复原位图 */
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

/* ---------------- 窗口过程 ---------------- */
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        int c;
        g_hwnd = hwnd;
        fft_init();
        for (c = 0; c < RES_X; c++) { dispDb[c] = DB_BOT; peakDb[c] = DB_BOT; }
        build_grid();               /* 打开失败时也保证默认 15 kHz 轴可用 */
        g_capOK = init_capture(hwnd);
        /* 瀑布图行数 = 30 秒内的 FFT 帧数（随采样率变化） */
        g_rows = 350;
        if (g_capOK && g_sr > 0)
            g_rows = (int)(30.0 * g_sr / CHUNK + 0.5);
        if (g_rows < 32)  g_rows = 32;  /* 8 kHz 时 59 行，仍对应完整 30 秒 */
        if (g_rows > 600) g_rows = 600;
        build_palette();
        waterfall_init();
        g_lastDataTick = GetTickCount();
        SetTimer(hwnd, 1, 500, NULL);   /* 采集看门狗 */
        /* 打开失败不再弹模态错误框：状态栏显示详细诊断（错误码/设备数），
         * 看门狗每 3 秒自动重试。 */
        return 0;
    }

    /* waveIn 回调消息（CALLBACK_WINDOW 模式）：
     *   wParam = 设备句柄，lParam = WAVEHDR*。
     *   旧版本误用自己定义的 WM_AUDIODATA 接收，导致 MM_WIM_DATA 被
     *   DefWindowProc 丢弃、缓冲不回填，两个缓冲填满后采集即停止。 */
    case MM_WIM_DATA: {
        WAVEHDR *h = (WAVEHDR *)lp;
        if (g_closing || !g_acceptData || !g_hWave || !h || wp != (WPARAM)g_hWave ||
            (h != &g_hdr[0] && h != &g_hdr[1]))
            return 0;   /* 丢弃属于旧设备实例（已重启/关闭）的残留消息 */
        if (h->dwBytesRecorded > 0)
        {
            const short *smp = (const short *)(const char *)h->lpData;
            int n = (int)(h->dwBytesRecorded / 2);
            int space = FFT_N + CHUNK - accN;
            int i;
            long pk = 0;
            g_lastDataTick = GetTickCount();
            g_bufCount++;
            if (n > space) n = space;
            for (i = 0; i < n; i++) {
                long v = (long)smp[i];
                if (v < 0) v = -v;
                if (v > pk) pk = v;
                acc[accN + i] = (double)smp[i];
            }
            g_peakIn = pk;
            accN += n;
            while (accN >= FFT_N)
                analyze();
        }
        {
            MMRESULT rr = waveInAddBuffer(g_hWave, h, sizeof(WAVEHDR));
            if (rr != MMSYSERR_NOERROR)
                g_addErr = rr;
            else
                g_addErr = MMSYSERR_NOERROR;
        }
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }

    /* 看门狗：采集停滞自动重启设备；打开失败定时重试 */
    case WM_TIMER:
        if (wp == 1 && !g_closing) {
            DWORD age = (DWORD)(GetTickCount() - g_lastDataTick);
            if (g_capOK && g_hWave) {
                if (age > 2500) {
                    g_recoveries++;
                    close_capture();
                    g_capOK = init_capture(hwnd);
                    accN = 0;
                    g_lastDataTick = GetTickCount();
                    g_addErr = MMSYSERR_NOERROR;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            } else if (!g_capOK) {
                if (age > 3000) {
                    g_recoveries++;
                    g_capOK = init_capture(hwnd);
                    accN = 0;
                    g_lastDataTick = GetTickCount();
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
        }
        return 0;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
        break;

    case WM_SIZE:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;

    case WM_ERASEBKGND:
        return 1;   /* 双缓冲绘制，避免闪烁 */

    case WM_PAINT:
        paint(hwnd);
        return 0;

    case WM_DESTROY:
        g_closing = 1;
        KillTimer(hwnd, 1);
        close_capture();
        if (g_waterDC) {
            if (g_waterOldBmp) { SelectObject(g_waterDC, g_waterOldBmp); g_waterOldBmp = NULL; }
            if (g_waterDib) { DeleteObject(g_waterDib); g_waterDib = NULL; }
            DeleteDC(g_waterDC);
            g_waterDC = NULL;
        }
        if (g_waterDib) { DeleteObject(g_waterDib); g_waterDib = NULL; }
        g_waterBits = NULL;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* ---------------- 入口 ---------------- */
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR cmdLine, int show)
{
    WNDCLASSEXW wc;
    HWND hwnd;
    MSG msg;

    (void)hPrev; (void)cmdLine;

    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = hInst;
    wc.lpszClassName = L"SpectrumAnalyzerWin32Class";
    wc.hCursor       = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    /* 资源中的多尺寸图标同时用于 EXE 文件、标题栏、任务栏和 Alt+Tab。 */
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), 0);
    if (!wc.hIconSm) wc.hIconSm = wc.hIcon;

    if (!RegisterClassExW(&wc)) return 0;

    hwnd = CreateWindowW(L"SpectrumAnalyzerWin32Class",
                         L"实时频谱分析仪 - 麦克风输入 (20Hz–15kHz, 对数轴 + 30s 瀑布图)",
                         WS_OVERLAPPEDWINDOW,
                         CW_USEDEFAULT, CW_USEDEFAULT, 1000, 700,
                         NULL, NULL, hInst, NULL);
    if (!hwnd) return 0;

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    while (GetMessage(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return (int)msg.wParam;
}
