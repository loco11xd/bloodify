// BLOODIFY: puente mínimo con Windows. Media Foundation decodifica (MP3, FLAC, M4A, WAV...),
// WASAPI reproduce y el sistema de propiedades de Windows lee etiquetas y carátulas.
// Toda la lógica de la aplicación (cola, biblioteca, ecualizador) está en Blood.
#include <initguid.h>
#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <propsys.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shobjidl.h>
#include <shlobj.h>
#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#endif
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Aplicación de ventana: sin consola detrás.
#pragma comment(linker, "/subsystem:windows /entry:mainCRTStartup")

// Las bibliotecas de importación no traen estos identificadores para C.
static const GUID kDeviceEnumerator  = { 0xBCDE0395, 0xE52F, 0x467C, { 0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E } };
static const GUID kIDeviceEnumerator = { 0xA95664D2, 0x9614, 0x4F35, { 0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6 } };
static const GUID kIAudioClient      = { 0x1CB9AD4C, 0xDBFA, 0x4C32, { 0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2 } };
static const GUID kIRenderClient     = { 0xF294ACFC, 0x3146, 0x4483, { 0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2 } };

enum { ST_IDLE = 0, ST_PLAYING = 1, ST_PAUSED = 2, ST_ENDED = 3, ST_ERROR = 4, ST_LOADING = 5 };
#define BANDS 6
#define MAX_CH 8

typedef struct { float b0, b1, b2, a1, a2; } Biquad;

// Compartido entre la interfaz y el hilo de audio, siempre bajo `lock`.
static INIT_ONCE        g_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_lock;
static HANDLE           g_wake;
static wchar_t         *g_open_path;   // pendiente de abrir; lo libera el hilo de audio
static int64_t          g_seek_ms = -1;
static bool             g_stop, g_playing;
static int              g_state = ST_IDLE;
static int64_t          g_pos_ms, g_dur_ms, g_rate;
static float            g_volume = 0.8f, g_preamp = 1.0f;
static Biquad           g_eq[BANDS];
static bool             g_eq_on;

// Solo del hilo de audio.
typedef struct {
    IMFSourceReader    *reader;
    IAudioClient       *client;
    IAudioRenderClient *render;
    uint32_t rate, ch, cap;
    uint64_t written;      // cuadros entregados desde `base_ms`
    int64_t  base_ms;
    float   *pcm;          // último bloque decodificado
    size_t   pcm_cap, pcm_len, pcm_at; // en cuadros
    wchar_t *path;         // archivo abierto, para reabrirlo si cambia el dispositivo
    bool     eos, started;
    float    gain;
    float    z1[BANDS][MAX_CH], z2[BANDS][MAX_CH];
} Deck;

#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

static wchar_t *widen(const uint8_t *s, size_t n) {
    if (n == 0 || n > 32000) return NULL;
    int need = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)s, (int)n, NULL, 0);
    if (need <= 0) return NULL;
    wchar_t *w = malloc(((size_t)need + 1) * sizeof *w);
    if (!w) return NULL;
    MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, w, need);
    w[need] = 0;
    // El shell y Media Foundation quieren separadores de Windows.
    for (int i = 0; i < need; i++) if (w[i] == L'/') w[i] = L'\\';
    return w;
}

static void deck_close(Deck *d) {
    if (d->client && d->started) IAudioClient_Stop(d->client);
    RELEASE(d->render);
    RELEASE(d->client);
    RELEASE(d->reader);
    free(d->path);
    d->path = NULL;
    d->started = d->eos = false;
    d->pcm_len = d->pcm_at = 0;
    d->written = 0;
    d->base_ms = 0;
    memset(d->z1, 0, sizeof d->z1);
    memset(d->z2, 0, sizeof d->z2);
}

static HRESULT deck_open(Deck *d, const wchar_t *path, int64_t *dur_ms) {
    IMFMediaType *want = NULL, *got = NULL;
    IMMDeviceEnumerator *en = NULL;
    IMMDevice *dev = NULL;
    HRESULT hr = MFCreateSourceReaderFromURL(path, NULL, &d->reader);
    if (FAILED(hr)) goto done;
    IMFSourceReader_SetStreamSelection(d->reader, (DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    hr = IMFSourceReader_SetStreamSelection(d->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);
    if (FAILED(hr)) goto done;
    hr = MFCreateMediaType(&want);
    if (FAILED(hr)) goto done;
    IMFMediaType_SetGUID(want, &MF_MT_MAJOR_TYPE, &MFMediaType_Audio);
    IMFMediaType_SetGUID(want, &MF_MT_SUBTYPE, &MFAudioFormat_Float);
    hr = IMFSourceReader_SetCurrentMediaType(d->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, NULL, want);
    if (FAILED(hr)) goto done;
    hr = IMFSourceReader_GetCurrentMediaType(d->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &got);
    if (FAILED(hr)) goto done;
    UINT32 rate = 0, ch = 0;
    IMFMediaType_GetUINT32(got, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
    IMFMediaType_GetUINT32(got, &MF_MT_AUDIO_NUM_CHANNELS, &ch);
    if (rate == 0 || ch == 0 || ch > MAX_CH) { hr = MF_E_INVALIDMEDIATYPE; goto done; }
    d->rate = rate;
    d->ch = ch;

    PROPVARIANT pv;
    PropVariantInit(&pv);
    *dur_ms = 0;
    if (SUCCEEDED(IMFSourceReader_GetPresentationAttribute(d->reader, (DWORD)MF_SOURCE_READER_MEDIASOURCE, &MF_PD_DURATION, &pv)) && pv.vt == VT_UI8)
        *dur_ms = (int64_t)(pv.uhVal.QuadPart / 10000);
    PropVariantClear(&pv);

    hr = CoCreateInstance(&kDeviceEnumerator, NULL, CLSCTX_ALL, &kIDeviceEnumerator, (void **)&en);
    if (FAILED(hr)) goto done;
    hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eRender, eMultimedia, &dev);
    if (FAILED(hr)) goto done;
    hr = IMMDevice_Activate(dev, &kIAudioClient, CLSCTX_ALL, NULL, (void **)&d->client);
    if (FAILED(hr)) goto done;
    WAVEFORMATEX wf = {
        .wFormatTag = WAVE_FORMAT_IEEE_FLOAT, .nChannels = (WORD)ch, .nSamplesPerSec = rate,
        .wBitsPerSample = 32, .nBlockAlign = (WORD)(ch * 4), .nAvgBytesPerSec = rate * ch * 4,
    };
    // Windows convierte frecuencia y canales al formato del dispositivo.
    hr = IAudioClient_Initialize(d->client, AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
        1200000 /* 120 ms */, 0, &wf, NULL);
    if (FAILED(hr)) goto done;
    hr = IAudioClient_GetBufferSize(d->client, &d->cap);
    if (FAILED(hr)) goto done;
    hr = IAudioClient_GetService(d->client, &kIRenderClient, (void **)&d->render);
done:
    RELEASE(dev);
    RELEASE(en);
    RELEASE(got);
    RELEASE(want);
    return hr;
}

static void deck_seek(Deck *d, int64_t ms) {
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_I8;
    pv.hVal.QuadPart = ms * 10000;
    if (SUCCEEDED(IMFSourceReader_SetCurrentPosition(d->reader, &GUID_NULL, &pv))) {
        if (d->started) IAudioClient_Stop(d->client);
        IAudioClient_Reset(d->client);
        d->started = d->eos = false;
        d->pcm_len = d->pcm_at = 0;
        d->written = 0;
        d->base_ms = ms;
        memset(d->z1, 0, sizeof d->z1);
        memset(d->z2, 0, sizeof d->z2);
    }
}

// Algunos AAC avisan de un cambio de formato que no cambia nada: solo importa si es real.
static bool same_format(const Deck *d) {
    IMFMediaType *t = NULL;
    UINT32 rate = 0, ch = 0;
    if (SUCCEEDED(IMFSourceReader_GetCurrentMediaType(d->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, &t))) {
        IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        IMFMediaType_GetUINT32(t, &MF_MT_AUDIO_NUM_CHANNELS, &ch);
    }
    RELEASE(t);
    return rate == d->rate && ch == d->ch;
}

// Decodifica el siguiente bloque. Al final del archivo marca `eos`.
static HRESULT deck_decode(Deck *d) {
    d->pcm_len = d->pcm_at = 0;
    while (!d->eos && d->pcm_len == 0) {
        DWORD flags = 0;
        IMFSample *s = NULL;
        HRESULT hr = IMFSourceReader_ReadSample(d->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, NULL, &flags, NULL, &s);
        if (FAILED(hr)) return hr;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) d->eos = true;
        if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) && !same_format(d)) d->eos = true;
        if (!s) continue;
        IMFMediaBuffer *b = NULL;
        BYTE *p = NULL;
        DWORD n = 0;
        hr = IMFSample_ConvertToContiguousBuffer(s, &b);
        if (SUCCEEDED(hr)) hr = IMFMediaBuffer_Lock(b, &p, NULL, &n);
        if (SUCCEEDED(hr)) {
            size_t frames = n / (d->ch * sizeof(float));
            if (frames > d->pcm_cap) {
                float *grown = realloc(d->pcm, frames * MAX_CH * sizeof(float));
                if (grown) { d->pcm = grown; d->pcm_cap = frames; } else hr = E_OUTOFMEMORY;
            }
            if (SUCCEEDED(hr)) {
                memcpy(d->pcm, p, frames * d->ch * sizeof(float));
                d->pcm_len = frames;
            }
            IMFMediaBuffer_Unlock(b);
        }
        RELEASE(b);
        RELEASE(s);
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

static HRESULT deck_fill(Deck *d, float volume, float preamp, bool eq_on, const Biquad *eq) {
    UINT32 pad = 0;
    HRESULT hr = IAudioClient_GetCurrentPadding(d->client, &pad);
    if (FAILED(hr)) return hr;
    uint32_t room = d->cap - pad;
    while (room > 0) {
        if (d->pcm_at == d->pcm_len) {
            if (d->eos) break;
            hr = deck_decode(d);
            if (FAILED(hr)) return hr;
            if (d->pcm_len == 0) break;
        }
        uint32_t n = (uint32_t)min((size_t)room, d->pcm_len - d->pcm_at);
        BYTE *raw = NULL;
        hr = IAudioRenderClient_GetBuffer(d->render, n, &raw);
        if (FAILED(hr)) return hr;
        float *out = (float *)raw;
        const float *in = d->pcm + d->pcm_at * d->ch;
        float target = volume * volume * (eq_on ? preamp : 1.0f);
        for (uint32_t i = 0; i < n; i++) {
            d->gain += (target - d->gain) * 0.002f; // sin chasquidos al cambiar el volumen
            for (uint32_t c = 0; c < d->ch; c++) {
                float x = *in++;
                if (eq_on) for (int k = 0; k < BANDS; k++) {
                    float y = eq[k].b0 * x + d->z1[k][c];
                    d->z1[k][c] = eq[k].b1 * x - eq[k].a1 * y + d->z2[k][c];
                    d->z2[k][c] = eq[k].b2 * x - eq[k].a2 * y;
                    x = y;
                }
                x *= d->gain;
                *out++ = x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x;
            }
        }
        IAudioRenderClient_ReleaseBuffer(d->render, n, 0);
        d->pcm_at += n;
        d->written += n;
        room -= n;
    }
    if (!d->started) {
        hr = IAudioClient_Start(d->client);
        d->started = SUCCEEDED(hr);
    }
    return hr;
}

static DWORD WINAPI audio_thread(void *arg) {
    (void)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    static Deck d;
    bool busy = false;
    int64_t last_pos = 0;
    for (;;) {
        WaitForSingleObject(g_wake, busy ? 15 : INFINITE);
        EnterCriticalSection(&g_lock);
        wchar_t *path = g_open_path;
        g_open_path = NULL;
        int64_t seek = g_seek_ms;
        g_seek_ms = -1;
        bool stop = g_stop;
        g_stop = false;
        LeaveCriticalSection(&g_lock);

        HRESULT hr = S_OK;
        int64_t dur = -1;
        if (stop || path) deck_close(&d);
        if (path) {
            d.gain = 0.0f;
            hr = deck_open(&d, path, &dur);
            d.path = path;
        }
        if (SUCCEEDED(hr) && d.reader && seek >= 0) deck_seek(&d, seek);

        EnterCriticalSection(&g_lock);
        float vol = g_volume, pre = g_preamp;
        bool play = g_playing, eq_on = g_eq_on;
        Biquad eq[BANDS];
        memcpy(eq, g_eq, sizeof eq);
        LeaveCriticalSection(&g_lock);

        bool ended = false;
        UINT32 pad = 0;
        if (SUCCEEDED(hr) && d.client) {
            if (play) {
                hr = deck_fill(&d, vol, pre, eq_on, eq);
            } else if (d.started) {
                IAudioClient_Stop(d.client);
                d.started = false;
            }
            if (SUCCEEDED(hr)) hr = IAudioClient_GetCurrentPadding(d.client, &pad);
            ended = SUCCEEDED(hr) && play && d.eos && d.pcm_at == d.pcm_len && pad == 0;
        }
        bool failed = FAILED(hr);
        int64_t pos = d.client && d.rate ? d.base_ms + (int64_t)((d.written - min((uint64_t)pad, d.written)) * 1000 / d.rate) : 0;
        // Se han desconectado los auriculares o ha cambiado la salida: se reabre donde iba.
        wchar_t *again = NULL;
        if (hr == AUDCLNT_E_DEVICE_INVALIDATED && d.path) { again = d.path; d.path = NULL; pos = last_pos; }
        else last_pos = pos;
        int64_t rate = d.rate;
        if (failed || ended) deck_close(&d);

        EnterCriticalSection(&g_lock);
        if (dur >= 0) g_dur_ms = dur;
        g_rate = rate;
        if (again && !g_open_path && !g_stop) {
            g_open_path = again;
            again = NULL;
            if (g_seek_ms < 0) g_seek_ms = pos;
            g_state = ST_LOADING;
            SetEvent(g_wake);
        }
        // Una orden de abrir más reciente manda sobre lo que acaba de pasar con la anterior.
        if (!g_open_path) {
            g_pos_ms = pos;
            if (failed) { g_state = ST_ERROR; g_playing = false; }
            else if (ended) { g_state = ST_ENDED; g_playing = false; }
            else if (d.client) g_state = g_playing ? ST_PLAYING : ST_PAUSED;
            else if (stop) g_state = ST_IDLE;
        }
        busy = d.client && g_playing;
        LeaveCriticalSection(&g_lock);
        free(again);
    }
}

static BOOL CALLBACK start_once(INIT_ONCE *o, void *p, void **c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_lock);
    for (int i = 0; i < BANDS; i++) g_eq[i].b0 = 1.0f;
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE t = g_wake ? CreateThread(NULL, 0, audio_thread, NULL, 0, NULL) : NULL;
    if (!t) return FALSE;
    CloseHandle(t);
    return TRUE;
}

static bool ready(void) { return InitOnceExecuteOnce(&g_once, start_once, NULL, NULL); }

int32_t bloodify_audio_open(const uint8_t *path, size_t n, int64_t at_ms, uint32_t play) {
    wchar_t *w = widen(path, n);
    if (!w || !ready()) { free(w); return -1; }
    EnterCriticalSection(&g_lock);
    free(g_open_path);
    g_open_path = w;
    g_seek_ms = at_ms > 0 ? at_ms : -1;
    g_playing = play != 0;
    g_state = ST_LOADING;
    g_pos_ms = at_ms > 0 ? at_ms : 0;
    g_dur_ms = 0;
    LeaveCriticalSection(&g_lock);
    SetEvent(g_wake);
    return 0;
}

void bloodify_audio_play(uint32_t on) {
    if (!ready()) return;
    EnterCriticalSection(&g_lock);
    g_playing = on != 0;
    LeaveCriticalSection(&g_lock);
    SetEvent(g_wake);
}

void bloodify_audio_stop(void) {
    if (!ready()) return;
    EnterCriticalSection(&g_lock);
    free(g_open_path);
    g_open_path = NULL;
    g_stop = true;
    g_playing = false;
    LeaveCriticalSection(&g_lock);
    SetEvent(g_wake);
}

void bloodify_audio_seek(int64_t ms) {
    if (!ready()) return;
    EnterCriticalSection(&g_lock);
    g_seek_ms = ms < 0 ? 0 : ms;
    g_pos_ms = g_seek_ms;
    LeaveCriticalSection(&g_lock);
    SetEvent(g_wake);
}

void bloodify_audio_volume(float v) {
    if (!ready()) return;
    EnterCriticalSection(&g_lock);
    g_volume = v < 0.0f ? 0.0f : v > 1.0f ? 1.0f : v;
    LeaveCriticalSection(&g_lock);
}

// `c` trae cinco coeficientes por banda: b0 b1 b2 a1 a2, ya normalizados.
void bloodify_audio_eq(uint32_t on, float preamp, const float *c, size_t n) {
    if (!ready() || n != BANDS * 5) return;
    EnterCriticalSection(&g_lock);
    g_eq_on = on != 0;
    g_preamp = preamp;
    for (int i = 0; i < BANDS; i++) g_eq[i] = (Biquad){ c[i*5], c[i*5+1], c[i*5+2], c[i*5+3], c[i*5+4] };
    LeaveCriticalSection(&g_lock);
}

static int64_t read_locked(const int64_t *p) {
    if (!ready()) return 0;
    EnterCriticalSection(&g_lock);
    int64_t v = *p;
    LeaveCriticalSection(&g_lock);
    return v;
}
int64_t bloodify_audio_position(void) { return read_locked(&g_pos_ms); }
int64_t bloodify_audio_duration(void) { return read_locked(&g_dur_ms); }
int64_t bloodify_audio_rate(void) { return read_locked(&g_rate); }
int32_t bloodify_audio_state(void) {
    if (!ready()) return ST_ERROR;
    EnterCriticalSection(&g_lock);
    int v = g_state;
    LeaveCriticalSection(&g_lock);
    return v;
}

static size_t put_text(const wchar_t *w, uint8_t *out, size_t cap, size_t at) {
    for (; w && *w; w++) {
        // Las etiquetas viajan separadas por saltos de línea.
        wchar_t two[2] = { *w < 32 ? L' ' : *w, 0 };
        int units = 1;
        if (IS_HIGH_SURROGATE(w[0]) && IS_LOW_SURROGATE(w[1])) { two[1] = w[1]; units = 2; }
        char u8[8];
        int k = WideCharToMultiByte(CP_UTF8, 0, two, units, u8, sizeof u8, NULL, NULL);
        if (k <= 0 || at + (size_t)k + 1 > cap) break;
        memcpy(out + at, u8, (size_t)k);
        at += (size_t)k;
        w += units - 1;
    }
    if (at < cap) out[at++] = '\n';
    return at;
}

// Escribe título, artista, álbum, duración en ms, pista y disco, uno por línea.
int64_t bloodify_tags(const uint8_t *path, size_t n, uint8_t *out, size_t cap) {
    wchar_t *w = widen(path, n);
    if (!w) return -1;
    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IPropertyStore *ps = NULL;
    int64_t len = -1;
    if (SUCCEEDED(SHGetPropertyStoreFromParsingName(w, NULL, GPS_DEFAULT, &IID_IPropertyStore, (void **)&ps))) {
        const PROPERTYKEY *keys[] = { &PKEY_Title, &PKEY_Music_Artist, &PKEY_Music_AlbumTitle, &PKEY_Media_Duration, &PKEY_Music_TrackNumber, &PKEY_Music_PartOfSet };
        size_t at = 0;
        for (int i = 0; i < 6; i++) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            wchar_t buf[1024] = L"";
            if (SUCCEEDED(IPropertyStore_GetValue(ps, keys[i], &pv)) && pv.vt != VT_EMPTY) {
                if (i == 3) {
                    ULONGLONG ticks = 0;
                    if (pv.vt == VT_UI8) ticks = pv.uhVal.QuadPart;
                    _ui64tow_s(ticks / 10000, buf, 1024, 10);
                } else {
                    PropVariantToString(&pv, buf, 1024);
                }
            }
            PropVariantClear(&pv);
            at = put_text(buf, out, cap, at);
        }
        len = (int64_t)at;
        IPropertyStore_Release(ps);
    }
    if (SUCCEEDED(co)) CoUninitialize();
    free(w);
    return len;
}

// Carátula incrustada (o de la carpeta) como `side` x `side` píxeles RGBA. 0 si no hay.
int32_t bloodify_cover(const uint8_t *path, size_t n, uint32_t side, uint8_t *out, size_t cap) {
    if (side == 0 || side > 1024 || cap < (size_t)side * side * 4) return 0;
    wchar_t *w = widen(path, n);
    if (!w) return 0;
    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IShellItemImageFactory *f = NULL;
    HBITMAP bmp = NULL;
    int32_t ok = 0;
    if (SUCCEEDED(SHCreateItemFromParsingName(w, NULL, &IID_IShellItemImageFactory, (void **)&f))) {
        SIZE sz = { (LONG)side, (LONG)side };
        if (SUCCEEDED(IShellItemImageFactory_GetImage(f, sz, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &bmp))) {
            BITMAP bm;
            if (GetObjectW(bmp, sizeof bm, &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
                int bw = bm.bmWidth, bh = bm.bmHeight;
                BITMAPINFO bi = { .bmiHeader = { .biSize = sizeof(BITMAPINFOHEADER), .biWidth = bw, .biHeight = -bh, .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB } };
                uint8_t *px = malloc((size_t)bw * bh * 4);
                HDC dc = GetDC(NULL);
                if (px && GetDIBits(dc, bmp, 0, (UINT)bh, px, &bi, DIB_RGB_COLORS)) {
                    int crop = min(bw, bh), ox = (bw - crop) / 2, oy = (bh - crop) / 2;
                    for (uint32_t y = 0; y < side; y++) for (uint32_t x = 0; x < side; x++) {
                        const uint8_t *s = px + ((size_t)(oy + (int)(y * crop / side)) * bw + ox + (int)(x * crop / side)) * 4;
                        uint8_t *o = out + ((size_t)y * side + x) * 4;
                        o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = 255;
                    }
                    ok = 1;
                }
                ReleaseDC(NULL, dc);
                free(px);
            }
            DeleteObject(bmp);
        }
        IShellItemImageFactory_Release(f);
    }
    if (SUCCEEDED(co)) CoUninitialize();
    free(w);
    return ok;
}

// Diálogo de Windows para elegir una carpeta. Devuelve los bytes escritos, o 0 si se cancela.
int64_t bloodify_pick_folder(uint8_t *out, size_t cap) {
    HRESULT co = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IFileOpenDialog *dlg = NULL;
    IShellItem *item = NULL;
    wchar_t *path = NULL;
    int64_t len = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dlg))) {
        DWORD opts = 0;
        IFileOpenDialog_GetOptions(dlg, &opts);
        IFileOpenDialog_SetOptions(dlg, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        IFileOpenDialog_SetTitle(dlg, L"Elige una carpeta con música");
        if (SUCCEEDED(IFileOpenDialog_Show(dlg, GetActiveWindow())) &&
            SUCCEEDED(IFileOpenDialog_GetResult(dlg, &item)) &&
            SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &path))) {
            int k = WideCharToMultiByte(CP_UTF8, 0, path, -1, (char *)out, (int)min(cap, (size_t)32767), NULL, NULL);
            len = k > 1 ? k - 1 : 0;
        }
        CoTaskMemFree(path);
        if (item) IShellItem_Release(item);
        IFileOpenDialog_Release(dlg);
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return len;
}
