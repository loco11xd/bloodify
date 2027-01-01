// El reproductor de Spotify: Soloist, el programa oficial de Spotify sin interfaz ni navegador.
// Aquí se arranca oculto, se lee lo que escribe y se cierra con BLOODIFY.
#include <windows.h>
#include <shellapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EVENTS 32
#define EVENT_LEN 400

static INIT_ONCE        g_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION g_lock;
static char             g_events[EVENTS][EVENT_LEN];
static unsigned         g_first, g_count, g_run;
static HANDLE           g_job, g_player, g_setup;

struct reader { HANDLE pipe; unsigned run; };

static BOOL CALLBACK once(INIT_ONCE *o, void *p, void **c) { (void)o; (void)p; (void)c; InitializeCriticalSection(&g_lock); return TRUE; }

// `run` descarta lo que quede por leer de un arranque anterior.
static void add_event(unsigned run, const char *s, size_t n) {
    if (n >= EVENT_LEN) n = EVENT_LEN - 1;
    EnterCriticalSection(&g_lock);
    if (run == g_run && g_count < EVENTS) {
        char *to = g_events[(g_first + g_count++) % EVENTS];
        memcpy(to, s, n);
        to[n] = 0;
    }
    LeaveCriticalSection(&g_lock);
}

static DWORD WINAPI read_lines(void *arg) {
    struct reader r = *(struct reader *)arg;
    free(arg);
    char line[EVENT_LEN], buf[512];
    size_t n = 0;
    DWORD got;
    while (ReadFile(r.pipe, buf, sizeof buf, &got, NULL) && got) {
        for (DWORD i = 0; i < got; i++) {
            if (buf[i] == '\n') { add_event(r.run, line, n); n = 0; }
            else if (buf[i] != '\r' && n < sizeof line) line[n++] = buf[i];
        }
    }
    CloseHandle(r.pipe);
    return 0;
}

static bool widen_dir(const uint8_t *s, size_t n, wchar_t *out, int cap) {
    int w = n && n < 900 ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)s, (int)n, out, cap - 1) : 0;
    if (w <= 0) return false;
    out[w] = 0;
    for (wchar_t *p = out; *p; p++) if (*p == L'/') *p = L'\\';
    return true;
}

static bool exists(const wchar_t *dir, const wchar_t *name) {
    wchar_t path[1200];
    swprintf_s(path, 1200, L"%ls\\%ls", dir, name);
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

void bloodify_player_stop(void) {
    InitOnceExecuteOnce(&g_once, once, NULL, NULL);
    if (g_job) { TerminateJobObject(g_job, 0); CloseHandle(g_job); g_job = NULL; }
    if (g_player) { WaitForSingleObject(g_player, 2000); CloseHandle(g_player); g_player = NULL; }
    EnterCriticalSection(&g_lock);
    g_run++;
    g_first = g_count = 0;
    LeaveCriticalSection(&g_lock);
}

// 0 si arranca, -1 si falta soloist.exe, -3 si algo falla.
int32_t bloodify_player_start(const uint8_t *where, size_t wn, uint32_t volume) {
    bloodify_player_stop();
    wchar_t dir[1024], exe[1200], cmd[4096];
    if (!widen_dir(where, wn, dir, 1024)) return -3;
    if (!exists(dir, L"soloist.exe")) return -1;
    swprintf_s(exe, 1200, L"%ls\\soloist.exe", dir);
    swprintf_s(cmd, 4096, L"\"%ls\" --device-name BLOODIFY --data-dir \"%ls\\datos\" --cache-dir \"%ls\\cache\" --cache-size 500 --initial-volume %u", exe, dir, dir, volume > 100 ? 100 : volume);

    SECURITY_ATTRIBUTES share = { .nLength = sizeof share, .bInheritHandle = TRUE };
    HANDLE in = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &share, OPEN_EXISTING, 0, NULL), out = NULL, from = NULL;
    struct reader *r = malloc(sizeof *r);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim = { .BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE };
    PROCESS_INFORMATION pi = { 0 };
    // El grupo de procesos lo cierra aunque BLOODIFY termine de golpe.
    g_job = CreateJobObjectW(NULL, NULL);
    bool ok = r && in != INVALID_HANDLE_VALUE && CreatePipe(&from, &out, &share, 0) && SetHandleInformation(from, HANDLE_FLAG_INHERIT, 0)
        && g_job && SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &lim, sizeof lim);
    // Solo hereda estos dos canales, nada más de BLOODIFY.
    HANDLE given[2] = { in, out };
    SIZE_T size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    LPPROC_THREAD_ATTRIBUTE_LIST list = malloc(size);
    STARTUPINFOEXW si = { .StartupInfo = { .cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdInput = in, .hStdOutput = out, .hStdError = out }, .lpAttributeList = list };
    bool listed = ok && list && InitializeProcThreadAttributeList(list, 1, 0, &size);
    ok = listed && UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, given, sizeof given, NULL, NULL)
        && CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, NULL, dir, &si.StartupInfo, &pi);
    if (listed) DeleteProcThreadAttributeList(list);
    free(list);
    if (ok && !AssignProcessToJobObject(g_job, pi.hProcess)) { TerminateProcess(pi.hProcess, 1); ok = false; }
    if (ok) {
        *r = (struct reader){ from, g_run };
        HANDLE t = CreateThread(NULL, 0, read_lines, r, 0, NULL);
        if (t) { CloseHandle(t); r = NULL; from = NULL; } else ok = false;
    }
    if (pi.hThread) { ResumeThread(pi.hThread); CloseHandle(pi.hThread); }
    g_player = pi.hProcess;
    if (in != INVALID_HANDLE_VALUE) CloseHandle(in);
    if (out) CloseHandle(out);
    if (from) CloseHandle(from);
    free(r);
    if (!ok) { bloodify_player_stop(); return -3; }
    return 0;
}

// Abre la consola del propio Soloist para pegar la clave: así nunca pasa por BLOODIFY.
int32_t bloodify_player_key(const uint8_t *where, size_t wn) {
    wchar_t dir[1024], exe[1200], cmd[3000];
    if (g_setup) return 0;
    if (!widen_dir(where, wn, dir, 1024) || !exists(dir, L"soloist.exe")) return -1;
    swprintf_s(exe, 1200, L"%ls\\soloist.exe", dir);
    swprintf_s(cmd, 3000, L"\"%ls\" setup-api-key --data-dir \"%ls\\datos\"", exe, dir);
    STARTUPINFOW si = { .cb = sizeof si, .lpTitle = (wchar_t[]){ L"Pega aquí la clave de Soloist y pulsa Intro" } };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NEW_CONSOLE, NULL, dir, &si, &pi)) return -1;
    CloseHandle(pi.hThread);
    g_setup = pi.hProcess;
    return 0;
}

int32_t bloodify_player_folder(const uint8_t *where, size_t wn) {
    wchar_t dir[1024];
    if (!widen_dir(where, wn, dir, 1024)) return -1;
    CreateDirectoryW(dir, NULL);
    return (INT_PTR)ShellExecuteW(NULL, L"explore", dir, NULL, NULL, SW_SHOWNORMAL) > 32 ? 0 : -1;
}

// Si `*h` ha terminado, lo suelta y apunta "<qué> <código>".
static void check_end(HANDLE *h, const char *what) {
    if (!*h || WaitForSingleObject(*h, 0) != WAIT_OBJECT_0) return;
    DWORD code = 1;
    char s[40];
    GetExitCodeProcess(*h, &code);
    CloseHandle(*h);
    *h = NULL;
    add_event(g_run, s, (size_t)snprintf(s, sizeof s, "%s %lu", what, code));
}

// Siguiente línea o aviso, o -1.
int64_t bloodify_player_event(uint8_t *out, size_t cap) {
    InitOnceExecuteOnce(&g_once, once, NULL, NULL);
    check_end(&g_player, "salida");
    check_end(&g_setup, "clave");
    int64_t n = -1;
    EnterCriticalSection(&g_lock);
    if (g_count) {
        const char *s = g_events[g_first];
        size_t len = strlen(s);
        if (len > cap) len = cap;
        memcpy(out, s, len);
        n = (int64_t)len;
        g_first = (g_first + 1) % EVENTS;
        g_count--;
    }
    LeaveCriticalSection(&g_lock);
    return n;
}
