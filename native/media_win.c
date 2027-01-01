// Lo que suena, contado a Windows: panel de volumen, teclas multimedia y cualquier programa que lo
// pregunte. Va en su propio hilo con una ventana oculta, porque la de verdad se cierra al descansar.
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <shcore.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <windows.foundation.h>
#include <windows.storage.streams.h>
#include <windows.media.h>
#include <systemmediatransportcontrolsinterop.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControls Controls;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControls2 Controls2;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsDisplayUpdater Display;
typedef __x_ABI_CWindows_CMedia_CIMusicDisplayProperties Music;
typedef __x_ABI_CWindows_CMedia_CIMusicDisplayProperties2 Music2;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsTimelineProperties Timeline;
typedef __x_ABI_CWindows_CMedia_CISystemMediaTransportControlsButtonPressedEventArgs Pressed;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStream Stream;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReference Picture;
typedef __x_ABI_CWindows_CStorage_CStreams_CIRandomAccessStreamReferenceStatics Pictures;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgs Handler;
typedef __FITypedEventHandler_2_Windows__CMedia__CSystemMediaTransportControls_Windows__CMedia__CSystemMediaTransportControlsButtonPressedEventArgsVtbl HandlerVtbl;

// Las cabeceras de C declaran estos identificadores, pero ninguna biblioteca los trae.
#define ID static const IID
ID ID_Interop = { 0xddb0472d, 0xc911, 0x4a1f, { 0x86, 0xd9, 0xdc, 0x3d, 0x71, 0xa9, 0x5f, 0x5a } };
ID ID_Controls = { 0x99fa3ff4, 0x1742, 0x42a6, { 0x90, 0x2e, 0x08, 0x7d, 0x41, 0xf9, 0x65, 0xec } };
ID ID_Controls2 = { 0xea98d2f6, 0x7f3c, 0x4af2, { 0xa5, 0x86, 0x72, 0x88, 0x98, 0x08, 0xef, 0xb1 } };
ID ID_Music2 = { 0x00368462, 0x97d3, 0x44b9, { 0xb0, 0x0f, 0x00, 0x8a, 0xfc, 0xef, 0xaf, 0x18 } };
ID ID_Timeline = { 0x5125316a, 0xc3a2, 0x475b, { 0x85, 0x07, 0x93, 0x53, 0x4d, 0xc8, 0x8f, 0x15 } };
ID ID_Stream = { 0x905a0fe1, 0xbc53, 0x11df, { 0x8c, 0x49, 0x00, 0x1e, 0x4f, 0xc6, 0x86, 0xda } };
ID ID_Pictures = { 0x857309dc, 0x3fbf, 0x4e7d, { 0x98, 0x6f, 0xef, 0x3b, 0x1a, 0x07, 0xa9, 0x64 } };
ID ID_Handler = { 0x0557e996, 0x7b23, 0x5bae, { 0xaa, 0x81, 0xea, 0x0d, 0x67, 0x11, 0x43, 0xa4 } };
#define DROP(p) do { if (p) { (p)->lpVtbl->Release(p); (p) = NULL; } } while (0)
enum { WM_SONG = WM_APP + 1, WM_ART, WM_STATE, WM_BYE };
enum { NOTHING, PLAYING, PAUSED };
enum { TEXT = 512, PRESSES = 8 };

// Lo que hay que contar. El hilo lo recoge cuando le llega el aviso.
static SRWLOCK g_lock = SRWLOCK_INIT;
static struct { wchar_t title[TEXT], artist[TEXT], album[TEXT]; int32_t state; int64_t at, length; uint8_t *art; size_t art_len; uint32_t side; } g_now;
static int32_t g_press[PRESSES];
static uint32_t g_presses;
static HANDLE g_thread;
static HWND g_window;

static Controls *g_controls;
static Display *g_display;

// --- Botones: llegan en un hilo de Windows y BLOODIFY los recoge en su siguiente vuelta ---

static HRESULT STDMETHODCALLTYPE ask(Handler *me, REFIID id, void **out) {
    if (!IsEqualIID(id, &IID_IUnknown) && !IsEqualIID(id, &IID_IAgileObject) && !IsEqualIID(id, &ID_Handler)) { *out = NULL; return E_NOINTERFACE; }
    *out = me;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE keep(Handler *me) { (void)me; return 2; }
static ULONG STDMETHODCALLTYPE drop(Handler *me) { (void)me; return 1; }
static HRESULT STDMETHODCALLTYPE pressed(Handler *me, Controls *from, Pressed *args) {
    (void)me; (void)from;
    __x_ABI_CWindows_CMedia_CSystemMediaTransportControlsButton b;
    if (!args || FAILED(args->lpVtbl->get_Button(args, &b))) return S_OK;
    AcquireSRWLockExclusive(&g_lock);
    if (g_presses < PRESSES) g_press[g_presses++] = (int32_t)b;
    ReleaseSRWLockExclusive(&g_lock);
    return S_OK;
}
static const HandlerVtbl HANDLER = { .QueryInterface = ask, .AddRef = keep, .Release = drop, .Invoke = pressed };
static Handler g_handler = { .lpVtbl = (HandlerVtbl *)&HANDLER };

// 0 play, 1 pausa, 6 siguiente, 7 anterior, como los numera Windows; -1 si no hay.
int32_t bloodify_media_button(void) {
    int32_t b = -1;
    if (!g_thread) return b;
    AcquireSRWLockExclusive(&g_lock);
    if (g_presses) { b = g_press[0]; memmove(g_press, g_press + 1, --g_presses * sizeof *g_press); }
    ReleaseSRWLockExclusive(&g_lock);
    return b;
}

// --- Contarlo ---

static HRESULT named(const wchar_t *name, HSTRING_HEADER *h, HSTRING *s) { return WindowsCreateStringReference(name, (UINT32)wcslen(name), h, s); }
static void *factory(const wchar_t *name, REFIID id) {
    HSTRING_HEADER h; HSTRING s; void *p = NULL;
    return SUCCEEDED(named(name, &h, &s)) && SUCCEEDED(RoGetActivationFactory(s, id, &p)) ? p : NULL;
}
static void *object(const wchar_t *name, REFIID id) {
    HSTRING_HEADER h; HSTRING s; IInspectable *i = NULL; void *p = NULL;
    if (SUCCEEDED(named(name, &h, &s)) && SUCCEEDED(RoActivateInstance(s, &i))) { if (FAILED(i->lpVtbl->QueryInterface(i, id, &p))) p = NULL; i->lpVtbl->Release(i); }
    return p;
}

static void tell_song(void) {
    wchar_t title[TEXT], artist[TEXT], album[TEXT];
    AcquireSRWLockShared(&g_lock);
    memcpy(title, g_now.title, sizeof title); memcpy(artist, g_now.artist, sizeof artist); memcpy(album, g_now.album, sizeof album);
    ReleaseSRWLockShared(&g_lock);
    Music *m = NULL; Music2 *m2 = NULL;
    HSTRING_HEADER h; HSTRING s;
    g_display->lpVtbl->ClearAll(g_display);
    g_display->lpVtbl->put_Type(g_display, MediaPlaybackType_Music);
    if (SUCCEEDED(g_display->lpVtbl->get_MusicProperties(g_display, &m)) && m) {
        if (SUCCEEDED(named(title, &h, &s))) m->lpVtbl->put_Title(m, s);
        if (SUCCEEDED(named(artist, &h, &s))) m->lpVtbl->put_Artist(m, s);
        if (SUCCEEDED(m->lpVtbl->QueryInterface(m, &ID_Music2, (void **)&m2)) && SUCCEEDED(named(album, &h, &s))) m2->lpVtbl->put_AlbumTitle(m2, s);
        DROP(m2); DROP(m);
    }
    g_display->lpVtbl->Update(g_display);
}

// Los píxeles RGBA de una carátula local, como JPEG.
static bool jpeg(IStream *to, uint8_t *px, uint32_t side) {
    IWICImagingFactory *f = NULL; IWICBitmapEncoder *e = NULL; IWICBitmapFrameEncode *w = NULL;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    for (size_t i = 0, n = (size_t)side * side; i < n; i++) { uint8_t r = px[i * 4], g = px[i * 4 + 1], b = px[i * 4 + 2]; px[i * 3] = b; px[i * 3 + 1] = g; px[i * 3 + 2] = r; }
    bool ok = SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f))
        && SUCCEEDED(IWICImagingFactory_CreateEncoder(f, &GUID_ContainerFormatJpeg, NULL, &e))
        && SUCCEEDED(IWICBitmapEncoder_Initialize(e, to, WICBitmapEncoderNoCache))
        && SUCCEEDED(IWICBitmapEncoder_CreateNewFrame(e, &w, NULL))
        && SUCCEEDED(IWICBitmapFrameEncode_Initialize(w, NULL))
        && SUCCEEDED(IWICBitmapFrameEncode_SetSize(w, side, side))
        && SUCCEEDED(IWICBitmapFrameEncode_SetPixelFormat(w, &format))
        && SUCCEEDED(IWICBitmapFrameEncode_WritePixels(w, side, side * 3, side * side * 3, px))
        && SUCCEEDED(IWICBitmapFrameEncode_Commit(w)) && SUCCEEDED(IWICBitmapEncoder_Commit(e));
    DROP(w); DROP(e); DROP(f);
    return ok;
}

static void tell_art(void) {
    AcquireSRWLockExclusive(&g_lock);
    uint8_t *art = g_now.art; size_t n = g_now.art_len; uint32_t side = g_now.side;
    g_now.art = NULL;
    ReleaseSRWLockExclusive(&g_lock);
    if (!art) return;
    Stream *s = object(L"Windows.Storage.Streams.InMemoryRandomAccessStream", &ID_Stream);
    Pictures *all = factory(L"Windows.Storage.Streams.RandomAccessStreamReference", &ID_Pictures);
    IStream *to = NULL; Picture *p = NULL; ULONG put = 0;
    if (s && all && SUCCEEDED(CreateStreamOverRandomAccessStream((IUnknown *)s, &IID_IStream, (void **)&to))
        && (side ? jpeg(to, art, side) : SUCCEEDED(to->lpVtbl->Write(to, art, (ULONG)n, &put)) && put == n)
        && SUCCEEDED(to->lpVtbl->Commit(to, STGC_DEFAULT)) && SUCCEEDED(s->lpVtbl->Seek(s, 0))
        && SUCCEEDED(all->lpVtbl->CreateFromStream(all, s, &p))) {
        g_display->lpVtbl->put_Thumbnail(g_display, p);
        g_display->lpVtbl->Update(g_display);
    }
    DROP(p); DROP(to); DROP(all); DROP(s);
    free(art);
}

static void tell_state(void) {
    AcquireSRWLockShared(&g_lock);
    int32_t state = g_now.state; int64_t at = g_now.at, length = g_now.length;
    ReleaseSRWLockShared(&g_lock);
    g_controls->lpVtbl->put_IsEnabled(g_controls, state != NOTHING);
    g_controls->lpVtbl->put_PlaybackStatus(g_controls, state == PLAYING ? MediaPlaybackStatus_Playing : state == PAUSED ? MediaPlaybackStatus_Paused : MediaPlaybackStatus_Closed);
    if (state == NOTHING) { g_display->lpVtbl->ClearAll(g_display); g_display->lpVtbl->Update(g_display); return; }
    Controls2 *c = NULL;
    Timeline *t = object(L"Windows.Media.SystemMediaTransportControlsTimelineProperties", &ID_Timeline);
    if (t && SUCCEEDED(g_controls->lpVtbl->QueryInterface(g_controls, &ID_Controls2, (void **)&c))) {
        __x_ABI_CWindows_CFoundation_CTimeSpan zero = { 0 }, end = { length * 10000 }, pos = { (at > length ? length : at) * 10000 };
        t->lpVtbl->put_StartTime(t, zero); t->lpVtbl->put_MinSeekTime(t, zero);
        t->lpVtbl->put_EndTime(t, end); t->lpVtbl->put_MaxSeekTime(t, end);
        t->lpVtbl->put_Position(t, pos);
        c->lpVtbl->UpdateTimelineProperties(c, t);
    }
    DROP(c); DROP(t);
}

static bool begin(HWND h) {
    ISystemMediaTransportControlsInterop *i = factory(L"Windows.Media.SystemMediaTransportControls", &ID_Interop);
    EventRegistrationToken token;
    bool ok = i && SUCCEEDED(i->lpVtbl->GetForWindow(i, h, &ID_Controls, (void **)&g_controls)) && SUCCEEDED(g_controls->lpVtbl->get_DisplayUpdater(g_controls, &g_display));
    DROP(i);
    if (!ok) return false;
    g_controls->lpVtbl->put_IsPlayEnabled(g_controls, TRUE);
    g_controls->lpVtbl->put_IsPauseEnabled(g_controls, TRUE);
    g_controls->lpVtbl->put_IsNextEnabled(g_controls, TRUE);
    g_controls->lpVtbl->put_IsPreviousEnabled(g_controls, TRUE);
    g_controls->lpVtbl->add_ButtonPressed(g_controls, &g_handler, &token);
    return true;
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m >= WM_SONG && m <= WM_BYE && !g_display) { if (m == WM_BYE) PostQuitMessage(0); return 0; }
    switch (m) {
        case WM_SONG: tell_song(); return 0;
        case WM_ART: tell_art(); return 0;
        case WM_STATE: tell_state(); return 0;
        case WM_BYE: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI run(void *ready) {
    HRESULT ro = RoInitialize(RO_INIT_MULTITHREADED);
    WNDCLASSEXW c = { .cbSize = sizeof c, .lpfnWndProc = proc, .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"BloodifyMedia" };
    RegisterClassExW(&c);
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, c.lpszClassName, L"BLOODIFY", WS_POPUP, 0, 0, 0, 0, NULL, NULL, c.hInstance, NULL);
    if (h && !begin(h)) { DestroyWindow(h); h = NULL; }
    g_window = h;
    SetEvent(ready);
    MSG m;
    while (h && GetMessageW(&m, NULL, 0, 0) > 0) DispatchMessageW(&m);
    if (g_controls) { g_controls->lpVtbl->put_PlaybackStatus(g_controls, MediaPlaybackStatus_Closed); g_controls->lpVtbl->put_IsEnabled(g_controls, FALSE); }
    DROP(g_display); DROP(g_controls);
    if (h) DestroyWindow(h);
    if (SUCCEEDED(ro)) RoUninitialize();
    return 0;
}

static bool awake(void) {
    if (!g_thread) {
        HANDLE ready = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (ready) g_thread = CreateThread(NULL, 0, run, ready, 0, NULL);
        if (g_thread) WaitForSingleObject(ready, INFINITE);
        if (ready) CloseHandle(ready);
    }
    return g_window != NULL;
}

static void text(wchar_t *out, const uint8_t *s, size_t n) {
    int len = n && n < 100000 ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, NULL, 0) : 0;
    wchar_t *all = len ? malloc((size_t)len * sizeof *all) : NULL;
    if (all) MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, all, len);
    if (!all) len = 0;
    if (len >= TEXT) len = TEXT - 1;
    if (len) memcpy(out, all, (size_t)len * sizeof *out);
    out[len] = 0;
    free(all);
}

// Cambia de canción. La carátula llega después, y el estado hay que mandarlo justo detrás.
void bloodify_media_song(const uint8_t *title, size_t tn, const uint8_t *artist, size_t an, const uint8_t *album, size_t bn) {
    if (!awake()) return;
    AcquireSRWLockExclusive(&g_lock);
    text(g_now.title, title, tn); text(g_now.artist, artist, an); text(g_now.album, album, bn);
    free(g_now.art);
    g_now.art = NULL;
    ReleaseSRWLockExclusive(&g_lock);
    PostMessageW(g_window, WM_SONG, 0, 0);
}

// Con `side` 0, un JPEG o PNG tal cual; si no, `side` x `side` píxeles RGBA.
void bloodify_media_art(const uint8_t *data, size_t n, uint32_t side) {
    if (!n || n > 16u * 1024 * 1024 || side > 1024 || (side && n != (size_t)side * side * 4) || !awake()) return;
    uint8_t *copy = malloc(n);
    if (!copy) return;
    memcpy(copy, data, n);
    AcquireSRWLockExclusive(&g_lock);
    free(g_now.art);
    g_now.art = copy; g_now.art_len = n; g_now.side = side;
    ReleaseSRWLockExclusive(&g_lock);
    PostMessageW(g_window, WM_ART, 0, 0);
}

// 0: no suena nada. 1: sonando. 2: en pausa. Con la posición y la duración en milisegundos.
void bloodify_media_state(int32_t state, int64_t at, int64_t length) {
    if ((state == NOTHING && !g_thread) || !awake()) return;
    AcquireSRWLockExclusive(&g_lock);
    g_now.state = state; g_now.at = at < 0 ? 0 : at; g_now.length = length < 0 ? 0 : length;
    ReleaseSRWLockExclusive(&g_lock);
    PostMessageW(g_window, WM_STATE, 0, 0);
}

void bloodify_media_stop(void) {
    if (!g_thread) return;
    if (g_window) PostMessageW(g_window, WM_BYE, 0, 0);
    WaitForSingleObject(g_thread, 2000);
    CloseHandle(g_thread);
    g_thread = NULL; g_window = NULL;
}
