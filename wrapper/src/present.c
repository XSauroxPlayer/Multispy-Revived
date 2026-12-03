/* High resolution: the Director projector believes the screen is 640x480 and draws its stage there; we show that
   picture scaled to the whole monitor (or a window: Alt+Enter), with Direct3D 11 or GDI.

   - Virtual screen: GetSystemMetrics, GetDeviceCaps (display DCs) and the work area answer 640x480 to every game
     module (the projector, QuickTime), so the projector lays out its windows at 0,0: the main window, its child
     and the "Stage" child (a WS_BORDER window at -1,-1 642x482, border off screen).
   - Those three windows are placed by us (the whole monitor, the stage border just outside it); the game sees the
     geometry it asked for: window/client rects, coordinate mapping, WM_SIZE/WM_MOVE, mouse messages, the cursor.
   - The stage's DCs (GetDC, GetDCEx, BeginPaint: Director keeps one from GetDC, QuickTime takes its own) are a
     640x480 32-bit DIB section in memory. A thread of ours shows it once per refresh when it changed.
   - DIR_COVER (a window Director puts over the stage while moving it) is created empty. */
#define COBJMACROS
#include "hooks.h"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <stdlib.h>
#include <intrin.h>
#include <mmsystem.h>

#define VW 640
#define VH 480

enum { FILTER_SHARP, FILTER_SMOOTH, FILTER_NEAREST };

static struct {
    BOOL windowed;
    int filter;
    BOOL integer_scale;
    BOOL capture_mouse;         /* in full screen the cursor stays inside the picture while the game is in front */
    BOOL gpu;
    BOOL idle_sleep;            /* rest 1 ms now and then while the game polls an empty message queue */
} cfg = { FALSE, FILTER_SHARP, FALSE, TRUE, TRUE, TRUE };

/* the game's windows: v = the rect the game gave it (virtual: parent client coordinates, screen for the main) */
enum { W_MAIN, W_CHILD, W_STAGE, W_COUNT };
typedef struct { HWND h; RECT v; int border; WNDPROC proc; } GameWnd;
static GameWnd g_wnd[W_COUNT];
#define MAIN_HWND g_wnd[W_MAIN].h
#define STAGE_HWND g_wnd[W_STAGE].h

static HDC g_memdc;                     /* the stage picture: what the game draws */
static DWORD *g_bits;                   /* its pixels, BGRX top-down VW x VH */
static DWORD *g_shown;                  /* the last picture shown */
static PAINTSTRUCT g_real_ps;           /* the stage's real BeginPaint, until its EndPaint */
static RECT g_dst;                      /* picture rect in the stage's client area (== the main client area) */
static CRITICAL_SECTION g_lock;         /* g_dst and the GPU objects between the game and the present thread */
static volatile LONG g_force;           /* show the picture even if it did not change (window moved, resized) */
static volatile LONG g_presents, g_pictures, g_peeks;
static volatile LONG g_draw_mem, g_draw_wnd, g_draw_other; /* blits by destination (statistics) */

#define REAL(ret, fn, args) static ret (WINAPI *real_##fn) args
REAL(HWND, CreateWindowExA, (DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID));
REAL(BOOL, SetWindowPos, (HWND, HWND, int, int, int, int, UINT));
REAL(BOOL, MoveWindow, (HWND, int, int, int, int, BOOL));
REAL(BOOL, GetClientRect, (HWND, RECT *));
REAL(BOOL, GetWindowRect, (HWND, RECT *));
REAL(BOOL, ClientToScreen, (HWND, POINT *));
REAL(BOOL, ScreenToClient, (HWND, POINT *));
REAL(int, MapWindowPoints, (HWND, HWND, POINT *, UINT));
REAL(HWND, WindowFromPoint, (POINT));
REAL(BOOL, GetCursorPos, (POINT *));
REAL(BOOL, SetCursorPos, (int, int));
REAL(DWORD, GetMessagePos, (void));
REAL(BOOL, ClipCursor, (const RECT *));
REAL(int, GetSystemMetrics, (int));
REAL(BOOL, SystemParametersInfoA, (UINT, UINT, void *, UINT));
REAL(BOOL, PeekMessageA, (MSG *, HWND, UINT, UINT, UINT));
REAL(BOOL, GetMessageA, (MSG *, HWND, UINT, UINT));
REAL(HDC, GetDC, (HWND));
REAL(HDC, GetDCEx, (HWND, HRGN, DWORD));
REAL(HDC, GetWindowDC, (HWND));
REAL(int, ReleaseDC, (HWND, HDC));
REAL(HDC, BeginPaint, (HWND, PAINTSTRUCT *));
REAL(BOOL, EndPaint, (HWND, const PAINTSTRUCT *));
REAL(int, GetUpdateRgn, (HWND, HRGN, BOOL));
REAL(BOOL, InvalidateRect, (HWND, const RECT *, BOOL));
REAL(BOOL, InvalidateRgn, (HWND, HRGN, BOOL));
REAL(BOOL, ValidateRect, (HWND, const RECT *));
REAL(BOOL, ValidateRgn, (HWND, HRGN));
REAL(int, GetDeviceCaps, (HDC, int));
REAL(LONG, ChangeDisplaySettingsA, (DEVMODEA *, DWORD));

/* ---- settings ---- */

void present_config(const char *ini)
{
    InitializeCriticalSection(&g_lock);
    char buf[32];
    GetPrivateProfileStringA("display", "mode", "fullscreen", buf, sizeof buf, ini);
    cfg.windowed = !lstrcmpiA(buf, "window") || !lstrcmpiA(buf, "windowed");
    GetPrivateProfileStringA("display", "filter", "sharp", buf, sizeof buf, ini);
    cfg.filter = !lstrcmpiA(buf, "smooth") ? FILTER_SMOOTH : !lstrcmpiA(buf, "nearest") ? FILTER_NEAREST : FILTER_SHARP;
    cfg.integer_scale = GetPrivateProfileIntA("display", "integer_scale", 0, ini) != 0;
    GetPrivateProfileStringA("display", "renderer", "gpu", buf, sizeof buf, ini);
    cfg.gpu = lstrcmpiA(buf, "gdi") != 0;
    cfg.capture_mouse = GetPrivateProfileIntA("mouse", "capture", 1, ini) != 0;
    cfg.idle_sleep = GetPrivateProfileIntA("performance", "idle_sleep", 1, ini) != 0;
    if (cfg.idle_sleep) timeBeginPeriod(1);
    log_line("display: %s, filter %s, integer scale %d, %s, mouse capture %d, idle sleep %d",
             cfg.windowed ? "window" : "full screen", cfg.filter == FILTER_SMOOTH ? "smooth" : cfg.filter == FILTER_NEAREST ? "nearest" : "sharp",
             cfg.integer_scale, cfg.gpu ? "Direct3D 11" : "GDI", cfg.capture_mouse, cfg.idle_sleep);
}

/* ---- virtual geometry ---- */

static int find(HWND h)
{
    if (!h) return -1;
    for (int i = 0; i < W_COUNT; i++)
        if (g_wnd[i].h == h) return i;
    return -1;
}

static BOOL is_screen(HWND h) { return !h || h == GetDesktopWindow(); }

/* the virtual screen position of a game window's client area */
static POINT client_origin(int i)
{
    POINT o = { g_wnd[i].v.left + g_wnd[i].border, g_wnd[i].v.top + g_wnd[i].border };
    if (i > W_MAIN) {
        POINT p = client_origin(i - 1); /* the stage's parent is the child, the child's the main window */
        o.x += p.x;
        o.y += p.y;
    }
    return o;
}

static SIZE client_size(int i)
{
    SIZE s = { g_wnd[i].v.right - g_wnd[i].v.left - 2 * g_wnd[i].border,
               g_wnd[i].v.bottom - g_wnd[i].v.top - 2 * g_wnd[i].border };
    return s;
}

static void fit_picture(int aw, int ah)
{
    int w, h, k = min(aw / VW, ah / VH);
    if (cfg.integer_scale && k >= 1) {
        w = VW * k;
        h = VH * k;
    } else if (aw * VH > ah * VW) {
        h = ah;
        w = ah * VW / VH;
    } else {
        w = aw;
        h = aw * VH / VW;
    }
    EnterCriticalSection(&g_lock);
    SetRect(&g_dst, (aw - w) / 2, (ah - h) / 2, (aw - w) / 2 + w, (ah - h) / 2 + h);
    LeaveCriticalSection(&g_lock);
    InterlockedExchange(&g_force, 1);
}

/* stage client point (real) -> virtual screen point */
static POINT real_client_to_virtual(POINT c)
{
    int dw = g_dst.right - g_dst.left, dh = g_dst.bottom - g_dst.top;
    POINT v = { 0, 0 };
    if (dw > 0 && dh > 0) {
        v.x = MulDiv(c.x - g_dst.left, VW, dw);
        v.y = MulDiv(c.y - g_dst.top, VH, dh);
    }
    v.x = max(0, min(VW - 1, v.x));
    v.y = max(0, min(VH - 1, v.y));
    POINT o = client_origin(W_STAGE);
    v.x += o.x;
    v.y += o.y;
    return v;
}

static POINT real_screen_to_virtual(POINT s)
{
    if (!STAGE_HWND) return s;
    real_ScreenToClient(STAGE_HWND, &s);
    return real_client_to_virtual(s);
}

/* virtual screen point -> real screen point (the middle of the virtual pixel) */
static POINT virtual_to_real_screen(POINT v)
{
    if (!STAGE_HWND) return v;
    POINT o = client_origin(W_STAGE);
    int dw = g_dst.right - g_dst.left, dh = g_dst.bottom - g_dst.top;
    POINT s = { g_dst.left + MulDiv(v.x - o.x, dw, VW) + dw / VW / 2, g_dst.top + MulDiv(v.y - o.y, dh, VH) + dh / VH / 2 };
    real_ClientToScreen(STAGE_HWND, &s);
    return s;
}

/* Puts the main window on the monitor (or in a window), the child and the stage over its whole client area. */
static void place_windows(void)
{
    HWND h = MAIN_HWND;
    if (!h) return;
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoA(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi);
    if (cfg.windowed) {
        RECT work = mi.rcWork;
        int k = max(1, min((work.right - work.left) * 9 / 10 / VW, (work.bottom - work.top) * 9 / 10 / VH));
        RECT r = { 0, 0, VW * k, VH * k };
        DWORD style = (GetWindowLongA(h, GWL_STYLE) & WS_VISIBLE) | WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
        SetWindowLongA(h, GWL_STYLE, style);
        AdjustWindowRect(&r, style, FALSE);
        int w = r.right - r.left, ht = r.bottom - r.top;
        real_SetWindowPos(h, HWND_NOTOPMOST, work.left + ((work.right - work.left) - w) / 2,
                          work.top + ((work.bottom - work.top) - ht) / 2, w, ht, SWP_FRAMECHANGED | SWP_NOACTIVATE);
    } else {
        RECT m = mi.rcMonitor;
        SetWindowLongA(h, GWL_STYLE, (GetWindowLongA(h, GWL_STYLE) & WS_VISIBLE) | WS_POPUP | WS_CLIPCHILDREN);
        real_SetWindowPos(h, NULL, m.left, m.top, m.right - m.left, m.bottom - m.top,
                          SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    RECT rc;
    real_GetClientRect(h, &rc);
    if (g_wnd[W_CHILD].h)
        real_SetWindowPos(g_wnd[W_CHILD].h, NULL, 0, 0, rc.right, rc.bottom, SWP_NOZORDER | SWP_NOACTIVATE);
    if (STAGE_HWND) {
        int b = g_wnd[W_STAGE].border;
        real_SetWindowPos(STAGE_HWND, NULL, -b, -b, rc.right + 2 * b, rc.bottom + 2 * b, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    fit_picture(rc.right, rc.bottom);
}

/* In full screen the cursor stays inside the picture while the game is in front. */
static void confine_cursor(void)
{
    static BOOL clipped;
    HWND h = MAIN_HWND;
    if (!h) return;
    if (!cfg.capture_mouse || cfg.windowed || GetForegroundWindow() != h || IsIconic(h) || !STAGE_HWND) {
        if (clipped) real_ClipCursor(NULL);
        clipped = FALSE;
        return;
    }
    POINT a = { g_dst.left, g_dst.top }, b = { g_dst.right, g_dst.bottom };
    real_ClientToScreen(STAGE_HWND, &a);
    real_ClientToScreen(STAGE_HWND, &b);
    RECT want = { a.x, a.y, b.x, b.y }, now;
    GetClipCursor(&now);
    if (!clipped || !EqualRect(&want, &now)) real_ClipCursor(&want);
    clipped = TRUE;
}

/* ---- Direct3D 11 ---- */

static const char shader_src[] =
    "cbuffer c : register(b0) { float2 tex_size; float2 scale; int filter; int3 pad; };\n"
    "Texture2D tex : register(t0);\n"
    "SamplerState smp_linear : register(s0);\n"
    "SamplerState smp_point : register(s1);\n"
    "struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "V vs(uint id : SV_VertexID) {\n"
    "    V o; float2 t = float2(id & 1, id >> 1);\n"
    "    o.pos = float4(t.x * 2 - 1, 1 - t.y * 2, 0, 1); o.uv = t; return o;\n"
    "}\n"
    /* sharp bilinear: each texel stays a flat square, only the border pixels between texels are blended */
    "float4 ps(V i) : SV_Target {\n"
    "    if (filter == 1) return float4(tex.Sample(smp_linear, i.uv).rgb, 1);\n"
    "    if (filter == 2) return float4(tex.Sample(smp_point, i.uv).rgb, 1);\n"
    "    float2 texel = i.uv * tex_size;\n"
    "    float2 d = frac(texel) - 0.5;\n"
    "    float2 range = 0.5 - 0.5 / scale;\n"
    "    float2 f = (d - clamp(d, -range, range)) * scale + 0.5;\n"
    "    return float4(tex.Sample(smp_linear, (floor(texel) + f) / tex_size).rgb, 1);\n"
    "}\n";

typedef struct { float tex_w, tex_h, scale_x, scale_y; int filter, pad[3]; } Consts;

static struct {
    BOOL failed;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGIFactory2 *factory;
    IDXGISwapChain1 *swap;
    HWND swap_hwnd;
    ID3D11RenderTargetView *rtv;
    int swap_w, swap_h;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11SamplerState *smp[2];
    ID3D11Buffer *cbuf;
    ID3D11Texture2D *tex;
    ID3D11ShaderResourceView *srv;
} gpu;

static ID3DBlob *compile(pD3DCompile fn, const char *entry, const char *profile)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = fn(shader_src, sizeof shader_src - 1, "present.hlsl", NULL, NULL, entry, profile,
                    D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) log_line("GPU: shader %s does not compile: %s", entry, err ? (char *)ID3D10Blob_GetBufferPointer(err) : "?");
    if (err) ID3D10Blob_Release(err);
    return SUCCEEDED(hr) ? code : NULL;
}

static BOOL gpu_setup(void)
{
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 }, got;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                                   ARRAYSIZE(levels), D3D11_SDK_VERSION, &gpu.dev, &got, &gpu.ctx);
    if (FAILED(hr)) {
        log_line("GPU: no Direct3D 11 device (0x%08lx)", (unsigned long)hr);
        return FALSE;
    }
    IDXGIDevice *dxdev = NULL;
    IDXGIAdapter *adapter = NULL;
    DXGI_ADAPTER_DESC ad = { 0 };
    if (SUCCEEDED(ID3D11Device_QueryInterface(gpu.dev, &IID_IDXGIDevice, (void **)&dxdev)) &&
        SUCCEEDED(IDXGIDevice_GetAdapter(dxdev, &adapter))) {
        IDXGIAdapter_GetDesc(adapter, &ad);
        IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&gpu.factory);
    }
    if (adapter) IDXGIAdapter_Release(adapter);
    if (dxdev) IDXGIDevice_Release(dxdev);
    if (!gpu.factory) return FALSE;

    HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
    pD3DCompile fn = m ? (pD3DCompile)(void *)GetProcAddress(m, "D3DCompile") : NULL;
    if (!fn) {
        log_line("GPU: d3dcompiler_47.dll not available");
        return FALSE;
    }
    ID3DBlob *vs = compile(fn, "vs", "vs_4_0"), *ps = compile(fn, "ps", "ps_4_0");
    BOOL ok = vs && ps &&
              SUCCEEDED(ID3D11Device_CreateVertexShader(gpu.dev, ID3D10Blob_GetBufferPointer(vs), ID3D10Blob_GetBufferSize(vs), NULL, &gpu.vs)) &&
              SUCCEEDED(ID3D11Device_CreatePixelShader(gpu.dev, ID3D10Blob_GetBufferPointer(ps), ID3D10Blob_GetBufferSize(ps), NULL, &gpu.ps));
    if (vs) ID3D10Blob_Release(vs);
    if (ps) ID3D10Blob_Release(ps);
    if (!ok) return FALSE;

    for (int i = 0; i < 2; i++) {
        D3D11_SAMPLER_DESC sd = { i ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP,
                                  D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D11_COMPARISON_NEVER, { 0 }, 0, D3D11_FLOAT32_MAX };
        if (FAILED(ID3D11Device_CreateSamplerState(gpu.dev, &sd, &gpu.smp[i]))) return FALSE;
    }
    D3D11_BUFFER_DESC bd = { sizeof(Consts), D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER };
    if (FAILED(ID3D11Device_CreateBuffer(gpu.dev, &bd, NULL, &gpu.cbuf))) return FALSE;
    D3D11_TEXTURE2D_DESC td = { VW, VH, 1, 1, DXGI_FORMAT_B8G8R8X8_UNORM, { 1, 0 }, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE };
    if (FAILED(ID3D11Device_CreateTexture2D(gpu.dev, &td, NULL, &gpu.tex)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(gpu.dev, (ID3D11Resource *)gpu.tex, NULL, &gpu.srv)))
        return FALSE;
    log_line("GPU: %ls, feature level %x", ad.Description, got);
    return TRUE;
}

static BOOL gpu_ready(void)
{
    if (gpu.dev && gpu.srv) return TRUE;
    if (gpu.failed || !cfg.gpu) return FALSE;
    if (!gpu_setup()) {
        log_line("GPU: setup failed: showing frames with GDI");
        gpu.failed = TRUE;
        return FALSE;
    }
    return TRUE;
}

static BOOL swap_ready(HWND hwnd, int w, int h)
{
    if (!gpu.swap) {
        DXGI_SWAP_CHAIN_DESC1 d = { w, h, DXGI_FORMAT_B8G8R8A8_UNORM, FALSE, { 1, 0 }, DXGI_USAGE_RENDER_TARGET_OUTPUT, 2,
                                    DXGI_SCALING_NONE, DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_ALPHA_MODE_IGNORE, 0 };
        HRESULT hr = IDXGIFactory2_CreateSwapChainForHwnd(gpu.factory, (IUnknown *)gpu.dev, hwnd, &d, NULL, NULL, &gpu.swap);
        if (FAILED(hr)) {
            log_line("GPU: no swap chain (0x%08lx): showing frames with GDI", (unsigned long)hr);
            gpu.failed = TRUE;
            return FALSE;
        }
        IDXGIFactory2_MakeWindowAssociation(gpu.factory, hwnd, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        gpu.swap_hwnd = hwnd;
    } else if (w != gpu.swap_w || h != gpu.swap_h) {
        if (gpu.rtv) ID3D11RenderTargetView_Release(gpu.rtv);
        gpu.rtv = NULL;
        ID3D11DeviceContext_OMSetRenderTargets(gpu.ctx, 0, NULL, NULL);
        IDXGISwapChain1_ResizeBuffers(gpu.swap, 0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    }
    gpu.swap_w = w;
    gpu.swap_h = h;
    if (!gpu.rtv) {
        ID3D11Texture2D *bb = NULL;
        IDXGISwapChain1_GetBuffer(gpu.swap, 0, &IID_ID3D11Texture2D, (void **)&bb);
        if (bb) {
            ID3D11Device_CreateRenderTargetView(gpu.dev, (ID3D11Resource *)bb, NULL, &gpu.rtv);
            ID3D11Texture2D_Release(bb);
        }
    }
    return gpu.rtv != NULL;
}

static BOOL gpu_show(HWND hwnd, const RECT *client, const RECT *dst)
{
    if (!gpu_ready() || !swap_ready(hwnd, client->right, client->bottom)) return FALSE;
    ID3D11DeviceContext_UpdateSubresource(gpu.ctx, (ID3D11Resource *)gpu.tex, 0, NULL, g_shown, VW * 4, 0);
    int dw = dst->right - dst->left, dh = dst->bottom - dst->top;
    Consts c = { (float)VW, (float)VH, (float)dw / VW, (float)dh / VH, cfg.filter };
    if (cfg.filter == FILTER_SHARP && (dw < VW || dh < VH)) c.filter = FILTER_SMOOTH; /* shrinking: average */
    ID3D11DeviceContext_UpdateSubresource(gpu.ctx, (ID3D11Resource *)gpu.cbuf, 0, NULL, &c, 0, 0);
    static const float black[4] = { 0, 0, 0, 1 };
    ID3D11DeviceContext_OMSetRenderTargets(gpu.ctx, 1, &gpu.rtv, NULL);
    ID3D11DeviceContext_ClearRenderTargetView(gpu.ctx, gpu.rtv, black);
    D3D11_VIEWPORT vp = { (float)dst->left, (float)dst->top, (float)dw, (float)dh, 0, 1 };
    ID3D11DeviceContext_RSSetViewports(gpu.ctx, 1, &vp);
    ID3D11DeviceContext_IASetPrimitiveTopology(gpu.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_IASetInputLayout(gpu.ctx, NULL);
    ID3D11DeviceContext_VSSetShader(gpu.ctx, gpu.vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(gpu.ctx, gpu.ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(gpu.ctx, 0, 1, &gpu.cbuf);
    ID3D11DeviceContext_PSSetSamplers(gpu.ctx, 0, 2, gpu.smp);
    ID3D11DeviceContext_PSSetShaderResources(gpu.ctx, 0, 1, &gpu.srv);
    ID3D11DeviceContext_Draw(gpu.ctx, 4, 0);
    HRESULT hr = IDXGISwapChain1_Present(gpu.swap, 1, 0); /* waits for the vsync: on our thread only */
    if (FAILED(hr)) log_once("GPU: Present failed (0x%08lx)", (unsigned long)hr);
    return TRUE;
}

static void gdi_show(HWND hwnd, const RECT *rc, const RECT *dst)
{
    BITMAPINFOHEADER bi = { sizeof bi, VW, -VH, 1, 32, BI_RGB };
    HDC dc = real_GetDC(hwnd);
    HBRUSH black = GetStockObject(BLACK_BRUSH);
    RECT bars[4] = {
        { 0, 0, rc->right, dst->top }, { 0, dst->bottom, rc->right, rc->bottom },
        { 0, dst->top, dst->left, dst->bottom }, { dst->right, dst->top, rc->right, dst->bottom },
    };
    for (int i = 0; i < 4; i++) if (!IsRectEmpty(&bars[i])) FillRect(dc, &bars[i], black);
    SetStretchBltMode(dc, cfg.filter == FILTER_SMOOTH ? HALFTONE : COLORONCOLOR);
    SetBrushOrgEx(dc, 0, 0, NULL);
    StretchDIBits(dc, dst->left, dst->top, dst->right - dst->left, dst->bottom - dst->top, 0, 0, VW, VH, g_shown,
                  (BITMAPINFO *)&bi, DIB_RGB_COLORS, SRCCOPY);
    real_ReleaseDC(hwnd, dc);
}

/* Tests: with MSW_SHOTS=n in the environment, every n seconds the shown picture is saved as shots\<ms>.bmp in the
   game folder, so tests see the game even when its window is covered. */
static void save_shot_if_due(void)
{
    static DWORD every, next;
    if (!every) {
        char v[16];
        every = GetEnvironmentVariableA("MSW_SHOTS", v, sizeof v) ? max(1, atoi(v)) * 1000 : MAXDWORD;
        next = GetTickCount() + every;
    }
    if (every == MAXDWORD || GetTickCount() < next) return;
    next = GetTickCount() + every;
    char path[MAX_PATH];
    wsprintfA(path, "%s\\shots", g_root);
    CreateDirectoryA(path, NULL);
    wsprintfA(path + lstrlenA(path), "\\%06lu.bmp", log_ms());
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    BITMAPINFOHEADER ih = { sizeof ih, VW, -VH, 1, 32, BI_RGB };
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof ih + VW * VH * 4, 0, 0, sizeof fh + sizeof ih };
    DWORD n;
    WriteFile(f, &fh, sizeof fh, &n, NULL);
    WriteFile(f, &ih, sizeof ih, &n, NULL);
    WriteFile(f, g_shown, VW * VH * 4, &n, NULL);
    CloseHandle(f);
}

/* Once per refresh: when the stage picture changed (or the window did), show it. */
static DWORD WINAPI present_thread(void *arg)
{
    DWORD stats = GetTickCount();
    for (;;) {
        HWND hwnd = STAGE_HWND;
        BOOL changed = memcmp(g_shown, g_bits, VW * VH * 4) != 0;
        if (changed) {
            memcpy(g_shown, g_bits, VW * VH * 4);
            g_pictures++;
        }
        BOOL shown = FALSE;
        if ((changed || InterlockedExchange(&g_force, 0)) && hwnd && IsWindowVisible(hwnd) && !IsIconic(MAIN_HWND)) {
            RECT rc, dst;
            real_GetClientRect(hwnd, &rc);
            EnterCriticalSection(&g_lock);
            dst = g_dst;
            LeaveCriticalSection(&g_lock);
            if (rc.right > 0 && rc.bottom > 0) {
                if (!gpu_show(hwnd, &rc, &dst)) gdi_show(hwnd, &rc, &dst);
                shown = TRUE;
                g_presents++;
                save_shot_if_due();
            }
        }
        if (!shown && FAILED(DwmFlush())) Sleep(5); /* wait for the next refresh */
        if (g_log_level >= 2 && GetTickCount() - stats >= 2000) {
            log_debug("2 s: %ld frames shown, %ld different pictures, game: %ld PeekMessage, blits %ld stage %ld window %ld other",
                      InterlockedExchange(&g_presents, 0), InterlockedExchange(&g_pictures, 0), InterlockedExchange(&g_peeks, 0),
                      InterlockedExchange(&g_draw_mem, 0), InterlockedExchange(&g_draw_wnd, 0), InterlockedExchange(&g_draw_other, 0));
            stats = GetTickCount();
        }
    }
}

/* ---- the game windows ---- */

static BOOL is_alt_enter(UINT msg, WPARAM wp, LPARAM lp)
{
    return msg == WM_SYSKEYDOWN && wp == VK_RETURN && (lp & (1 << 29)) && !(lp & (1 << 30));
}

static void toggle_window(void) /* Alt+Enter: full screen <-> window */
{
    cfg.windowed = !cfg.windowed;
    log_line("Alt+Enter: %s", cfg.windowed ? "window" : "full screen");
    place_windows();
}

static LRESULT CALLBACK game_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    int i = find(h);
    if (i < 0) return DefWindowProcA(h, msg, wp, lp);
    WNDPROC proc = g_wnd[i].proc;
    switch (msg) {
    case WM_SYSKEYDOWN:
        if (is_alt_enter(msg, wp, lp)) {
            toggle_window();
            return 0;
        }
        break;
    case WM_SYSCHAR:
        if (wp == VK_RETURN) return 0;
        break;
    case WM_SIZE: { /* the size the game gave the window */
        if (i == W_MAIN && wp != SIZE_MINIMIZED) {
            RECT rc;
            real_GetClientRect(h, &rc);
            fit_picture(rc.right, rc.bottom);
        }
        SIZE s = client_size(i);
        lp = MAKELPARAM(s.cx, s.cy);
        break;
    }
    case WM_MOVE: {
        POINT o = client_origin(i);
        if (i > W_MAIN) {
            POINT p = client_origin(i - 1);
            o.x -= p.x;
            o.y -= p.y;
        }
        lp = MAKELPARAM(o.x, o.y);
        break;
    }
    case WM_WINDOWPOSCHANGED: {
        WINDOWPOS wpos = *(WINDOWPOS *)lp;
        wpos.x = g_wnd[i].v.left;
        wpos.y = g_wnd[i].v.top;
        wpos.cx = g_wnd[i].v.right - g_wnd[i].v.left;
        wpos.cy = g_wnd[i].v.bottom - g_wnd[i].v.top;
        if (i == W_STAGE) InterlockedExchange(&g_force, 1);
        return CallWindowProcA(proc, h, msg, wp, (LPARAM)&wpos);
    }
    case WM_WINDOWPOSCHANGING:
    case WM_GETMINMAXINFO: /* the game would keep its windows inside its 640x480 screen: we place them */
        return DefWindowProcA(h, msg, wp, lp);
    case WM_ERASEBKGND:
        if (i == W_STAGE) return 1;
        break;
    }
    return CallWindowProcA(proc, h, msg, wp, lp);
}

static void make_memdc(void)
{
    BITMAPINFOHEADER bi = { sizeof bi, VW, -VH, 1, 32, BI_RGB };
    g_memdc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(g_memdc, (BITMAPINFO *)&bi, DIB_RGB_COLORS, (void **)&g_bits, NULL, 0);
    SelectObject(g_memdc, bmp);
    g_shown = calloc(VW * VH, 4);
    CloseHandle(CreateThread(NULL, 0, present_thread, NULL, 0, NULL));
}

static void adopt(int i, HWND h, int x, int y, int w, int hgt, DWORD style)
{
    g_wnd[i].h = h;
    SetRect(&g_wnd[i].v, x, y, x + w, y + hgt);
    g_wnd[i].border = (style & WS_BORDER) ? 1 : 0;
    g_wnd[i].proc = (WNDPROC)SetWindowLongPtrA(h, GWLP_WNDPROC, (LONG_PTR)game_proc);
    if (i == W_STAGE) make_memdc();
    place_windows();
}

static HWND WINAPI my_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR title, DWORD style, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE inst, LPVOID param)
{
    BOOL named = (ULONG_PTR)cls >= 0x10000;
    if (named && !lstrcmpA(cls, "DIR_COVER")) w = h = 0; /* hides the stage while Director moves it: not needed */
    HWND r = real_CreateWindowExA(ex, cls, title, style, x, y, w, h, parent, menu, inst, param);
    log_debug("CreateWindowExA(%s, '%s', style %08lx, %d,%d %dx%d, parent %p) = %p from %s",
              named ? cls : fmt("#%u", (unsigned)(ULONG_PTR)cls), title ? title : "", style, x, y, w, h, parent, r,
              caller_of(_ReturnAddress()));
    if (!r || !named) return r;
    if (!lstrcmpA(cls, "ASIMainWndClass") && !parent && !MAIN_HWND) adopt(W_MAIN, r, x, y, w, h, style);
    else if (!lstrcmpA(cls, "ASIMainWndClass") && parent && parent == MAIN_HWND && !g_wnd[W_CHILD].h) adopt(W_CHILD, r, x, y, w, h, style);
    else if (!lstrcmpA(cls, "ASISubWndClass") && title && !lstrcmpA(title, "Stage") && parent == g_wnd[W_CHILD].h && !STAGE_HWND)
        adopt(W_STAGE, r, x, y, w, h, style);
    return r;
}

static BOOL WINAPI my_SetWindowPos(HWND h, HWND after, int x, int y, int cx, int cy, UINT flags)
{
    int i = find(h);
    if (i < 0) return real_SetWindowPos(h, after, x, y, cx, cy, flags);
    RECT *v = &g_wnd[i].v;
    if (!(flags & SWP_NOMOVE)) OffsetRect(v, x - v->left, y - v->top);
    if (!(flags & SWP_NOSIZE)) {
        v->right = v->left + cx;
        v->bottom = v->top + cy;
    }
    log_debug("game SetWindowPos(%d, %d,%d %dx%d, flags %x) -> virtual %s", i, x, y, cx, cy, flags, fmt_rect(v));
    return real_SetWindowPos(h, after, 0, 0, 0, 0, flags | SWP_NOMOVE | SWP_NOSIZE);
}

static BOOL WINAPI my_MoveWindow(HWND h, int x, int y, int cx, int cy, BOOL repaint)
{
    int i = find(h);
    if (i < 0) return real_MoveWindow(h, x, y, cx, cy, repaint);
    SetRect(&g_wnd[i].v, x, y, x + cx, y + cy);
    log_debug("game MoveWindow(%d, %d,%d %dx%d)", i, x, y, cx, cy);
    if (repaint) real_InvalidateRect(h, NULL, FALSE);
    return TRUE;
}

static BOOL WINAPI my_GetClientRect(HWND h, RECT *r)
{
    int i = find(h);
    if (i < 0) return real_GetClientRect(h, r);
    SIZE s = client_size(i);
    SetRect(r, 0, 0, s.cx, s.cy);
    return TRUE;
}

static BOOL WINAPI my_GetWindowRect(HWND h, RECT *r)
{
    int i = find(h);
    if (i < 0) return real_GetWindowRect(h, r);
    POINT o = client_origin(i);
    int b = g_wnd[i].border;
    SetRect(r, o.x - b, o.y - b, o.x - b + g_wnd[i].v.right - g_wnd[i].v.left, o.y - b + g_wnd[i].v.bottom - g_wnd[i].v.top);
    return TRUE;
}

static BOOL WINAPI my_ClientToScreen(HWND h, POINT *p)
{
    int i = find(h);
    if (i < 0) return real_ClientToScreen(h, p);
    POINT o = client_origin(i);
    p->x += o.x;
    p->y += o.y;
    return TRUE;
}

static BOOL WINAPI my_ScreenToClient(HWND h, POINT *p)
{
    int i = find(h);
    if (i < 0) return real_ScreenToClient(h, p);
    POINT o = client_origin(i);
    p->x -= o.x;
    p->y -= o.y;
    return TRUE;
}

static int WINAPI my_MapWindowPoints(HWND from, HWND to, POINT *p, UINT n)
{
    int a = find(from), b = find(to);
    if ((a < 0 && !is_screen(from)) || (b < 0 && !is_screen(to)) || (a < 0 && b < 0))
        return real_MapWindowPoints(from, to, p, n);
    POINT oa = { 0, 0 }, ob = { 0, 0 };
    if (a >= 0) oa = client_origin(a);
    if (b >= 0) ob = client_origin(b);
    int dx = oa.x - ob.x, dy = oa.y - ob.y;
    for (UINT k = 0; k < n; k++) {
        p[k].x += dx;
        p[k].y += dy;
    }
    return MAKELONG(dx, dy);
}

static HWND WINAPI my_WindowFromPoint(POINT p)
{
    return real_WindowFromPoint(STAGE_HWND ? virtual_to_real_screen(p) : p);
}

static BOOL WINAPI my_GetCursorPos(POINT *p)
{
    BOOL r = real_GetCursorPos(p);
    if (r) *p = real_screen_to_virtual(*p);
    return r;
}

static BOOL WINAPI my_SetCursorPos(int x, int y)
{
    POINT s = virtual_to_real_screen((POINT){ x, y });
    return real_SetCursorPos(s.x, s.y);
}

static DWORD WINAPI my_GetMessagePos(void)
{
    DWORD m = real_GetMessagePos();
    POINT v = real_screen_to_virtual((POINT){ (short)LOWORD(m), (short)HIWORD(m) });
    return MAKELONG(v.x, v.y);
}

static BOOL WINAPI my_ClipCursor(const RECT *r)
{
    if (!r || !STAGE_HWND) return cfg.capture_mouse || !r ? real_ClipCursor(r) : TRUE;
    POINT a = virtual_to_real_screen((POINT){ r->left, r->top }), b = virtual_to_real_screen((POINT){ r->right, r->bottom });
    RECT out = { a.x, a.y, b.x, b.y };
    return real_ClipCursor(&out);
}

static int WINAPI my_GetSystemMetrics(int i)
{
    switch (i) {
    case SM_CXSCREEN: case SM_CXFULLSCREEN: case SM_CXVIRTUALSCREEN: case SM_CXMAXIMIZED: return VW;
    case SM_CYSCREEN: case SM_CYFULLSCREEN: case SM_CYVIRTUALSCREEN: case SM_CYMAXIMIZED: return VH;
    case SM_XVIRTUALSCREEN: case SM_YVIRTUALSCREEN: return 0;
    }
    return real_GetSystemMetrics(i);
}

static BOOL WINAPI my_SystemParametersInfoA(UINT action, UINT ui, void *pv, UINT ini)
{
    if (action == SPI_GETWORKAREA && pv) {
        SetRect(pv, 0, 0, VW, VH);
        return TRUE;
    }
    return real_SystemParametersInfoA(action, ui, pv, ini);
}

static int WINAPI my_GetDeviceCaps(HDC dc, int i)
{
    if ((i == HORZRES || i == VERTRES || i == DESKTOPHORZRES || i == DESKTOPVERTRES) &&
        real_GetDeviceCaps(dc, TECHNOLOGY) == DT_RASDISPLAY)
        return i == HORZRES || i == DESKTOPHORZRES ? VW : VH;
    return real_GetDeviceCaps(dc, i);
}

static LONG WINAPI my_ChangeDisplaySettingsA(DEVMODEA *dm, DWORD flags)
{
    log_line("game ChangeDisplaySettingsA(%s, %lx): ignored",
             dm ? fmt("%lux%lu %lu bit", dm->dmPelsWidth, dm->dmPelsHeight, dm->dmBitsPerPel) : "NULL", flags);
    return DISP_CHANGE_SUCCESSFUL;
}

/* A message the game takes from its queue: mouse coordinates in virtual client coordinates. Alt+Enter is handled
   here too (the game may read keys without dispatching them): it becomes WM_NULL. */
static void fix_message(MSG *m, BOOL removed)
{
    if (!STAGE_HWND) return;
    int i = find(m->hwnd);
    if (i >= 0 && (is_alt_enter(m->message, m->wParam, m->lParam) || (m->message == WM_SYSCHAR && m->wParam == VK_RETURN))) {
        if (removed && m->message == WM_SYSKEYDOWN) toggle_window();
        m->message = WM_NULL;
        return;
    }
    if (i >= 0 && m->message >= WM_MOUSEFIRST && m->message <= WM_MOUSELAST && m->message != WM_MOUSEWHEEL) {
        POINT c = { (short)LOWORD(m->lParam), (short)HIWORD(m->lParam) };
        real_ClientToScreen(m->hwnd, &c);
        POINT v = real_screen_to_virtual(c), o = client_origin(i);
        m->lParam = MAKELPARAM(v.x - o.x, v.y - o.y);
    }
    m->pt = real_screen_to_virtual(m->pt);
}

static BOOL WINAPI my_PeekMessageA(MSG *m, HWND h, UINT mn, UINT mx, UINT rm)
{
    BOOL r = real_PeekMessageA(m, h, mn, mx, rm);
    InterlockedIncrement(&g_peeks);
    /* Director waits by polling its queue without pause (about 500 000 calls per second: a whole CPU core). After
       64 empty polls in a row it sleeps 1 ms (timeBeginPeriod(1)): still dozens of polls per millisecond. */
    static int empty;
    if (cfg.idle_sleep && !r && ++empty >= 64) {
        empty = 0;
        Sleep(1);
    } else if (r) {
        empty = 0;
    }

    static DWORD last; /* the game polls its queue hundreds of thousands of times per second */
    DWORD now = GetTickCount();
    if (now - last >= 100) {
        last = now;
        confine_cursor();
    }
    if (r) fix_message(m, (rm & PM_REMOVE) != 0);
    return r;
}

static BOOL WINAPI my_GetMessageA(MSG *m, HWND h, UINT mn, UINT mx)
{
    BOOL r = real_GetMessageA(m, h, mn, mx);
    if (r > 0) fix_message(m, TRUE);
    return r;
}

/* ---- the stage's DCs ---- */

static HDC WINAPI my_GetDC(HWND h) { return h && h == STAGE_HWND ? g_memdc : real_GetDC(h); }
static HDC WINAPI my_GetDCEx(HWND h, HRGN rgn, DWORD flags) { return h && h == STAGE_HWND ? g_memdc : real_GetDCEx(h, rgn, flags); }
static HDC WINAPI my_GetWindowDC(HWND h) { return h && h == STAGE_HWND ? g_memdc : real_GetWindowDC(h); }
static int WINAPI my_ReleaseDC(HWND h, HDC dc) { return dc && dc == g_memdc ? 1 : real_ReleaseDC(h, dc); }

static HDC WINAPI my_BeginPaint(HWND h, PAINTSTRUCT *ps)
{
    if (!h || h != STAGE_HWND) return real_BeginPaint(h, ps);
    real_BeginPaint(h, &g_real_ps);
    *ps = g_real_ps;
    ps->hdc = g_memdc;
    SetRect(&ps->rcPaint, 0, 0, VW, VH); /* nothing outside the game draws into the picture: repaint it all */
    return g_memdc;
}

static BOOL WINAPI my_EndPaint(HWND h, const PAINTSTRUCT *ps)
{
    if (!h || h != STAGE_HWND) return real_EndPaint(h, ps);
    return real_EndPaint(h, &g_real_ps);
}

static int WINAPI my_GetUpdateRgn(HWND h, HRGN rgn, BOOL erase)
{
    int r = real_GetUpdateRgn(h, rgn, erase);
    if (h && h == STAGE_HWND && r != NULLREGION && r != ERROR) {
        SetRectRgn(rgn, 0, 0, VW, VH);
        r = SIMPLEREGION;
    }
    return r;
}

static BOOL WINAPI my_InvalidateRect(HWND h, const RECT *r, BOOL erase)
{
    return real_InvalidateRect(h, h && h == STAGE_HWND ? NULL : r, erase);
}

static BOOL WINAPI my_InvalidateRgn(HWND h, HRGN rgn, BOOL erase)
{
    return real_InvalidateRgn(h, h && h == STAGE_HWND ? NULL : rgn, erase);
}

/* validating part of the stage: keep the whole of it pending (the next WM_PAINT repaints everything anyway) */
static BOOL WINAPI my_ValidateRect(HWND h, const RECT *r) { return h && h == STAGE_HWND && r ? TRUE : real_ValidateRect(h, r); }
static BOOL WINAPI my_ValidateRgn(HWND h, HRGN rgn) { return h && h == STAGE_HWND && rgn ? TRUE : real_ValidateRgn(h, rgn); }

/* ---- exploration: where the game draws (level 2 statistics) ---- */

static void count_draw(HDC dc, void *ret)
{
    if (g_log_level < 2) return;
    if (dc == g_memdc) InterlockedIncrement(&g_draw_mem);
    else if (WindowFromDC(dc)) {
        InterlockedIncrement(&g_draw_wnd);
        char cls[64] = "";
        GetClassNameA(WindowFromDC(dc), cls, sizeof cls);
        log_once("draw on window DC of %p %s from %s", WindowFromDC(dc), cls, caller_of(ret));
    } else InterlockedIncrement(&g_draw_other);
}
REAL(BOOL, BitBlt, (HDC, int, int, int, int, HDC, int, int, DWORD));
REAL(BOOL, StretchBlt, (HDC, int, int, int, int, HDC, int, int, int, int, DWORD));
REAL(int, SetDIBitsToDevice, (HDC, int, int, DWORD, DWORD, int, int, UINT, UINT, const void *, const BITMAPINFO *, UINT));
REAL(int, StretchDIBits, (HDC, int, int, int, int, int, int, int, int, const void *, const BITMAPINFO *, UINT, DWORD));
static BOOL WINAPI my_BitBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, DWORD rop)
{ count_draw(d, _ReturnAddress()); return real_BitBlt(d, x, y, w, h, s, sx, sy, rop); }
static BOOL WINAPI my_StretchBlt(HDC d, int x, int y, int w, int h, HDC s, int sx, int sy, int sw, int sh, DWORD rop)
{ count_draw(d, _ReturnAddress()); return real_StretchBlt(d, x, y, w, h, s, sx, sy, sw, sh, rop); }
static int WINAPI my_SetDIBitsToDevice(HDC d, int x, int y, DWORD w, DWORD h, int sx, int sy, UINT a, UINT n, const void *b, const BITMAPINFO *bi, UINT u)
{ count_draw(d, _ReturnAddress()); return real_SetDIBitsToDevice(d, x, y, w, h, sx, sy, a, n, b, bi, u); }
static int WINAPI my_StretchDIBits(HDC d, int x, int y, int w, int h, int sx, int sy, int sw, int sh, const void *b, const BITMAPINFO *bi, UINT u, DWORD rop)
{ count_draw(d, _ReturnAddress()); return real_StretchDIBits(d, x, y, w, h, sx, sy, sw, sh, b, bi, u, rop); }

/* ---- install ---- */

int present_install(HMODULE mod)
{
    static BOOL init;
    if (!init) { /* the functions we call ourselves, whatever the modules import */
        init = TRUE;
        HMODULE u = GetModuleHandleA("user32.dll"), g = GetModuleHandleA("gdi32.dll");
#define R(m, fn) real_##fn = (void *)GetProcAddress(m, #fn)
        R(u, CreateWindowExA); R(u, SetWindowPos); R(u, MoveWindow); R(u, GetClientRect); R(u, GetWindowRect);
        R(u, ClientToScreen); R(u, ScreenToClient); R(u, MapWindowPoints); R(u, WindowFromPoint); R(u, GetCursorPos);
        R(u, SetCursorPos); R(u, GetMessagePos); R(u, ClipCursor); R(u, GetSystemMetrics); R(u, SystemParametersInfoA);
        R(u, PeekMessageA); R(u, GetMessageA); R(u, GetDC); R(u, GetDCEx); R(u, GetWindowDC); R(u, ReleaseDC);
        R(u, BeginPaint); R(u, EndPaint); R(u, GetUpdateRgn); R(u, InvalidateRect); R(u, InvalidateRgn);
        R(u, ValidateRect); R(u, ValidateRgn); R(u, ChangeDisplaySettingsA); R(g, GetDeviceCaps);
        R(g, BitBlt); R(g, StretchBlt); R(g, SetDIBitsToDevice); R(g, StretchDIBits);
#undef R
    }
    int n = 0;
#define U(fn) n += hook_iat(mod, "user32.dll", #fn, my_##fn, (void **)&real_##fn)
    U(CreateWindowExA); U(SetWindowPos); U(MoveWindow); U(GetClientRect); U(GetWindowRect); U(ClientToScreen);
    U(ScreenToClient); U(MapWindowPoints); U(WindowFromPoint); U(GetCursorPos); U(SetCursorPos); U(GetMessagePos);
    U(ClipCursor); U(GetSystemMetrics); U(SystemParametersInfoA); U(PeekMessageA); U(GetMessageA); U(GetDC);
    U(GetDCEx); U(GetWindowDC); U(ReleaseDC); U(BeginPaint); U(EndPaint); U(GetUpdateRgn); U(InvalidateRect);
    U(InvalidateRgn); U(ValidateRect); U(ValidateRgn); U(ChangeDisplaySettingsA);
    n += hook_iat(mod, "gdi32.dll", "GetDeviceCaps", my_GetDeviceCaps, (void **)&real_GetDeviceCaps);
#define G(fn) n += hook_iat(mod, "gdi32.dll", #fn, my_##fn, (void **)&real_##fn)
    G(BitBlt); G(StretchBlt); G(SetDIBitsToDevice); G(StretchDIBits);
#undef G
#undef U
    return n;
}
