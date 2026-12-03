/* Kernel32 hooks: free disk space, the temp folder, modules loaded later, file access log. */
#include "hooks.h"
#include <intrin.h>
#include <mmsystem.h>

/* Director computes free bytes = clusters * sectors * bytes in a signed 32-bit int (FUN_004abd39): with today's
   disks it overflows and the projector stops with "Problem opening <temp>" (-34, disk full). Report at most 1 GB. */
static BOOL (WINAPI *real_GetDiskFreeSpaceA)(LPCSTR, LPDWORD, LPDWORD, LPDWORD, LPDWORD);
static BOOL WINAPI my_GetDiskFreeSpaceA(LPCSTR root, LPDWORD spc, LPDWORD bps, LPDWORD free_clusters, LPDWORD clusters)
{
    BOOL ok = real_GetDiskFreeSpaceA(root, spc, bps, free_clusters, clusters);
    if (ok && spc && bps && *spc && *bps) {
        DWORD max = (1u << 30) / (*spc * *bps);
        if (free_clusters && *free_clusters > max) *free_clusters = max;
        if (clusters && *clusters > max) *clusters = max;
    }
    log_debug("GetDiskFreeSpaceA(%s) = %d", root ? root : "NULL", ok);
    return ok;
}

/* The projector's temp files go in <game>\temp, not in the user's profile. */
static DWORD (WINAPI *real_GetTempPathA)(DWORD, LPSTR);
static DWORD WINAPI my_GetTempPathA(DWORD size, LPSTR buf)
{
    char path[MAX_PATH];
    int n = wsprintfA(path, "%s\\temp\\", g_root);
    CreateDirectoryA(path, NULL);
    if ((DWORD)n + 1 > size) return n + 1;
    lstrcpyA(buf, path);
    log_debug("GetTempPathA -> %s", path);
    return n;
}

static HANDLE (WINAPI *real_CreateFileA)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
static HANDLE WINAPI my_CreateFileA(LPCSTR name, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp,
                                    DWORD flags, HANDLE tmpl)
{
    HANDLE h = real_CreateFileA(name, access, share, sa, disp, flags, tmpl);
    log_trace("CreateFileA(%s, %lx, disp %lu) = %p%s", name, access, disp, h,
              h == INVALID_HANDLE_VALUE ? fmt(" error %lu", GetLastError()) : "");
    return h;
}

static HFILE (WINAPI *real_OpenFile)(LPCSTR, LPOFSTRUCT, UINT);
static HFILE WINAPI my_OpenFile(LPCSTR name, LPOFSTRUCT of, UINT style)
{
    HFILE h = real_OpenFile(name, of, style);
    log_trace("OpenFile(%s, %x) = %d", name, style, h);
    return h;
}

/* Ini files named without a folder (QuickTime's QTW.INI) would be read and written in the Windows folder (in fact
   in the user's VirtualStore): they go in DATA\ instead. */
static LPCSTR ini_path(LPCSTR file, char *buf)
{
    if (!file || strchr(file, '\\') || strchr(file, '/') || strchr(file, ':')) return file;
    wsprintfA(buf, "%s\\DATA\\%s", g_root, file);
    return buf;
}

static UINT (WINAPI *real_GetPrivateProfileIntA)(LPCSTR, LPCSTR, INT, LPCSTR);
static UINT WINAPI my_GetPrivateProfileIntA(LPCSTR sec, LPCSTR key, INT def, LPCSTR file)
{
    char buf[MAX_PATH];
    UINT r = real_GetPrivateProfileIntA(sec, key, def, ini_path(file, buf));
    log_trace("GetPrivateProfileIntA([%s] %s, %d, %s) = %u", sec, key, def, ini_path(file, buf), r);
    return r;
}

static DWORD (WINAPI *real_GetPrivateProfileStringA)(LPCSTR, LPCSTR, LPCSTR, LPSTR, DWORD, LPCSTR);
static DWORD WINAPI my_GetPrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR def, LPSTR out, DWORD size, LPCSTR file)
{
    char buf[MAX_PATH];
    return real_GetPrivateProfileStringA(sec, key, def, out, size, ini_path(file, buf));
}

static BOOL (WINAPI *real_WritePrivateProfileStringA)(LPCSTR, LPCSTR, LPCSTR, LPCSTR);
static BOOL WINAPI my_WritePrivateProfileStringA(LPCSTR sec, LPCSTR key, LPCSTR val, LPCSTR file)
{
    char buf[MAX_PATH];
    log_debug("WritePrivateProfileStringA([%s] %s = %s, %s)", sec ? sec : "NULL", key ? key : "NULL", val ? val : "NULL",
              ini_path(file, buf));
    return real_WritePrivateProfileStringA(sec, key, val, ini_path(file, buf));
}

static HMMIO (WINAPI *real_mmioOpenA)(LPSTR, LPMMIOINFO, DWORD);
static HMMIO WINAPI my_mmioOpenA(LPSTR name, LPMMIOINFO info, DWORD flags)
{
    HMMIO h = real_mmioOpenA(name, info, flags);
    log_trace("mmioOpenA(%s, %lx) = %p from %s", name ? name : "NULL", flags, h, caller_of(_ReturnAddress()));
    return h;
}

/* Modules loaded later from the game folder (QuickTime, Xtras) get our hooks too. */
static HMODULE (WINAPI *real_LoadLibraryA)(LPCSTR);
static HMODULE WINAPI my_LoadLibraryA(LPCSTR name)
{
    HMODULE before = GetModuleHandleA(name);
    HMODULE m = real_LoadLibraryA(name);
    log_debug("LoadLibraryA(%s) = %p from %s", name, m, caller_of(_ReturnAddress()));
    if (m && !before) {
        char path[MAX_PATH];
        GetModuleFileNameA(m, path, MAX_PATH);
        if (!_strnicmp(path, g_root, lstrlenA(g_root))) hooks_install(m, path + lstrlenA(g_root) + 1);
    }
    return m;
}

void hooks_install(HMODULE mod, const char *name)
{
    struct { const char *dll, *fn; void *repl, **orig; } hooks[] = {
        { "kernel32.dll", "GetDiskFreeSpaceA", my_GetDiskFreeSpaceA, (void **)&real_GetDiskFreeSpaceA },
        { "kernel32.dll", "GetTempPathA", my_GetTempPathA, (void **)&real_GetTempPathA },
        { "kernel32.dll", "CreateFileA", my_CreateFileA, (void **)&real_CreateFileA },
        { "kernel32.dll", "OpenFile", my_OpenFile, (void **)&real_OpenFile },
        { "kernel32.dll", "GetPrivateProfileIntA", my_GetPrivateProfileIntA, (void **)&real_GetPrivateProfileIntA },
        { "kernel32.dll", "GetPrivateProfileStringA", my_GetPrivateProfileStringA, (void **)&real_GetPrivateProfileStringA },
        { "kernel32.dll", "WritePrivateProfileStringA", my_WritePrivateProfileStringA, (void **)&real_WritePrivateProfileStringA },
        { "winmm.dll", "mmioOpenA", my_mmioOpenA, (void **)&real_mmioOpenA },
        { "kernel32.dll", "LoadLibraryA", my_LoadLibraryA, (void **)&real_LoadLibraryA },
    };
    int n = 0;
    for (int i = 0; i < ARRAYSIZE(hooks); i++)
        n += hook_iat(mod, hooks[i].dll, hooks[i].fn, hooks[i].repl, hooks[i].orig);
    n += audio_install(mod);
    n += present_install(mod);
    log_line("hooked %s: %d imports", name, n);
}
