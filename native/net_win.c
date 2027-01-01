// BLOODIFY: red y seguridad con lo que trae Windows. WinHTTP hace HTTPS y valida los certificados,
// WIC decodifica las carátulas, BCrypt da el azar y el SHA-256 y DPAPI cifra la sesión guardada.
#include <winsock2.h>
#include <windows.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <dpapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <wincodec.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_BODY (8u * 1024u * 1024u)
#define RELEASE(p) do { if (p) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

typedef struct Job {
    struct Job *next;
    int64_t  id, status, retry_after; // status: código HTTP, o 0 si no hubo respuesta
    uint32_t side;                    // >0: decodificar como imagen de side x side
    wchar_t *method, *url, *headers;
    uint8_t *send;  size_t send_len;
    uint8_t *got;   size_t got_len;
} Job;

// Todo bajo `g_net`. Las órdenes a la API van en serie; las imágenes, en paralelo.
static INIT_ONCE          g_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION   g_net;
static CONDITION_VARIABLE g_work;
static Job               *g_queue[2], *g_done, *g_taken;
static int64_t            g_next_id = 1;
static HINTERNET          g_session;

static wchar_t *widen(const uint8_t *s, size_t n) {
    if (n > 100000) return NULL;
    int need = n ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)s, (int)n, NULL, 0) : 0;
    if (n && need <= 0) return NULL;
    wchar_t *w = calloc((size_t)need + 1, sizeof *w);
    if (w && n) MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, w, need);
    return w;
}

static void job_free(Job *j) {
    if (!j) return;
    free(j->method); free(j->url); free(j->headers); free(j->send); free(j->got); free(j);
}

static void push(Job **q, Job *j) {
    j->next = NULL;
    while (*q) q = &(*q)->next;
    *q = j;
}

static void fetch(Job *j) {
    wchar_t host[256] = L"", path[4096] = L"", extra[4096] = L"";
    URL_COMPONENTS u = { .dwStructSize = sizeof u, .lpszHostName = host, .dwHostNameLength = 256,
        .lpszUrlPath = path, .dwUrlPathLength = 4096, .lpszExtraInfo = extra, .dwExtraInfoLength = 4096 };
    if (!WinHttpCrackUrl(j->url, 0, 0, &u)) return;
    bool secure = u.nScheme == INTERNET_SCHEME_HTTPS;
    // Sin cifrar solo se habla con este mismo equipo (pruebas).
    if (!secure && wcscmp(host, L"127.0.0.1") != 0) return;
    wchar_t whole[8200];
    swprintf_s(whole, 8200, L"%ls%ls", path, extra);
    HINTERNET c = WinHttpConnect(g_session, host, u.nPort, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, j->method, whole, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0) : NULL;
    // El permiso de la cuenta no debe viajar a otro sitio si el servidor redirige.
    DWORD stay = WINHTTP_DISABLE_REDIRECTS;
    if (r && wcsstr(j->headers, L"Authorization:")) WinHttpSetOption(r, WINHTTP_OPTION_DISABLE_FEATURE, &stay, sizeof stay);
    if (r && WinHttpSendRequest(r, *j->headers ? j->headers : WINHTTP_NO_ADDITIONAL_HEADERS, (DWORD)-1L,
            j->send_len ? j->send : WINHTTP_NO_REQUEST_DATA, (DWORD)j->send_len, (DWORD)j->send_len, 0) && WinHttpReceiveResponse(r, NULL)) {
        DWORD code = 0, wait = 0, n = sizeof code;
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &n, NULL);
        n = sizeof wait;
        if (WinHttpQueryHeaders(r, WINHTTP_QUERY_RETRY_AFTER | WINHTTP_QUERY_FLAG_NUMBER, NULL, &wait, &n, NULL)) j->retry_after = wait;
        bool whole_body = false;
        size_t cap = 0;
        for (;;) {
            DWORD avail = 0, got = 0;
            if (!WinHttpQueryDataAvailable(r, &avail)) break;
            if (avail == 0) { whole_body = true; break; }
            if (j->got_len + avail > MAX_BODY) break;
            if (j->got_len + avail > cap) {
                cap = (j->got_len + avail) * 2;
                uint8_t *grown = realloc(j->got, cap);
                if (!grown) break;
                j->got = grown;
            }
            if (!WinHttpReadData(r, j->got + j->got_len, avail, &got)) break;
            j->got_len += got;
        }
        if (whole_body) j->status = code; else j->got_len = 0;
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
}

// Cambia los bytes de un JPEG o PNG por side x side píxeles RGBA, recortando al centro.
static void decode(Job *j) {
    IWICImagingFactory *f = NULL; IWICStream *st = NULL; IWICBitmapDecoder *dec = NULL; IWICBitmapFrameDecode *fr = NULL;
    IWICBitmapScaler *sc = NULL; IWICBitmapClipper *cl = NULL; IWICFormatConverter *cv = NULL;
    UINT w = 0, h = 0, side = j->side;
    size_t need = (size_t)side * side * 4;
    uint8_t *px = malloc(need);
    bool ok = px
        && SUCCEEDED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&f))
        && SUCCEEDED(IWICImagingFactory_CreateStream(f, &st))
        && SUCCEEDED(IWICStream_InitializeFromMemory(st, j->got, (DWORD)j->got_len))
        && SUCCEEDED(IWICImagingFactory_CreateDecoderFromStream(f, (IStream *)st, NULL, WICDecodeMetadataCacheOnDemand, &dec))
        && SUCCEEDED(IWICBitmapDecoder_GetFrame(dec, 0, &fr))
        && SUCCEEDED(IWICBitmapFrameDecode_GetSize(fr, &w, &h)) && w > 0 && h > 0 && w <= 8192 && h <= 8192;
    if (ok) {
        UINT m = w < h ? w : h;
        WICRect box = { (INT)((w - m) / 2), (INT)((h - m) / 2), (INT)m, (INT)m };
        ok = SUCCEEDED(IWICImagingFactory_CreateBitmapClipper(f, &cl))
            && SUCCEEDED(IWICBitmapClipper_Initialize(cl, (IWICBitmapSource *)fr, &box))
            && SUCCEEDED(IWICImagingFactory_CreateBitmapScaler(f, &sc))
            && SUCCEEDED(IWICBitmapScaler_Initialize(sc, (IWICBitmapSource *)cl, side, side, WICBitmapInterpolationModeFant))
            && SUCCEEDED(IWICImagingFactory_CreateFormatConverter(f, &cv))
            && SUCCEEDED(IWICFormatConverter_Initialize(cv, (IWICBitmapSource *)sc, &GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))
            && SUCCEEDED(IWICFormatConverter_CopyPixels(cv, NULL, side * 4, (UINT)need, px));
    }
    RELEASE(cv); RELEASE(sc); RELEASE(cl); RELEASE(fr); RELEASE(dec); RELEASE(st); RELEASE(f);
    free(j->got);
    j->got = ok ? px : NULL;
    j->got_len = ok ? need : 0;
    if (!ok) { free(px); j->status = 0; }
}

static DWORD WINAPI worker(void *arg) {
    int lane = (int)(intptr_t)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    for (;;) {
        EnterCriticalSection(&g_net);
        while (!g_queue[lane]) SleepConditionVariableCS(&g_work, &g_net, INFINITE);
        Job *j = g_queue[lane];
        g_queue[lane] = j->next;
        LeaveCriticalSection(&g_net);
        fetch(j);
        if (j->side && j->status == 200) decode(j);
        EnterCriticalSection(&g_net);
        push(&g_done, j);
        LeaveCriticalSection(&g_net);
    }
}

static BOOL CALLBACK start_once(INIT_ONCE *o, void *p, void **c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_net);
    InitializeConditionVariable(&g_work);
    g_session = WinHttpOpen(L"Bloodify/0.2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!g_session) return FALSE;
    WinHttpSetTimeouts(g_session, 8000, 8000, 10000, 15000);
    DWORD gz = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(g_session, WINHTTP_OPTION_DECOMPRESSION, &gz, sizeof gz);
    for (int i = 0; i < 4; i++) {
        HANDLE t = CreateThread(NULL, 0, worker, (void *)(intptr_t)(i ? 1 : 0), 0, NULL);
        if (!t && i == 0) return FALSE;
        if (t) CloseHandle(t);
    }
    return TRUE;
}
static bool ready(void) { return InitOnceExecuteOnce(&g_once, start_once, NULL, NULL); }

// Encola una petición. Devuelve su número, o -1.
int64_t bloodify_net_start(const uint8_t *method, size_t mn, const uint8_t *url, size_t un, const uint8_t *head, size_t hn, const uint8_t *body, size_t bn, uint32_t side) {
    if (side > 640 || bn > MAX_BODY || !ready()) return -1;
    Job *j = calloc(1, sizeof *j);
    if (!j) return -1;
    j->side = side;
    j->method = widen(method, mn);
    j->url = widen(url, un);
    j->headers = widen(head, hn);
    j->send = malloc(bn ? bn : 1);
    if (!j->method || !j->url || !j->headers || !j->send) { job_free(j); return -1; }
    if (bn) memcpy(j->send, body, bn);
    j->send_len = bn;
    EnterCriticalSection(&g_net);
    int64_t id = j->id = g_next_id++;
    push(&g_queue[side ? 1 : 0], j);
    LeaveCriticalSection(&g_net);
    WakeAllConditionVariable(&g_work);
    return id;
}

// Siguiente respuesta: info = número, estado, segundos de espera. Devuelve su tamaño, o -1 si no hay.
int64_t bloodify_net_next(int64_t *info, size_t n) {
    if (n < 3 || !ready()) return -1;
    EnterCriticalSection(&g_net);
    Job *old = g_taken, *j = g_done;
    g_taken = j;
    if (j) g_done = j->next;
    LeaveCriticalSection(&g_net);
    job_free(old);
    if (!j) return -1;
    info[0] = j->id; info[1] = j->status; info[2] = j->retry_after;
    return (int64_t)j->got_len;
}

// Copia el contenido de la última respuesta que dio `next`.
int64_t bloodify_net_take(uint8_t *out, size_t cap) {
    if (!g_taken || g_taken->got_len > cap) return -1;
    if (g_taken->got_len) memcpy(out, g_taken->got, g_taken->got_len);
    return (int64_t)g_taken->got_len;
}

// --- Vuelta del navegador tras autorizar la cuenta ---
static volatile LONG   g_login = 0;      // 0 nada, 1 esperando, 2 recibido, 3 falló
static volatile LONG   g_login_stop = 0;
static char            g_login_query[4096];

static DWORD WINAPI login_thread(void *arg) {
    SOCKET l = (SOCKET)(uintptr_t)arg;
    LONG result = 3;
    ULONGLONG until = GetTickCount64() + 300000;
    while (result == 3 && !g_login_stop && GetTickCount64() < until) {
        fd_set rd; FD_ZERO(&rd); FD_SET(l, &rd);
        struct timeval tv = { 0, 250000 };
        if (select(0, &rd, NULL, NULL, &tv) <= 0) continue;
        SOCKET s = accept(l, NULL, NULL);
        if (s == INVALID_SOCKET) continue;
        DWORD ms = 3000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&ms, sizeof ms);
        char req[8192]; int have = 0;
        while (have < (int)sizeof req - 1) {
            int k = recv(s, req + have, (int)sizeof req - 1 - have, 0);
            if (k <= 0) break;
            have += k; req[have] = 0;
            if (strstr(req, "\r\n\r\n")) break;
        }
        req[have > 0 ? have : 0] = 0;
        const char *want = "GET /callback?";
        char *end = strncmp(req, want, strlen(want)) == 0 ? strchr(req + strlen(want), ' ') : NULL;
        bool ok = end && end - (req + strlen(want)) < (ptrdiff_t)sizeof g_login_query;
        if (ok) {
            size_t k = (size_t)(end - (req + strlen(want)));
            memcpy(g_login_query, req + strlen(want), k);
            g_login_query[k] = 0;
            result = 2;
        }
        const char *page = ok
            ? "<!doctype html><meta charset=utf-8><title>BLOODIFY</title><body style='background:#121212;color:#fff;font:20px sans-serif;text-align:center;padding-top:20vh'><h1>BLOODIFY</h1><p>Ya puedes cerrar esta pesta\xC3\xB1""a y volver a la app."
            : "No encontrado";
        char head[256];
        int hn = snprintf(head, sizeof head, "HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n", ok ? "200 OK" : "404 Not Found", strlen(page));
        send(s, head, hn, 0);
        send(s, page, (int)strlen(page), 0);
        shutdown(s, SD_SEND);
        closesocket(s);
    }
    closesocket(l);
    InterlockedExchange(&g_login, result);
    return 0;
}

// Escucha solo en este equipo hasta que vuelva el navegador, cinco minutos como mucho.
int32_t bloodify_login_listen(uint32_t port) {
    if (g_login == 1) return 0;
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return -1;
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (l == INVALID_SOCKET) return -1;
    BOOL alone = TRUE;
    setsockopt(l, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&alone, sizeof alone);
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(l, (struct sockaddr *)&at, sizeof at) != 0 || listen(l, 4) != 0) { closesocket(l); return -1; }
    g_login_stop = 0;
    g_login = 1;
    HANDLE t = CreateThread(NULL, 0, login_thread, (void *)(uintptr_t)l, 0, NULL);
    if (!t) { closesocket(l); g_login = 0; return -1; }
    CloseHandle(t);
    return 0;
}
void bloodify_login_cancel(void) { g_login_stop = 1; }

// -1 sin novedad, -2 no llegó, o el tamaño de la respuesta escrita en `out`.
int64_t bloodify_login_result(uint8_t *out, size_t cap) {
    if (InterlockedCompareExchange(&g_login, 0, 3) == 3) return -2;
    if (g_login != 2) return -1;
    size_t n = strlen(g_login_query);
    if (n > cap) n = 0;
    memcpy(out, g_login_query, n);
    SecureZeroMemory(g_login_query, sizeof g_login_query);
    g_login = 0;
    return (int64_t)n;
}

int32_t bloodify_random(uint8_t *out, size_t n) {
    return BCRYPT_SUCCESS(BCryptGenRandom(NULL, out, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG)) ? 0 : -1;
}
int32_t bloodify_sha256(const uint8_t *in, size_t n, uint8_t *out, size_t cap) {
    if (cap != 32) return -1;
    return BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, (PUCHAR)in, (ULONG)n, out, 32)) ? 0 : -1;
}

static int64_t dpapi(bool lock, const uint8_t *in, size_t n, uint8_t *out, size_t cap) {
    DATA_BLOB a = { (DWORD)n, (BYTE *)in }, b = { 0 };
    BOOL ok = lock ? CryptProtectData(&a, L"BLOODIFY", NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &b)
                   : CryptUnprotectData(&a, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &b);
    if (!ok) return -1;
    int64_t len = b.cbData <= cap ? (int64_t)b.cbData : -1;
    if (len > 0) memcpy(out, b.pbData, b.cbData);
    SecureZeroMemory(b.pbData, b.cbData);
    LocalFree(b.pbData);
    return len;
}
int64_t bloodify_protect(const uint8_t *in, size_t n, uint8_t *out, size_t cap) { return dpapi(true, in, n, out, cap); }
int64_t bloodify_unprotect(const uint8_t *in, size_t n, uint8_t *out, size_t cap) { return dpapi(false, in, n, out, cap); }

// Abre una página segura en el navegador, o la app oficial de Spotify.
int32_t bloodify_open_url(const uint8_t *url, size_t n) {
    wchar_t *w = widen(url, n);
    if (!w) return -1;
    bool safe = wcsncmp(w, L"https://", 8) == 0 || wcsncmp(w, L"spotify:", 8) == 0;
    INT_PTR r = safe ? (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) : 0;
    free(w);
    return r > 32 ? 0 : -1;
}

uint32_t bloodify_hour(void) { SYSTEMTIME t; GetLocalTime(&t); return t.wHour; }
