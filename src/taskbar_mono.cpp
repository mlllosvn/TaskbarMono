#define _WIN32_WINNT 0x0A00
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#include <windows.h>
#include <objbase.h>
#include <uiautomation.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <gdiplus.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static const GUID CLSID_CUIAutomation_ = {0xff48dba4,0x60ef,0x4201,{0xaa,0x87,0x54,0x10,0x3e,0xef,0x59,0x4e}};
static const GUID IID_IUIAutomation_  = {0x30cbe57d,0xd9d0,0x452a,{0xab,0x13,0x7a,0xc5,0xac,0x48,0x25,0xee}};

static const UINT  WM_TRAY   = WM_APP + 1;
static const UINT  TRAY_ID   = 1;
static const int   HOTKEY_ID = 1;

static const UINT  IDM_ENABLE     = 100;
static const UINT  IDM_SCOPE_APPS = 101;
static const UINT  IDM_SCOPE_ALL  = 102;
static const UINT  IDM_EXIT       = 103;

static IUIAutomation* g_uia        = nullptr;
static HWND           g_msgWnd     = nullptr;
static HICON          g_icon       = nullptr;
static NOTIFYICONDATAW g_nid       = {};
static ULONG_PTR      g_gdiplus    = 0;

static bool g_enabled   = true;
static bool g_wholeBar  = false;
static bool g_quitting  = false;

static void Fatal(const wchar_t* msg) {
    MessageBoxW(nullptr, msg, L"TaskbarMono", MB_ICONERROR | MB_OK);
    ExitProcess(1);
}

static bool QueryAppBand(HWND taskbar, RECT* band) {
    if (!g_uia) return false;

    IUIAutomationElement* root = nullptr;
    if (FAILED(g_uia->ElementFromHandle(taskbar, &root)) || !root) return false;

    VARIANT v; VariantInit(&v); v.vt = VT_I4; v.lVal = UIA_ButtonControlTypeId;
    IUIAutomationCondition* cond = nullptr;
    g_uia->CreatePropertyCondition(UIA_ControlTypePropertyId, v, &cond);

    std::vector<RECT> rects;
    IUIAutomationElementArray* arr = nullptr;
    if (cond && SUCCEEDED(root->FindAll(TreeScope_Descendants, cond, &arr)) && arr) {
        int n = 0; arr->get_Length(&n);
        for (int i = 0; i < n; ++i) {
            IUIAutomationElement* e = nullptr;
            if (SUCCEEDED(arr->GetElement(i, &e)) && e) {
                RECT rc{};
                if (SUCCEEDED(e->get_CurrentBoundingRectangle(&rc)) && rc.right > rc.left)
                    rects.push_back(rc);
                e->Release();
            }
        }
        arr->Release();
    }
    if (cond) cond->Release();
    root->Release();

    if (rects.size() < 2) return false;
    std::sort(rects.begin(), rects.end(),
              [](const RECT& a, const RECT& b) { return a.left < b.left; });

    const int GAP = 14;
    int prevRight = rects[0].right;
    int lastClusterLeft = rects[0].left;

    for (size_t i = 1; i < rects.size(); ++i) {
        if (rects[i].left - prevRight > GAP)
            lastClusterLeft = rects[i].left;
        prevRight = std::max(prevRight, (int)rects[i].right);
    }

    band->left   = rects.front().right;
    band->right  = lastClusterLeft;
    band->top    = rects.front().top;
    band->bottom = rects.front().bottom;
    return band->right > band->left;
}

struct Overlay {
    HWND   taskbar  = nullptr;
    HWND   surface  = nullptr;
    HDC    memDC    = nullptr;
    HBITMAP dib     = nullptr;
    void*  bits     = nullptr;
    int    w = 0, h = 0;
    bool   visible  = false;
    ULONGLONG lastBandQuery = 0;
    int    bandX0 = 0, bandX1 = 0;
    bool   bandDirty = true;
    std::vector<BYTE> prevRaw;

    bool EnsureSurface(int nw, int nh) {
        if (memDC && w == nw && h == nh) return true;
        if (dib) { DeleteObject(dib); dib = nullptr; bits = nullptr; }
        if (memDC) { DeleteDC(memDC); memDC = nullptr; }

        HDC screen = GetDC(nullptr);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth       = nw;
        bi.bmiHeader.biHeight      = -nh;
        bi.bmiHeader.biPlanes      = 1;
        bi.bmiHeader.biBitCount    = 32;
        bi.bmiHeader.biCompression = BI_RGB;

        dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        memDC = CreateCompatibleDC(screen);
        ReleaseDC(nullptr, screen);
        if (!dib || !memDC) { Fatal(L"CreateDIBSection failed"); }
        SelectObject(memDC, dib);
        w = nw; h = nh;
        return true;
    }

    void Hide() {
        if (visible && surface) { ShowWindow(surface, SW_HIDE); visible = false; }
    }

    void Render(const RECT& r) {
        int nw = r.right - r.left, nh = r.bottom - r.top;
        if (nw <= 0 || nh <= 0) { Hide(); return; }
        EnsureSurface(nw, nh);

        if (!PrintWindow(taskbar, memDC, 2)) return;

        ULONGLONG now = GetTickCount64();
        if (now - lastBandQuery > 1000 || bandX1 <= bandX0) {
            lastBandQuery = now;
            RECT band{};
            int x0, x1;
            if (g_wholeBar || !QueryAppBand(taskbar, &band)) {
                x0 = 0; x1 = nw;
            } else {
                x0 = std::max(0,  (int)(band.left  - r.left));
                x1 = std::min(nw, (int)(band.right - r.left));
                if (x1 <= x0) { x0 = 0; x1 = nw; }
            }
            if (x0 != bandX0 || x1 != bandX1) { bandX0 = x0; bandX1 = x1; bandDirty = true; }
        }

        size_t bytes = (size_t)nw * nh * 4;
        bool changed;
        if (prevRaw.size() != bytes) {
            prevRaw.assign((BYTE*)bits, (BYTE*)bits + bytes);
            changed = true;
        } else {
            changed = memcmp(prevRaw.data(), bits, bytes) != 0;
            if (changed) memcpy(prevRaw.data(), bits, bytes);
        }
        if (!changed && !bandDirty && visible) return;
        bandDirty = false;

        BYTE* p = (BYTE*)bits;
        for (int y = 0; y < nh; ++y) {
            BYTE* row = p + (size_t)y * nw * 4;
            for (int x = 0; x < nw; ++x, row += 4) {
                if (x >= bandX0 && x < bandX1) {
                    BYTE b = row[0], g = row[1], rd = row[2];
                    BYTE l = (BYTE)((rd * 77 + g * 150 + b * 29) >> 8);
                    row[0] = row[1] = row[2] = l;
                    row[3] = 255;
                } else {
                    row[0] = row[1] = row[2] = row[3] = 0;
                }
            }
        }

        POINT     ptDst{r.left, r.top};
        SIZE      size{nw, nh};
        POINT     ptSrc{0, 0};
        BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        HDC screen = GetDC(nullptr);
        BOOL ok = UpdateLayeredWindow(surface, screen, &ptDst, &size, memDC, &ptSrc,
                                      0, &bf, ULW_ALPHA);
        ReleaseDC(nullptr, screen);

        if (ok && !visible) { ShowWindow(surface, SW_SHOWNOACTIVATE); visible = true; }
    }
};

static std::vector<Overlay> g_overlays;

static LRESULT CALLBACK SurfaceProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_ERASEBKGND: return 1;
        case WM_NCHITTEST:  return HTTRANSPARENT;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    }
    return DefWindowProcW(h, m, w, l);
}

static bool CreateOverlayWindow(Overlay& ov) {
    ov.surface = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
        L"TaskbarMonoSurface", L"", WS_POPUP,
        0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    return ov.surface != nullptr;
}

static bool IsAboveInZ(HWND a, HWND b) {
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (h == a) return true;
        if (h == b) return false;
    }
    return false;
}

static void KeepAbove(Overlay& o) {
    if (!o.surface || !o.taskbar) return;
    if (!IsAboveInZ(o.surface, o.taskbar))
        SetWindowPos(o.surface, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static BOOL CALLBACK EnumTrayProc(HWND h, LPARAM lp) {
    wchar_t cls[64] = {0};
    GetClassNameW(h, cls, 63);
    if (_wcsicmp(cls, L"Shell_TrayWnd") == 0 || _wcsicmp(cls, L"Shell_SecondaryTrayWnd") == 0)
        ((std::vector<HWND>*)lp)->push_back(h);
    return TRUE;
}

static void SyncOverlays() {
    std::vector<HWND> bars;
    EnumWindows(EnumTrayProc, (LPARAM)&bars);
    for (size_t i = 0; i < bars.size(); ++i) {
        bool known = false;
        for (auto& o : g_overlays) if (o.taskbar == bars[i]) { known = true; break; }
        if (known) continue;
        Overlay ov;
        ov.taskbar = bars[i];
        if (CreateOverlayWindow(ov)) g_overlays.push_back(ov);
    }
    for (auto it = g_overlays.begin(); it != g_overlays.end();) {
        bool alive = false;
        for (size_t i = 0; i < bars.size(); ++i) if (bars[i] == it->taskbar) { alive = true; break; }
        if (!alive) {
            if (it->surface) DestroyWindow(it->surface);
            if (it->dib) DeleteObject(it->dib);
            if (it->memDC) DeleteDC(it->memDC);
            it = g_overlays.erase(it);
        } else ++it;
    }
}

static bool FullscreenAppActive() {
    QUERY_USER_NOTIFICATION_STATE s = QUNS_ACCEPTS_NOTIFICATIONS;
    if (FAILED(SHQueryUserNotificationState(&s))) return false;
    return s == QUNS_RUNNING_D3D_FULL_SCREEN ||
           s == QUNS_PRESENTATION_MODE ||
           s == QUNS_BUSY;
}

static bool CursorOverTaskbar() {
    POINT p; if (!GetCursorPos(&p)) return false;
    for (auto& o : g_overlays) {
        RECT r; if (GetWindowRect(o.taskbar, &r) && PtInRect(&r, p)) return true;
    }
    return false;
}

static void Tick() {
    if (g_quitting) return;

    if (!g_enabled || FullscreenAppActive()) {
        for (auto& o : g_overlays) o.Hide();
        return;
    }

    for (auto& o : g_overlays) {
        if (!IsWindow(o.taskbar)) { o.Hide(); continue; }
        RECT r;
        GetWindowRect(o.taskbar, &r);
        int w = r.right - r.left, h = r.bottom - r.top;
        if (!IsWindowVisible(o.taskbar) || w <= 4 || h <= 4 || r.top >= GetSystemMetrics(SM_CYSCREEN)) {
            o.Hide();
            continue;
        }
        KeepAbove(o);
        o.Render(r);
    }
}

static HICON MakeTrayIcon() {
    const int S = 16;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP color = CreateCompatibleBitmap(screen, S, S);
    SelectObject(dc, color);

    RECT whole{0, 0, S, S};
    HBRUSH bg = CreateSolidBrush(RGB(32, 32, 32));
    FillRect(dc, &whole, bg);
    DeleteObject(bg);

    RECT left{1, 1, 8, S - 1};
    HBRUSH col = CreateSolidBrush(RGB(232, 148, 40));
    FillRect(dc, &left, col);
    DeleteObject(col);

    RECT right{8, 1, S - 1, S - 1};
    HBRUSH gry = CreateSolidBrush(RGB(170, 170, 170));
    FillRect(dc, &right, gry);
    DeleteObject(gry);

    HBITMAP mask = CreateBitmap(S, S, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE; ii.hbmColor = color; ii.hbmMask = mask;
    HICON ic = CreateIconIndirect(&ii);

    DeleteObject(color); DeleteObject(mask); DeleteDC(dc); ReleaseDC(nullptr, screen);
    return ic;
}

static void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (g_enabled ? MF_CHECKED : 0), IDM_ENABLE, L"Enabled");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (!g_wholeBar ? MF_CHECKED : 0), IDM_SCOPE_APPS, L"Grayscale: app icons");
    AppendMenuW(m, MF_STRING | ( g_wholeBar ? MF_CHECKED : 0), IDM_SCOPE_ALL,  L"Grayscale: whole taskbar");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"Exit");

    POINT p; GetCursorPos(&p);
    SetForegroundWindow(g_msgWnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON, p.x, p.y, 0, g_msgWnd, nullptr);
    DestroyMenu(m);
}

static void TrayAdd() {
    g_nid = {};
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd   = g_msgWnd;
    g_nid.uID    = TRAY_ID;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon  = g_icon;
    lstrcpynW(g_nid.szTip, L"TaskbarMono - grayscale taskbar icons", 128);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

static LRESULT CALLBACK MsgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_TRAY:
            if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) ShowTrayMenu();
            else if (LOWORD(l) == WM_LBUTTONDBLCLK) { g_enabled = !g_enabled; }
            return 0;
        case WM_COMMAND:
            switch (LOWORD(w)) {
                case IDM_ENABLE:     g_enabled  = !g_enabled;  return 0;
                case IDM_SCOPE_APPS: g_wholeBar = false;        return 0;
                case IDM_SCOPE_ALL:  g_wholeBar = true;         return 0;
                case IDM_EXIT:       g_quitting = true; PostQuitMessage(0); return 0;
            }
            return 0;
        case WM_HOTKEY:
            if (w == HOTKEY_ID) g_enabled = !g_enabled;
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static int EncoderClsid(const WCHAR* mime, CLSID* clsid) {
    UINT n = 0, sz = 0;
    Gdiplus::GetImageEncodersSize(&n, &sz);
    if (!sz) return -1;
    Gdiplus::ImageCodecInfo* info = (Gdiplus::ImageCodecInfo*)malloc(sz);
    Gdiplus::GetImageEncoders(n, sz, info);
    int idx = -1;
    for (UINT i = 0; i < n; ++i)
        if (wcscmp(info[i].MimeType, mime) == 0) { *clsid = info[i].Clsid; idx = (int)i; break; }
    free(info);
    return idx;
}

static int RunSnapshot(const std::wstring& path) {
    using namespace Gdiplus;
    HWND tb = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tb) { fwprintf(stderr, L"no taskbar found\n"); return 1; }
    RECT r; GetWindowRect(tb, &r);
    int W = r.right - r.left, H = r.bottom - r.top;

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W; bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(mem, dib);
    PrintWindow(tb, mem, 2);

    RECT band{};
    int x0 = 0, x1 = W;
    if (QueryAppBand(tb, &band)) {
        x0 = std::max(0, (int)(band.left - r.left));
        x1 = std::min(W, (int)(band.right - r.left));
    }
    BYTE* p = (BYTE*)bits;
    for (int y = 0; y < H; ++y) {
        BYTE* row = p + (size_t)y * W * 4;
        for (int x = 0; x < W; ++x, row += 4) {
            row[3] = 255;
            if (x >= x0 && x < x1) {
                BYTE l = (BYTE)((row[2] * 77 + row[1] * 150 + row[0] * 29) >> 8);
                row[0] = row[1] = row[2] = l;
            }
        }
    }

    Status st;
    {
        Bitmap bmp(dib, nullptr);
        CLSID clsid;
        if (EncoderClsid(L"image/png", &clsid) < 0) { fwprintf(stderr, L"no png encoder\n"); return 1; }
        st = bmp.Save(path.c_str(), &clsid, nullptr);
    }
    fwprintf(stderr, L"snapshot saved (%d), band=[%d..%d], %dx%d\n", (int)st, x0, x1, W, H);

    DeleteObject(dib); DeleteDC(mem); ReleaseDC(nullptr, screen);
    return st == Ok ? 0 : 1;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc >= 3 && _wcsicmp(argv[1], L"--snapshot") == 0) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            freopen("CONOUT$", "w", stdout);
            freopen("CONOUT$", "w", stderr);
        }
        SetProcessDpiAwarenessContext((DPI_AWARENESS_CONTEXT)-4);
        Gdiplus::GdiplusStartupInput gsi;
        Gdiplus::GdiplusStartup(&g_gdiplus, &gsi, nullptr);
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        CoCreateInstance(CLSID_CUIAutomation_, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation_, (void**)&g_uia);
        int rc = RunSnapshot(argv[2]);
        if (g_uia) g_uia->Release();
        CoUninitialize();
        Gdiplus::GdiplusShutdown(g_gdiplus);
        return rc;
    }
    if (argv) LocalFree(argv);

    HANDLE once = CreateMutexW(nullptr, TRUE, L"Local\\TaskbarMono-SingleInstance");
    if (once && GetLastError() == ERROR_ALREADY_EXISTS) return 0;

    SetProcessDpiAwarenessContext((DPI_AWARENESS_CONTEXT)-4);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    CoCreateInstance(CLSID_CUIAutomation_, nullptr, CLSCTX_INPROC_SERVER, IID_IUIAutomation_, (void**)&g_uia);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = SurfaceProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"TaskbarMonoSurface";
    RegisterClassExW(&wc);

    wc.lpfnWndProc = MsgProc;
    wc.lpszClassName = L"TaskbarMonoMsg";
    RegisterClassExW(&wc);

    g_msgWnd = CreateWindowExW(0, L"TaskbarMonoMsg", L"TaskbarMono", 0,
                               0, 0, 0, 0, HWND_MESSAGE, nullptr, inst, nullptr);
    if (!g_msgWnd) Fatal(L"Failed to create message window");

    g_icon = MakeTrayIcon();
    TrayAdd();
    RegisterHotKey(g_msgWnd, HOTKEY_ID, MOD_CONTROL | MOD_ALT, 'G');

    SyncOverlays();

    while (!g_quitting) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { g_quitting = true; break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (g_quitting) break;

        SyncOverlays();
        Tick();

        DWORD wait = CursorOverTaskbar() ? 33 : 400;
        MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }

    for (auto& o : g_overlays) {
        if (o.surface) DestroyWindow(o.surface);
        if (o.dib) DeleteObject(o.dib);
        if (o.memDC) DeleteDC(o.memDC);
    }
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    if (g_icon) DestroyIcon(g_icon);
    UnregisterHotKey(g_msgWnd, HOTKEY_ID);
    if (g_uia) g_uia->Release();
    CoUninitialize();
    if (once) CloseHandle(once);
    return 0;
}
