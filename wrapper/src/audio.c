/* waveOut hooks: log what the sound code (Director's MacroMix, QuickTime) opens and how fast it feeds the device. */
#include "hooks.h"
#include <mmsystem.h>
#include <intrin.h>

typedef struct {
    HWAVEOUT h;
    DWORD rate;             /* bytes per second of the format */
    LONGLONG bytes;         /* written since the last report */
    DWORD writes, since;    /* waveOutWrite calls since the last report, its time */
    LPWAVEHDR hdrs[32];     /* buffers written to the device, to count those still queued */
    DWORD max_queued;       /* bytes queued (written, not played) at most since the last report */
    DWORD underruns;        /* writes that found nothing queued: the device ran dry (a gap in the sound) */
} Stream;

static Stream g_streams[16];
static CRITICAL_SECTION g_lock;
static LONG g_init;

static Stream *find(HWAVEOUT h)
{
    for (int i = 0; i < ARRAYSIZE(g_streams); i++)
        if (g_streams[i].h == h) return &g_streams[i];
    return NULL;
}

static MMRESULT (WINAPI *real_waveOutOpen)(LPHWAVEOUT, UINT, LPCWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
static MMRESULT WINAPI my_waveOutOpen(LPHWAVEOUT out, UINT dev, LPCWAVEFORMATEX f, DWORD_PTR cb, DWORD_PTR inst, DWORD flags)
{
    MMRESULT r = real_waveOutOpen(out, dev, f, cb, inst, flags);
    log_debug("waveOutOpen(dev %d, tag %u, %u ch, %lu Hz, %u bits, flags %lx) = %u, %p from %s", (int)dev,
              f ? f->wFormatTag : 0, f ? f->nChannels : 0, f ? f->nSamplesPerSec : 0, f ? f->wBitsPerSample : 0,
              flags, r, out && !r && !(flags & WAVE_FORMAT_QUERY) ? (void *)*out : NULL, caller_of(_ReturnAddress()));
    if (!r && out && !(flags & WAVE_FORMAT_QUERY)) {
        EnterCriticalSection(&g_lock);
        Stream *s = find(NULL);
        if (s) {
            ZeroMemory(s, sizeof *s);
            s->h = *out;
            s->rate = f->nAvgBytesPerSec;
            s->since = GetTickCount();
        }
        LeaveCriticalSection(&g_lock);
    }
    return r;
}

static MMRESULT (WINAPI *real_waveOutClose)(HWAVEOUT);
static MMRESULT WINAPI my_waveOutClose(HWAVEOUT h)
{
    EnterCriticalSection(&g_lock);
    Stream *s = find(h);
    if (s) s->h = NULL;
    LeaveCriticalSection(&g_lock);
    log_debug("waveOutClose(%p)", h);
    return real_waveOutClose(h);
}

static MMRESULT (WINAPI *real_waveOutWrite)(HWAVEOUT, LPWAVEHDR, UINT);
static MMRESULT WINAPI my_waveOutWrite(HWAVEOUT h, LPWAVEHDR hdr, UINT size)
{
    MMRESULT r = real_waveOutWrite(h, hdr, size);
    EnterCriticalSection(&g_lock);
    Stream *s = find(h);
    if (s) {
        s->bytes += hdr->dwBufferLength;
        s->writes++;
        DWORD queued = 0;
        int free_slot = -1, i;
        for (i = 0; i < ARRAYSIZE(s->hdrs); i++) {
            if (s->hdrs[i] == hdr) break;
            if (s->hdrs[i] && !(s->hdrs[i]->dwFlags & WHDR_DONE)) queued += s->hdrs[i]->dwBufferLength;
            else if (free_slot < 0 && (!s->hdrs[i] || s->hdrs[i]->dwFlags & WHDR_DONE)) free_slot = i;
        }
        for (int j = i + 1; j < ARRAYSIZE(s->hdrs); j++)
            if (s->hdrs[j] && !(s->hdrs[j]->dwFlags & WHDR_DONE)) queued += s->hdrs[j]->dwBufferLength;
        if (i == ARRAYSIZE(s->hdrs) && free_slot >= 0) s->hdrs[free_slot] = hdr;
        if (!queued && s->writes > 1) s->underruns++;
        queued += hdr->dwBufferLength;
        if (queued > s->max_queued) s->max_queued = queued;
        DWORD now = GetTickCount();
        if (now - s->since >= 2000) {
            log_debug("waveOut %p: %lu writes of %lu bytes, %.0f%% of real time, up to %lu ms queued, %lu underruns", h, s->writes,
                      hdr->dwBufferLength, s->rate ? 100.0 * s->bytes * 1000 / ((double)s->rate * (now - s->since)) : 0.0,
                      s->rate ? (DWORD)((LONGLONG)s->max_queued * 1000 / s->rate) : 0, s->underruns);
            s->max_queued = 0;
            s->underruns = 0;
            s->bytes = 0;
            s->writes = 0;
            s->since = now;
        }
    }
    LeaveCriticalSection(&g_lock);
    return r;
}

int audio_install(HMODULE mod)
{
    if (!InterlockedExchange(&g_init, 1)) InitializeCriticalSection(&g_lock);
    int n = 0;
    n += hook_iat(mod, "winmm.dll", "waveOutOpen", my_waveOutOpen, (void **)&real_waveOutOpen);
    n += hook_iat(mod, "winmm.dll", "waveOutClose", my_waveOutClose, (void **)&real_waveOutClose);
    n += hook_iat(mod, "winmm.dll", "waveOutWrite", my_waveOutWrite, (void **)&real_waveOutWrite);
    return n;
}
