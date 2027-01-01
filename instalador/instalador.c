// Instalador y desinstalador de BLOODIFY. Instala solo para este usuario, sin pedir permisos de
// administrador. El mismo programa, copiado junto a BLOODIFY, sirve para desinstalarla.
//
//   /silencio          sin ventanas; el resultado es el código de salida
//   /carpeta RUTA      instala en otra carpeta
//   /sin-escritorio    sin acceso directo en el escritorio
//   /desinstalar       quita BLOODIFY de la carpeta donde está este programa
#include <windows.h>
#include <commctrl.h>
#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <wchar.h>

#define NAME L"BLOODIFY"
#define KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\BLOODIFY"
#define LEN 1024
#define REMOVER L"desinstalar.exe"

enum { DONE = 0, CANCELLED = 1, FAILED = 2, IN_USE = 3 };

#define FONTS L"fuentes"
static const struct { int id; const wchar_t *name; } FILES[] = {
    { 101, L"BLOODIFY.exe" }, { 102, L"bloodify.ico" }, { 103, L"AVISOS.txt" },
    { 104, L"fuentes\\Anton.ttf" }, { 105, L"fuentes\\Bebas Neue.ttf" }, { 106, L"fuentes\\Archivo Black.ttf" },
    { 107, L"fuentes\\Alfa Slab One.ttf" }, { 108, L"fuentes\\Playfair Display Italic.ttf" }, { 109, L"fuentes\\Instrument Serif Italic.ttf" },
    { 110, L"fuentes\\Permanent Marker.ttf" }, { 111, L"fuentes\\Pacifico.ttf" },
};
#define FILE_COUNT (sizeof FILES / sizeof *FILES)

static bool g_silent;

static bool join(wchar_t *out, const wchar_t *dir, const wchar_t *name) {
    size_t a = wcslen(dir), b = wcslen(name);
    if (a + b + 2 > LEN) return false;
    wmemmove(out, dir, a);
    out[a] = L'\\';
    wmemcpy(out + a + 1, name, b + 1);
    return true;
}

static bool known(REFKNOWNFOLDERID id, const wchar_t *name, wchar_t *out) {
    PWSTR dir = NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, NULL, &dir)) && join(out, dir, name);
    CoTaskMemFree(dir);
    return ok;
}

// Devuelve el botón pulsado. Sin ventanas responde `quiet`.
static int ask(const wchar_t *title, const wchar_t *text, const TASKDIALOG_BUTTON *own, UINT count, TASKDIALOG_COMMON_BUTTON_FLAGS common, const wchar_t *check, BOOL *checked, int quiet) {
    if (g_silent) return quiet;
    TASKDIALOGCONFIG c = {
        .cbSize = sizeof c,
        .hInstance = GetModuleHandleW(NULL),
        .dwFlags = TDF_USE_HICON_MAIN | TDF_ALLOW_DIALOG_CANCELLATION | (checked && *checked ? TDF_VERIFICATION_FLAG_CHECKED : 0),
        .dwCommonButtons = common,
        .pszWindowTitle = NAME,
        .hMainIcon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1)),
        .pszMainInstruction = title,
        .pszContent = text,
        .cButtons = count,
        .pButtons = own,
        .pszVerificationText = check,
    };
    int button = IDCANCEL;
    return SUCCEEDED(TaskDialogIndirect(&c, &button, NULL, checked)) ? button : IDCANCEL;
}

static int fail(const wchar_t *text) {
    ask(L"No se ha podido completar", text, NULL, 0, TDCBF_CLOSE_BUTTON, NULL, NULL, IDCLOSE);
    return FAILED;
}

// Windows no deja escribir en un programa abierto: así se sabe si BLOODIFY sigue en marcha.
static bool in_use(const wchar_t *dir) {
    wchar_t path[LEN];
    if (!join(path, dir, FILES[0].name)) return false;
    HANDLE f = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (f != INVALID_HANDLE_VALUE) { CloseHandle(f); return false; }
    DWORD e = GetLastError();
    return e == ERROR_SHARING_VIOLATION || e == ERROR_USER_MAPPED_FILE;
}

static bool wait_closed(const wchar_t *dir) {
    while (in_use(dir)) {
        if (ask(L"BLOODIFY está abierta", L"Ciérrala y pulsa Reintentar.", NULL, 0, TDCBF_RETRY_BUTTON | TDCBF_CANCEL_BUTTON, NULL, NULL, IDCANCEL) != IDRETRY) return false;
    }
    return true;
}

// Escribe al lado y luego cambia el nombre: si algo falla, la versión anterior queda entera.
static bool unpack(int id, const wchar_t *path) {
    wchar_t temp[LEN + 8];
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), RT_RCDATA);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    const void *data = g ? LockResource(g) : NULL;
    DWORD size = r ? SizeofResource(NULL, r) : 0, put = 0;
    if (!data || swprintf_s(temp, LEN + 8, L"%ls.nuevo", path) < 0) return false;
    HANDLE f = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = WriteFile(f, data, size, &put, NULL) && put == size;
    CloseHandle(f);
    ok = ok && MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING);
    if (!ok) DeleteFileW(temp);
    return ok;
}

static bool shortcut(const wchar_t *link, const wchar_t *dir) {
    wchar_t exe[LEN], icon[LEN];
    IShellLinkW *s = NULL;
    IPersistFile *f = NULL;
    if (!join(exe, dir, FILES[0].name) || !join(icon, dir, FILES[1].name)) return false;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&s))) return false;
    s->lpVtbl->SetPath(s, exe);
    s->lpVtbl->SetWorkingDirectory(s, dir);
    s->lpVtbl->SetIconLocation(s, icon, 0);
    s->lpVtbl->SetDescription(s, L"Spotify y tu música, sin gastar el equipo");
    bool ok = SUCCEEDED(s->lpVtbl->QueryInterface(s, &IID_IPersistFile, (void **)&f)) && SUCCEEDED(f->lpVtbl->Save(f, link, TRUE));
    if (f) f->lpVtbl->Release(f);
    s->lpVtbl->Release(s);
    return ok;
}

// Un acceso directo del mismo nombre puede ser de otra copia: solo se quita el que lleva a esta.
static void drop_shortcut(const wchar_t *link, const wchar_t *dir) {
    wchar_t exe[LEN], to[LEN] = L"";
    IShellLinkW *s = NULL;
    IPersistFile *f = NULL;
    if (!join(exe, dir, FILES[0].name) || FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&s))) return;
    if (SUCCEEDED(s->lpVtbl->QueryInterface(s, &IID_IPersistFile, (void **)&f))) {
        if (SUCCEEDED(f->lpVtbl->Load(f, link, STGM_READ))) s->lpVtbl->GetPath(s, to, LEN, NULL, SLGP_RAWPATH);
        f->lpVtbl->Release(f);
    }
    s->lpVtbl->Release(s);
    if (_wcsicmp(exe, to) == 0) DeleteFileW(link);
}

static bool set_text(HKEY k, const wchar_t *name, const wchar_t *v) {
    return RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * sizeof *v)) == ERROR_SUCCESS;
}

// La entrada de «Aplicaciones instaladas».
static bool enlist(const wchar_t *dir) {
    wchar_t path[LEN], line[LEN + 32];
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, KEY, 0, NULL, 0, KEY_WRITE, NULL, &k, NULL) != ERROR_SUCCESS) return false;
    bool ok = set_text(k, L"DisplayName", NAME) && set_text(k, L"DisplayVersion", VERSION) && set_text(k, L"Publisher", NAME) && set_text(k, L"InstallLocation", dir);
    ok = ok && join(path, dir, FILES[1].name) && set_text(k, L"DisplayIcon", path) && join(path, dir, REMOVER);
    if (ok) {
        swprintf_s(line, LEN + 32, L"\"%ls\" /desinstalar", path);
        ok = set_text(k, L"UninstallString", line);
        swprintf_s(line, LEN + 32, L"\"%ls\" /desinstalar /silencio", path);
        ok = ok && set_text(k, L"QuietUninstallString", line);
    }
    DWORD one = 1, kb = 0;
    for (size_t i = 0; i < FILE_COUNT; i++) kb += 2 * SizeofResource(NULL, FindResourceW(NULL, MAKEINTRESOURCEW(FILES[i].id), RT_RCDATA)) / 1024;
    RegSetValueExW(k, L"NoModify", 0, REG_DWORD, (const BYTE *)&one, sizeof one);
    RegSetValueExW(k, L"NoRepair", 0, REG_DWORD, (const BYTE *)&one, sizeof one);
    RegSetValueExW(k, L"EstimatedSize", 0, REG_DWORD, (const BYTE *)&kb, sizeof kb);
    RegCloseKey(k);
    return ok;
}

static int install(const wchar_t *dir, BOOL desktop) {
    static const TASKDIALOG_BUTTON go[] = { { IDOK, L"Instalar" } };
    static const TASKDIALOG_BUTTON open[] = { { IDOK, L"Abrir BLOODIFY" } };
    wchar_t self[LEN], path[LEN], link[LEN];
    if (ask(L"Instalar BLOODIFY", L"Spotify y la música de tu equipo en una aplicación ligera, pensada para dejarla abierta mientras juegas.\n\nSe instala solo para tu usuario y no necesita permisos de administrador.", go, 1, TDCBF_CANCEL_BUTTON, L"Crear un acceso directo en el escritorio", &desktop, IDOK) != IDOK) return CANCELLED;
    int made = SHCreateDirectoryExW(NULL, dir, NULL);
    if (made != ERROR_SUCCESS && made != ERROR_ALREADY_EXISTS && made != ERROR_FILE_EXISTS) return fail(L"No se puede crear la carpeta de instalación.");
    if (!wait_closed(dir)) return g_silent ? IN_USE : CANCELLED;
    if (!join(path, dir, FONTS)) return fail(L"La ruta de instalación es demasiado larga.");
    CreateDirectoryW(path, NULL);
    for (size_t i = 0; i < FILE_COUNT; i++) {
        if (!join(path, dir, FILES[i].name) || !unpack(FILES[i].id, path)) return fail(L"No se pueden copiar los archivos. Comprueba que queda espacio en el disco y que el antivirus no lo impide.");
    }
    DWORD n = GetModuleFileNameW(NULL, self, LEN);
    if (!n || n >= LEN || !join(path, dir, REMOVER) || (_wcsicmp(self, path) != 0 && !CopyFileW(self, path, FALSE)) || !enlist(dir)) return fail(L"No se ha podido registrar la instalación en Windows.");
    // Copiado de una descarga, arrastraría su aviso de «archivo de Internet».
    wchar_t mark[LEN + 20];
    swprintf_s(mark, LEN + 20, L"%ls:Zone.Identifier", path);
    DeleteFileW(mark);
    if (!known(&FOLDERID_Programs, NAME L".lnk", link) || !shortcut(link, dir)) return fail(L"No se ha podido crear el acceso directo del menú Inicio.");
    if (desktop && known(&FOLDERID_Desktop, NAME L".lnk", link)) shortcut(link, dir);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    if (ask(L"BLOODIFY está instalada", L"La tienes en el menú Inicio. La primera vez, entra en Ajustes y sigue los pasos para conectar tu cuenta de Spotify Premium.", open, 1, TDCBF_CLOSE_BUTTON, NULL, NULL, IDCLOSE) == IDOK && join(path, dir, FILES[0].name)) ShellExecuteW(NULL, NULL, path, NULL, dir, SW_SHOWNORMAL);
    return DONE;
}

static int uninstall(void) {
    static const TASKDIALOG_BUTTON go[] = { { IDOK, L"Desinstalar" } };
    wchar_t dir[LEN], self[LEN], path[LEN], temp[LEN], away[LEN];
    DWORD n = GetModuleFileNameW(NULL, self, LEN);
    wcscpy_s(dir, LEN, self);
    if (!n || n >= LEN || !PathRemoveFileSpecW(dir) || _wcsicmp(PathFindFileNameW(self), REMOVER) != 0) return fail(L"Desinstala BLOODIFY desde Configuración, en «Aplicaciones instaladas».");
    if (ask(L"¿Desinstalar BLOODIFY?", L"Tu música no se toca.", go, 1, TDCBF_CANCEL_BUTTON, NULL, NULL, IDOK) != IDOK) return CANCELLED;
    if (!wait_closed(dir)) return g_silent ? IN_USE : CANCELLED;
    for (size_t i = 0; i < FILE_COUNT; i++) {
        if (join(path, dir, FILES[i].name) && !DeleteFileW(path) && GetLastError() != ERROR_FILE_NOT_FOUND) return fail(L"No se han podido borrar los archivos de BLOODIFY.");
    }
    if (known(&FOLDERID_Programs, NAME L".lnk", path)) drop_shortcut(path, dir);
    if (known(&FOLDERID_Desktop, NAME L".lnk", path)) drop_shortcut(path, dir);
    RegDeleteTreeW(HKEY_CURRENT_USER, KEY);
    // Un programa abierto no se puede borrar, pero sí mover: acaba entre los temporales de Windows.
    if (GetTempPathW(LEN, temp) && swprintf_s(path, LEN, L"bloodify-%lu.tmp", GetCurrentProcessId()) > 0) {
        PathRemoveBackslashW(temp);
        if (join(away, temp, path)) MoveFileExW(self, away, MOVEFILE_REPLACE_EXISTING);
    }
    SetCurrentDirectoryW(temp);
    if (join(path, dir, FONTS)) RemoveDirectoryW(path);
    RemoveDirectoryW(dir); // Solo si está vacía: lo que haya puesto el usuario se queda.
    ask(L"BLOODIFY se ha desinstalado", L"Tus ajustes, tu sesión y la clave de Soloist siguen en la carpeta «.bloodify» de tu usuario, por si vuelves. Si no los quieres, borra esa carpeta.", NULL, 0, TDCBF_CLOSE_BUTTON, NULL, NULL, IDCLOSE);
    return DONE;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR line, int show) {
    (void)inst; (void)prev; (void)line; (void)show;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    wchar_t dir[LEN];
    bool remove = false, desktop = true, placed = known(&FOLDERID_UserProgramFiles, NAME, dir);
    int argc = 0;
    PWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; i++) {
        if (_wcsicmp(argv[i], L"/silencio") == 0) g_silent = true;
        else if (_wcsicmp(argv[i], L"/desinstalar") == 0) remove = true;
        else if (_wcsicmp(argv[i], L"/sin-escritorio") == 0) desktop = false;
        else if (_wcsicmp(argv[i], L"/carpeta") == 0 && i + 1 < argc) {
            DWORD n = GetFullPathNameW(argv[++i], LEN, dir, NULL);
            placed = n && n < LEN - 32;
        }
    }
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) return FAILED;
    int code = remove ? uninstall() : placed ? install(dir, desktop) : fail(L"La carpeta de instalación no es válida.");
    CoUninitialize();
    return code;
}
