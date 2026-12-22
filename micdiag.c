/* =====================================================================
 * micdiag.c — 麦克风采集诊断工具（控制台程序）
 * 用途：排查 spectrum.exe "麦克风不能保持打开" 的原因
 *   1) 枚举系统所有 waveIn 输入设备及名称/格式
 *   2) 依次尝试 48000/44100/16000/8000 Hz 单声道16bit 打开并持续采集数秒
 *   3) 报告帧数/字节数；若采集期间 waveInAddBuffer 失败或 >2s 无数据会明确报出
 * 编译: x86_64-w64-mingw32-gcc micdiag.c -O2 -static -o micdiag.exe -lwinmm
 * ===================================================================== */
#include <windows.h>
#include <mmsystem.h>
#include <stdio.h>
#include <math.h>
#include <string.h>

static HANDLE g_ev = NULL;
static HWAVEIN g_in = NULL;

/* 输入幅度统计：判断设备送出的是真声音还是全零静音数据 */
static long   g_peak  = 0;
static double g_sumsq = 0.0;
static long   g_nsamp = 0;

static void mmtext(MMRESULT r, char *out, int n)
{
    wchar_t w[512];
    if (waveInGetErrorTextW(r, w, 512) == MMSYSERR_NOERROR)
        WideCharToMultiByte(CP_ACP, 0, w, -1, out, n, NULL, NULL);
    else
        sprintf(out, "code %lu", (unsigned long)r);
}

/* 尝试以指定采样率打开默认输入设备并持续采集 seconds 秒 */
static int test_rate(UINT rate, int seconds)
{
    WAVEFORMATEX wf;
    WAVEHDR hdr[2];
    static BYTE buf0[16384], buf1[16384];
    MMRESULT r;
    int i;
    DWORD t0, lastData;
    long bytes = 0, frames = 0;
    int stalled = 0;
    g_peak = 0; g_sumsq = 0.0; g_nsamp = 0;

    ZeroMemory(&wf, sizeof(wf));
    wf.wFormatTag      = WAVE_FORMAT_PCM;
    wf.nChannels       = 1;
    wf.nSamplesPerSec  = rate;
    wf.wBitsPerSample  = 16;
    wf.nBlockAlign     = 2;
    wf.nAvgBytesPerSec = rate * 2;

    r = waveInOpen(&g_in, WAVE_MAPPER, &wf, (DWORD_PTR)g_ev, 0, CALLBACK_EVENT);
    if (r != MMSYSERR_NOERROR) {
        char e[512]; mmtext(r, e, sizeof(e));
        printf("[try %5u Hz] waveInOpen FAILED : %s\n", rate, e);
        return 0;
    }
    printf("[try %5u Hz] waveInOpen OK\n", rate);

    for (i = 0; i < 2; i++) {
        ZeroMemory(&hdr[i], sizeof(WAVEHDR));
        hdr[i].lpData         = (LPSTR)(i ? buf1 : buf0);
        hdr[i].dwBufferLength = sizeof(buf0);
        r = waveInPrepareHeader(g_in, &hdr[i], sizeof(WAVEHDR));
        if (r) { printf("[try %5u Hz] prepareHeader FAILED (%lu)\n", rate, (unsigned long)r);
                 waveInClose(g_in); g_in = NULL; return 0; }
        r = waveInAddBuffer(g_in, &hdr[i], sizeof(WAVEHDR));
        if (r) { printf("[try %5u Hz] addBuffer FAILED (%lu)\n", rate, (unsigned long)r);
                 waveInUnprepareHeader(g_in, &hdr[i], sizeof(WAVEHDR));
                 waveInClose(g_in); g_in = NULL; return 0; }
    }

    r = waveInStart(g_in);
    if (r) { char e[512]; mmtext(r, e, sizeof(e));
             printf("[try %5u Hz] waveInStart FAILED : %s\n", rate, e);
             waveInClose(g_in); g_in = NULL; return 0; }

    printf("[try %5u Hz] started, listening %d s ...\n", rate, seconds);
    t0 = GetTickCount();
    lastData = t0;

    while ((DWORD)(GetTickCount() - t0) < (DWORD)(seconds * 1000)) {
        DWORD w = WaitForSingleObject(g_ev, 200);
        if (w == WAIT_OBJECT_0) {
            for (i = 0; i < 2; i++) {
                if ((hdr[i].dwFlags & WHDR_DONE) && hdr[i].dwBytesRecorded > 0) {
                    bytes += (long)hdr[i].dwBytesRecorded;
                    frames++;
                    lastData = GetTickCount();
                    {
                        const short *s = (const short *)(const char *)hdr[i].lpData;
                        long nb = (long)hdr[i].dwBytesRecorded / 2, k;
                        for (k = 0; k < nb; k++) {
                            long v = s[k];
                            if (v < 0) v = -v;
                            if (v > g_peak) g_peak = v;
                            g_sumsq += (double)v * (double)v;
                        }
                        g_nsamp += nb;
                    }
                    MMRESULT rr = waveInAddBuffer(g_in, &hdr[i], sizeof(WAVEHDR));
                    if (rr != MMSYSERR_NOERROR) {
                        char e[512]; mmtext(rr, e, sizeof(e));
                        printf("[try %5u Hz] !! waveInAddBuffer FAILED during capture: %s\n", rate, e);
                    }
                }
            }
        }
        if (!stalled && (DWORD)(GetTickCount() - lastData) > 2000) {
            stalled = 1;
            printf("[try %5u Hz] !! STALLED: no data for >2 s (device silent or reset)\n", rate);
        }
    }

    {
        double rms = g_nsamp ? sqrt(g_sumsq / (double)g_nsamp) : 0.0;
        printf("[try %5u Hz] RESULT: frames=%ld bytes=%ld elapsed=%lums peak=%ld (%.1f dBFS) rms=%.1f  %s\n",
               rate, frames, bytes, (unsigned long)(GetTickCount() - t0),
               g_peak, g_peak > 0 ? 20.0 * log10((double)g_peak / 32767.0) : -999.0,
               rms,
               (bytes > 0 && !stalled) ? (g_peak >= 10 ? "(data flowing, NON-SILENT)"
                                                       : "(data flowing but ALL-NEAR-ZERO = SILENT)")
               : stalled ? "(STALLED - capture stopped)"
                         : "(NO DATA - device silent/blocked)");
        if (bytes > 0 && !stalled && g_peak < 10)
            printf("[try %5u Hz] !! INPUT IS SILENT: check Windows Sound settings - "
                   "input device muted / volume 0 / wrong default device\n", rate);
    }

    waveInStop(g_in);
    waveInReset(g_in);
    for (i = 0; i < 2; i++) waveInUnprepareHeader(g_in, &hdr[i], sizeof(WAVEHDR));
    waveInClose(g_in);
    g_in = NULL;
    if (!(bytes > 0) || stalled) return 0;
    return (g_peak >= 10) ? 2 : 1;   /* 2=有声, 1=有数据但静音 */
}

int main(void)
{
    UINT n, i;
    WAVEINCAPSW caps;
    MMRESULT r;
    int anyData = 0, anyLoud = 0;

    g_ev = CreateEvent(NULL, FALSE, FALSE, NULL);
    if (!g_ev) { printf("CreateEvent failed (%lu)\n", (unsigned long)GetLastError()); return 1; }

    n = waveInGetNumDevs();
    printf("waveInGetNumDevs = %u\n", n);

    if (n == 0) {
        printf("NO waveform-audio input devices installed.\n");
        return 2;
    }

    printf("--- installed input devices ---\n");
    for (i = 0; i < n; i++) {
        ZeroMemory(&caps, sizeof(caps));
        r = waveInGetDevCapsW(i, &caps, sizeof(caps));
        if (r != MMSYSERR_NOERROR) { printf("[%u] caps query failed (%lu)\n", i, (unsigned long)r); continue; }
        char name[128];
        WideCharToMultiByte(CP_ACP, 0, caps.szPname, -1, name, sizeof(name), NULL, NULL);
        printf("[%u] \"%s\"  dwFormats=0x%08X\n", i, name, (unsigned)caps.dwFormats);
    }

    ZeroMemory(&caps, sizeof(caps));
    r = waveInGetDevCapsW(WAVE_MAPPER, &caps, sizeof(caps));
    if (r == MMSYSERR_NOERROR) {
        char name[128];
        WideCharToMultiByte(CP_ACP, 0, caps.szPname, -1, name, sizeof(name), NULL, NULL);
        printf("--- default input device (WAVE_MAPPER) ---\n\"%s\"\n", name);
    } else {
        char e[512]; mmtext(r, e, sizeof(e));
        printf("--- default device query failed: %s ---\n", e);
    }

    printf("--- capture tests (mono 16-bit, sustained) ---\n");
    {
        int st;
        st = test_rate(48000, 5); if (st) anyData = 1; if (st == 2) anyLoud = 1;
        st = test_rate(44100, 3); if (st) anyData = 1; if (st == 2) anyLoud = 1;
        st = test_rate(16000, 2); if (st) anyData = 1; if (st == 2) anyLoud = 1;
        st = test_rate(8000, 2);  if (st) anyData = 1; if (st == 2) anyLoud = 1;
    }

    if (anyLoud)
        printf("== RESULT: at least one rate delivers NON-SILENT audio ==\n");
    else if (anyData)
        printf("== RESULT: data flows but is ALL-NEAR-ZERO (SILENT INPUT).\n"
               "   -> Check Windows Sound settings: input not muted, input volume > 0,\n"
               "      correct default recording device selected.\n");
    else
        printf("== RESULT: all rates failed or delivered no data ==\n");
    return anyData ? 0 : 1;
}
