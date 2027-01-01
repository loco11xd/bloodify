// La ventana vista desde Windows: su icono, si está a la vista, y el relevo que ocupa su sitio
// mientras BLOODIFY descansa. El relevo es una ventana corriente, sin nada de la tarjeta gráfica.
#include <windows.h>
#include <timeapi.h>
#include <dwmapi.h>
#include <stdint.h>
#include <wchar.h>

static HWND g_main, g_nap;
static bool g_quit;
static HICON g_icon[2];

static BOOL CALLBACK find(HWND h, LPARAM p) {
    wchar_t title[16];
    if (h == g_nap || !(GetWindowLongPtrW(h, GWL_STYLE) & WS_THICKFRAME) || !GetWindowTextW(h, title, 16) || wcscmp(title, L"BLOODIFY") != 0) return TRUE;
    *(HWND *)p = h;
    return FALSE;
}
static HWND main_window(void) {
    if (!g_main || !IsWindow(g_main)) {
        g_main = NULL;
        EnumThreadWindows(GetCurrentThreadId(), find, (LPARAM)&g_main);
    }
    return g_main;
}

static void put_icon(HWND h) {
    if (g_icon[0]) SendMessageW(h, WM_SETICON, ICON_BIG, (LPARAM)g_icon[0]);
    if (g_icon[1]) SendMessageW(h, WM_SETICON, ICON_SMALL, (LPARAM)g_icon[1]);
}

// Pone en la ventana y la barra de tareas el icono que acompaña al ejecutable.
void bloodify_window_icon(void) {
    wchar_t path[MAX_PATH * 4];
    DWORD n = g_icon[0] ? 0 : GetModuleFileNameW(NULL, path, MAX_PATH * 4);
    wchar_t *cut = n && n < MAX_PATH * 4 ? wcsrchr(path, L'\\') : NULL;
    if (cut && (size_t)(cut - path) + 16 < MAX_PATH * 4) {
        wcscpy_s(cut + 1, 14, L"bloodify.ico");
        g_icon[0] = LoadImageW(NULL, path, IMAGE_ICON, GetSystemMetrics(SM_CXICON) * 2, GetSystemMetrics(SM_CYICON) * 2, LR_LOADFROMFILE);
        g_icon[1] = LoadImageW(NULL, path, IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE);
    }
    if (main_window()) put_icon(g_main);
}

static bool inside(const RECT *in, const RECT *out) { return in->left >= out->left && in->top >= out->top && in->right <= out->right && in->bottom <= out->bottom; }

// 0: a la vista. 2: tapada del todo por la ventana activa. 3: tapada por algo a pantalla completa.
static int32_t covered(HWND mine) {
    HWND top = GetForegroundWindow();
    RECT a, b;
    wchar_t cls[32] = L"";
    if (!top || top == mine || top == g_nap || IsIconic(top) || !IsWindowVisible(top)) return 0;
    // Una capa transparente encima no tapa nada, y el escritorio está siempre detrás.
    if (GetWindowLongPtrW(top, GWL_EXSTYLE) & (WS_EX_LAYERED | WS_EX_TRANSPARENT)) return 0;
    GetClassNameW(top, cls, 32);
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0) return 0;
    if (FAILED(DwmGetWindowAttribute(mine, DWMWA_EXTENDED_FRAME_BOUNDS, &a, sizeof a)) || FAILED(DwmGetWindowAttribute(top, DWMWA_EXTENDED_FRAME_BOUNDS, &b, sizeof b))) return 0;
    MONITORINFO m = { .cbSize = sizeof m };
    HMONITOR mon = MonitorFromWindow(mine, MONITOR_DEFAULTTONEAREST);
    if (mon == MonitorFromWindow(top, MONITOR_DEFAULTTONEAREST) && GetMonitorInfoW(mon, &m) && inside(&m.rcMonitor, &b)) {
        // Maximizada, los bordes se salen un poco de la pantalla: cuenta solo lo que se ve.
        IntersectRect(&a, &a, &m.rcMonitor);
        if (inside(&a, &m.rcMonitor)) return 3;
    }
    return inside(&a, &b) ? 2 : 0;
}

// Como `covered`, y 1 si está minimizada.
int32_t bloodify_window_state(void) {
    HWND h = main_window();
    return !h ? 0 : IsIconic(h) ? 1 : covered(h);
}

// Windows despierta los programas cada 16 ms: con la letra animada hace falta más puntería.
void bloodify_fine_clock(int32_t on) {
    static bool fine;
    if (fine == (on != 0)) return;
    fine = on != 0;
    if (fine) timeBeginPeriod(1); else timeEndPeriod(1);
}

static LRESULT CALLBACK nap_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE || (m == WM_ENDSESSION && w)) { g_quit = true; return 0; }
    return DefWindowProcW(h, m, w, l);
}

// Deja al relevo donde está la ventana. Después ya se puede cerrar la de verdad.
int32_t bloodify_nap_begin(void) {
    static bool known;
    HWND h = main_window();
    WINDOWPLACEMENT p = { .length = sizeof p };
    if (!h || g_nap || !GetWindowPlacement(h, &p)) return -1;
    if (!known) {
        WNDCLASSEXW c = { .cbSize = sizeof c, .lpfnWndProc = nap_proc, .hInstance = GetModuleHandleW(NULL), .hCursor = LoadCursorW(NULL, IDC_ARROW), .hbrBackground = CreateSolidBrush(RGB(20, 17, 34)), .lpszClassName = L"BloodifyRelevo" };
        if (!RegisterClassExW(&c)) return -1;
        known = true;
    }
    g_quit = false;
    g_nap = CreateWindowExW(0, L"BloodifyRelevo", L"BLOODIFY", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 400, 300, NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!g_nap) return -1;
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_nap, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    put_icon(g_nap);
    bool tiny = p.showCmd == SW_SHOWMINIMIZED, big = p.showCmd == SW_SHOWMAXIMIZED;
    p.showCmd = tiny ? SW_SHOWMINNOACTIVE : SW_SHOWNOACTIVATE;
    SetWindowPlacement(g_nap, &p);
    if (!tiny) {
        if (big) SetWindowLongPtrW(g_nap, GWL_STYLE, GetWindowLongPtrW(g_nap, GWL_STYLE) | WS_MAXIMIZE);
        // Justo detrás de la de verdad, para que nada cambie de sitio.
        RECT r;
        GetWindowRect(h, &r);
        SetWindowPos(g_nap, h, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE);
    }
    return 0;
}

// Espera hasta `ms` atendiendo al relevo. 0: seguir. 1: vuelve a verse. 2: cerrar.
int32_t bloodify_nap_wait(uint32_t ms) {
    MsgWaitForMultipleObjectsEx(0, NULL, ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    MSG m;
    while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
    if (g_quit || !g_nap) return 2;
    return IsIconic(g_nap) || covered(g_nap) == 3 ? 0 : 1;
}

// La ventana nueva, aún oculta, toma el sitio del relevo.
void bloodify_nap_place(void) {
    g_main = NULL;
    WINDOWPLACEMENT p = { .length = sizeof p };
    if (!g_nap || !main_window() || !GetWindowPlacement(g_nap, &p)) return;
    p.showCmd = SW_HIDE;
    SetWindowPlacement(g_main, &p);
}

// Cuando la nueva ya ha dibujado algo, el relevo se va.
void bloodify_nap_end(void) {
    if (!g_nap) return;
    if (IsZoomed(g_nap) && main_window()) ShowWindow(g_main, SW_MAXIMIZE);
    HWND h = g_nap;
    g_nap = NULL;
    DestroyWindow(h);
}
