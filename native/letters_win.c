// Letras como triángulos: así se pueden girar, escalar y mover sin límite. GDI da el contorno de
// cada letra, aquí se parte en triángulos una sola vez y cada fotograma solo los coloca.
#include <windows.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define FONTS 14
#define SLOTS 2048
#define CURVE 0.0016f // error máximo de una curva, en tamaños de letra
#define NO_CLIP 0xFFFFFFFFu

// Igual que `ui.engine.TriInst`.
struct tri { float p[3][2]; uint16_t ink[3][4]; uint32_t clip, flags, rest[2]; };
_Static_assert(sizeof(struct tri) == 64, "TriInst mide 64 bytes");

struct part { uint16_t v[3]; uint8_t sharp; };
struct glyph { uint32_t key; bool missing; float advance, box[4]; uint32_t points, parts; float (*at)[2]; struct part *part; };

static const struct { const wchar_t *file, *face; int weight; BYTE italic; } LIST[FONTS] = {
    { L"Anton.ttf", L"Anton", 400, 0 }, { L"Bebas Neue.ttf", L"Bebas Neue", 400, 0 },
    { L"Archivo Black.ttf", L"Archivo Black", 400, 0 }, { L"Alfa Slab One.ttf", L"Alfa Slab One", 400, 0 },
    { L"Playfair Display Italic.ttf", L"Playfair Display", 400, 1 }, { L"Instrument Serif Italic.ttf", L"Instrument Serif", 400, 1 },
    { L"Permanent Marker.ttf", L"Permanent Marker", 400, 0 }, { L"Pacifico.ttf", L"Pacifico", 400, 0 },
    // Las de Windows, para lo que no tengan las de arriba.
    { NULL, L"Impact", 400, 0 }, { NULL, L"Segoe UI Black", 900, 0 }, { NULL, L"Yu Gothic UI", 700, 0 },
    { NULL, L"Microsoft YaHei UI", 700, 0 }, { NULL, L"Malgun Gothic", 700, 0 }, { NULL, L"Segoe UI Symbol", 400, 0 },
};

static HDC g_dc;
static HFONT g_font[FONTS];
static float g_em[FONTS];
static struct glyph *g_glyph[SLOTS];
static unsigned g_count;

static HFONT make(const wchar_t *face, int weight, BYTE italic, int height) {
    return CreateFontW(-height, 0, 0, 0, weight, italic, 0, 0, DEFAULT_CHARSET, OUT_TT_ONLY_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
}

// Abre la fuente a su tamaño de diseño: los contornos salen exactos y sin ajustar a píxeles.
static bool pick(uint32_t f) {
    if (f >= FONTS || (!g_dc && !(g_dc = CreateCompatibleDC(NULL)))) return false;
    if (!g_font[f]) {
        const wchar_t *face = LIST[f].face;
        if (LIST[f].file) {
            wchar_t path[1200];
            DWORD n = GetModuleFileNameW(NULL, path, 1100);
            wchar_t *cut = n && n < 1100 ? wcsrchr(path, L'\\') : NULL;
            if (cut) { wcscpy_s(cut + 1, 9, L"fuentes\\"); wcscat_s(path, 1200, LIST[f].file); }
            if (!cut || !AddFontResourceExW(path, FR_PRIVATE, NULL)) face = L"Impact";
        }
        OUTLINETEXTMETRICW m = { .otmSize = sizeof m };
        HFONT probe = make(face, LIST[f].weight, LIST[f].italic, 1000);
        SelectObject(g_dc, probe);
        UINT em = GetOutlineTextMetricsW(g_dc, sizeof m, &m) ? m.otmEMSquare : 0;
        SelectObject(g_dc, GetStockObject(SYSTEM_FONT));
        DeleteObject(probe);
        if (em < 16 || em > 16384) em = 1000;
        g_font[f] = make(face, LIST[f].weight, LIST[f].italic, (int)em);
        g_em[f] = (float)em;
    }
    return SelectObject(g_dc, g_font[f]) != NULL;
}

// --- Del contorno a los triángulos ---

struct shape { float (*at)[2]; uint16_t *next, *ring; uint32_t n, cap, rings, first[256]; };

static void add(struct shape *s, float x, float y) {
    if (s->n > s->first[s->rings] && s->at[s->n - 1][0] == x && s->at[s->n - 1][1] == y) return;
    if (s->n < s->cap) { s->at[s->n][0] = x; s->at[s->n][1] = y; s->n++; }
}
static float real(FIXED f) { return (float)f.value + (float)f.fract / 65536.0f; }

static void outline(struct shape *s, const uint8_t *data, DWORD size, float em) {
    for (DWORD at = 0; at + sizeof(TTPOLYGONHEADER) <= size && s->rings < 255;) {
        const TTPOLYGONHEADER *h = (const void *)(data + at);
        DWORD end = at + h->cb, c = at + sizeof *h;
        if (h->cb < sizeof *h || end > size) break;
        float x = real(h->pfxStart.x) / em, y = real(h->pfxStart.y) / em;
        add(s, x, y);
        while (c + sizeof(TTPOLYCURVE) <= end) {
            const TTPOLYCURVE *p = (const void *)(data + c);
            for (WORD i = 0; i < p->cpfx; i++) {
                float bx = real(p->apfx[i].x) / em, by = real(p->apfx[i].y) / em;
                if (p->wType == TT_PRIM_LINE) { add(s, x = bx, y = by); continue; }
                if (i + 1 >= p->cpfx) break;
                float ex = real(p->apfx[i + 1].x) / em, ey = real(p->apfx[i + 1].y) / em;
                if (i + 2 < p->cpfx) { ex = (bx + ex) / 2; ey = (by + ey) / 2; }
                float bend = hypotf(x - 2 * bx + ex, y - 2 * by + ey) / 4;
                int steps = (int)ceilf(sqrtf(bend / CURVE));
                steps = steps < 1 ? 1 : steps > 24 ? 24 : steps;
                for (int k = 1; k <= steps; k++) {
                    float t = (float)k / (float)steps, u = 1 - t;
                    add(s, u * u * x + 2 * u * t * bx + t * t * ex, u * u * y + 2 * u * t * by + t * t * ey);
                }
                x = ex; y = ey;
            }
            c += (DWORD)(sizeof(TTPOLYCURVE) + (p->cpfx - 1u) * sizeof(POINTFX));
        }
        uint32_t from = s->first[s->rings];
        if (s->n > from + 1 && s->at[s->n - 1][0] == s->at[from][0] && s->at[s->n - 1][1] == s->at[from][1]) s->n--;
        if (s->n >= from + 3) s->first[++s->rings] = s->n; else s->n = from;
        at = end;
    }
    for (uint32_t r = 0; r < s->rings; r++) for (uint32_t i = s->first[r]; i < s->first[r + 1]; i++) {
        s->next[i] = (uint16_t)(i + 1 == s->first[r + 1] ? s->first[r] : i + 1);
        s->ring[i] = (uint16_t)r;
    }
}

static float turn(const float *a, const float *b, const float *c) { return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]); }
static bool same(const float *a, const float *b) { return a[0] == b[0] && a[1] == b[1]; }
static float area(const struct shape *s, uint32_t r) {
    float sum = 0;
    for (uint32_t i = s->first[r]; i < s->first[r + 1]; i++) { const float *a = s->at[i], *b = s->at[s->next[i]]; sum += a[0] * b[1] - b[0] * a[1]; }
    return sum / 2;
}
static bool holds(const struct shape *s, uint32_t r, const float *p) {
    bool in = false;
    for (uint32_t i = s->first[r]; i < s->first[r + 1]; i++) {
        const float *a = s->at[i], *b = s->at[s->next[i]];
        if ((a[1] > p[1]) != (b[1] > p[1]) && p[0] < (b[0] - a[0]) * (p[1] - a[1]) / (b[1] - a[1]) + a[0]) in = !in;
    }
    return in;
}
static bool crosses(const float *a, const float *b, const float *c, const float *d) {
    if (same(a, c) || same(a, d) || same(b, c) || same(b, d)) return false;
    return (turn(a, b, c) > 0) != (turn(a, b, d) > 0) && (turn(c, d, a) > 0) != (turn(c, d, b) > 0);
}

// Une cada hueco a su contorno con un puente y va cortando esquinas. `path` guarda el recorrido.
static uint32_t cut(const struct shape *s, uint32_t outer, const int *owner, uint16_t *path, struct part *out, uint32_t room) {
    uint32_t n = 0, made = 0;
    for (uint32_t i = s->first[outer]; i < s->first[outer + 1]; i++) path[n++] = (uint16_t)i;
    bool done[256] = { false };
    for (;;) {
        // El hueco que queda más a la izquierda, y la esquina visible más cercana.
        int hole = -1; uint32_t from = 0;
        for (uint32_t r = 0; r < s->rings; r++) if (owner[r] == (int)outer && !done[r]) for (uint32_t i = s->first[r]; i < s->first[r + 1]; i++) if (hole < 0 || s->at[i][0] < s->at[from][0]) { hole = (int)r; from = i; }
        if (hole < 0) break;
        done[hole] = true;
        uint32_t best = n; float close = 1e9f;
        for (uint32_t k = 0; k < n; k++) {
            const float *p = s->at[path[k]], *q = s->at[from];
            float d = hypotf(p[0] - q[0], p[1] - q[1]);
            if (d >= close) continue;
            bool clear = true;
            for (uint32_t j = 0; clear && j < n; j++) clear = !crosses(p, q, s->at[path[j]], s->at[path[(j + 1) % n]]);
            for (uint32_t r = 0; clear && r < s->rings; r++) if (owner[r] == (int)outer && (!done[r] || (int)r == hole)) for (uint32_t i = s->first[r]; clear && i < s->first[r + 1]; i++) clear = !crosses(p, q, s->at[i], s->at[s->next[i]]);
            // Por una esquina repetida hay que entrar por el lado correcto.
            const float *a = s->at[path[(k + n - 1) % n]], *b = s->at[path[(k + 1) % n]];
            bool inside = turn(a, p, b) >= 0 ? turn(a, p, q) >= 0 && turn(p, b, q) >= 0 : turn(a, p, q) >= 0 || turn(p, b, q) >= 0;
            if (clear && inside) { best = k; close = d; }
        }
        if (best == n) continue;
        uint32_t len = s->first[hole + 1] - s->first[hole];
        memmove(path + best + len + 3, path + best + 1, (n - best - 1) * sizeof *path);
        uint32_t i = from;
        for (uint32_t k = 0; k <= len; k++, i = s->next[i]) path[best + 1 + k] = (uint16_t)i;
        path[best + len + 2] = path[best];
        n += len + 2;
    }
    for (uint32_t at = 0, tries = 0; n >= 3 && made < room;) {
        uint32_t i = at % n, p = (i + n - 1) % n, q = (i + 1) % n;
        const float *a = s->at[path[p]], *b = s->at[path[i]], *c = s->at[path[q]];
        float t = turn(a, b, c);
        bool ear = t > 0;
        for (uint32_t k = 0; ear && k < n && n > 3; k++) {
            const float *v = s->at[path[k]];
            if (k == p || k == i || k == q || same(v, a) || same(v, b) || same(v, c)) continue;
            ear = !(turn(a, b, v) >= 0 && turn(b, c, v) >= 0 && turn(c, a, v) >= 0);
        }
        if (!ear && t != 0 && tries++ < n) { at = i + 1; continue; }
        if (t > 0) {
            struct part *o = &out[made++];
            o->sharp = 0;
            for (int k = 0; k < 3; k++) o->v[k] = path[k == 0 ? p : k == 1 ? i : q];
            // Solo se suaviza lo que es borde de la letra; los cortes interiores casan exactos.
            for (int k = 0; k < 3; k++) { uint16_t u = o->v[k], w = o->v[(k + 1) % 3]; if (s->next[u] != w && s->next[w] != u) o->sharp |= (uint8_t)(8 << k); }
        }
        memmove(path + i, path + i + 1, (n - i - 1) * sizeof *path);
        n--; at = i ? i - 1 : 0; tries = 0;
    }
    return made;
}

static void mesh(struct glyph *g, const uint8_t *data, DWORD size, float em) {
    enum { CAP = 6000 };
    struct shape s = { .cap = CAP };
    s.at = malloc(CAP * sizeof *s.at);
    s.next = malloc(CAP * sizeof *s.next);
    s.ring = malloc(CAP * sizeof *s.ring);
    uint16_t *path = malloc((CAP + 1024) * sizeof *path);
    struct part *parts = malloc((CAP + 1024) * sizeof *parts);
    if (s.at && s.next && s.ring && path && parts) {
        outline(&s, data, size, em);
        float big = 0;
        for (uint32_t r = 0; r < s.rings; r++) { float a = area(&s, r); if (fabsf(a) > fabsf(big)) big = a; }
        if (big < 0) { // El exterior, siempre en el mismo sentido.
            for (uint32_t i = 0; i < s.n; i++) s.at[i][0] = -s.at[i][0];
        }
        int owner[256];
        for (uint32_t r = 0; r < s.rings; r++) {
            owner[r] = -1;
            if (area(&s, r) > 0) continue;
            float least = 1e9f;
            for (uint32_t o = 0; o < s.rings; o++) { float a = area(&s, o); if (a > 0 && a < least && holds(&s, o, s.at[s.first[r]])) { least = a; owner[r] = (int)o; } }
        }
        uint32_t made = 0;
        for (uint32_t r = 0; r < s.rings; r++) if (area(&s, r) > 0) made += cut(&s, r, owner, path, parts + made, CAP + 1024 - made);
        if (big < 0) for (uint32_t i = 0; i < s.n; i++) s.at[i][0] = -s.at[i][0];
        g->at = malloc(s.n * sizeof *g->at + 1);
        g->part = malloc(made * sizeof *g->part + 1);
        if (g->at && g->part) { memcpy(g->at, s.at, s.n * sizeof *g->at); memcpy(g->part, parts, made * sizeof *parts); g->points = s.n; g->parts = made; }
    }
    free(s.at); free(s.next); free(s.ring); free(path); free(parts);
    g->box[0] = g->box[1] = 1e9f; g->box[2] = g->box[3] = -1e9f;
    for (uint32_t i = 0; i < g->points; i++) for (int k = 0; k < 2; k++) { g->box[k] = fminf(g->box[k], g->at[i][k]); g->box[k + 2] = fmaxf(g->box[k + 2], g->at[i][k]); }
}

static struct glyph *glyph(uint32_t f, wchar_t c) {
    uint32_t key = f << 16 | c, at = key * 2654435761u >> 21;
    while (g_glyph[at] && g_glyph[at]->key != key) at = (at + 1) % SLOTS;
    if (g_glyph[at]) return g_glyph[at];
    struct glyph *g = g_count < SLOTS / 2 && pick(f) ? calloc(1, sizeof *g) : NULL;
    if (!g) return NULL;
    static const MAT2 SAME = { { 0, 1 }, { 0, 0 }, { 0, 0 }, { 0, 1 } };
    GLYPHMETRICS m = { 0 };
    WORD ix = 0xFFFF;
    g->key = key;
    GetGlyphIndicesW(g_dc, &c, 1, &ix, GGI_MARK_NONEXISTING_GLYPHS);
    g->missing = ix == 0xFFFF;
    DWORD size = g->missing ? GDI_ERROR : GetGlyphOutlineW(g_dc, ix, GGO_NATIVE | GGO_UNHINTED | GGO_GLYPH_INDEX, &m, 0, NULL, &SAME);
    uint8_t *data = size != GDI_ERROR && size ? malloc(size) : NULL;
    if (data && GetGlyphOutlineW(g_dc, ix, GGO_NATIVE | GGO_UNHINTED | GGO_GLYPH_INDEX, &m, size, data, &SAME) != GDI_ERROR) mesh(g, data, size, g_em[f]);
    free(data);
    g->advance = g->missing ? 0 : (float)m.gmCellIncX / g_em[f];
    g_glyph[at] = g;
    g_count++;
    return g;
}

static int widen(const uint8_t *s, size_t n, wchar_t *out, int cap) { return n && n < 1000 ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, out, cap) : 0; }

// Medidas a tamaño 1: ancho, tinta a la izquierda y a la derecha, por encima y por debajo de la
// base, y número de letras. Devuelve cuántas letras no tiene la fuente.
int32_t bloodify_letters_measure(uint32_t font, const uint8_t *s, size_t n, float *out, size_t cap) {
    wchar_t w[256];
    int len = widen(s, n, w, 256), missing = 0;
    float x = 0, box[4] = { 1e9f, 1e9f, -1e9f, -1e9f };
    if (cap < 6) return -1;
    for (int i = 0; i < len; i++) {
        struct glyph *g = glyph(font, w[i]);
        if (!g || g->missing) { missing++; continue; }
        if (g->points) { box[0] = fminf(box[0], x + g->box[0]); box[1] = fminf(box[1], g->box[1]); box[2] = fmaxf(box[2], x + g->box[2]); box[3] = fmaxf(box[3], g->box[3]); }
        x += g->advance;
    }
    if (box[0] > box[2]) { box[0] = box[1] = box[3] = 0; box[2] = x; }
    out[0] = x; out[1] = box[0]; out[2] = box[2]; out[3] = box[3]; out[4] = -box[1]; out[5] = (float)len;
    return missing;
}

static uint16_t half(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    int e = (int)(b >> 23 & 255) - 112;
    return e <= 0 ? 0 : e >= 31 ? 0x7BFF : (uint16_t)(e << 10 | (b >> 13 & 1023));
}

// Añade los triángulos de una palabra. `how`: posición de la base, coseno y seno del giro, tamaño,
// color lineal (r, g, b), opacidad, segundos desde que empieza, retraso entre letras, lo que tarda
// en aparecer cada una, y ancho y alto visibles. Devuelve cuántos hay en total.
// Ensancha un pelo el triángulo para que casen sus cortes: la tarjeta redondea cada uno por su
// cuenta y, justo en la raya, se colaba algún punto del fondo.
static void widen_cuts(float p[3][2]) {
    const float EPS = 0.004f, MOST = 0.3f;
    float n[3][2], q[3][2];
    float way = turn(p[0], p[1], p[2]) < 0 ? -1.0f : 1.0f;
    for (int i = 0; i < 3; i++) {
        float x = p[(i + 1) % 3][0] - p[i][0], y = p[(i + 1) % 3][1] - p[i][1], l = hypotf(x, y);
        if (l < 1e-6f) return;
        n[i][0] = y / l * way; n[i][1] = -x / l * way;
    }
    for (int i = 0; i < 3; i++) {
        const float *a = n[(i + 2) % 3], *b = n[i];
        float k = EPS / fmaxf(1 + a[0] * b[0] + a[1] * b[1], 1e-6f), x = (a[0] + b[0]) * k, y = (a[1] + b[1]) * k, l = hypotf(x, y);
        if (l > MOST) { x *= MOST / l; y *= MOST / l; }
        q[i][0] = p[i][0] + x; q[i][1] = p[i][1] + y;
    }
    memcpy(p, q, sizeof q);
}

uint64_t bloodify_letters_put(uint32_t font, const uint8_t *s, size_t n, const float *how, size_t hown, struct tri *out, size_t cap, uint64_t at) {
    wchar_t w[256];
    int len = widen(s, n, w, 256);
    if (hown < 14) return at;
    const float c = how[2], k = how[3], size = how[4];
    float pen = 0;
    for (int i = 0; i < len; i++) {
        struct glyph *g = glyph(font, w[i]);
        if (!g || g->missing) continue;
        float in = (how[9] - (float)i * how[10]) / how[11], a = how[8] * (in < 0 ? 0 : in > 1 ? 1 : in), from = pen;
        pen += g->advance;
        if (a <= 0.002f || !g->parts) continue;
        // Fuera de la vista no se dibuja.
        float mx = (from + (g->box[0] + g->box[2]) / 2) * size, my = -(g->box[1] + g->box[3]) / 2 * size, r = hypotf(g->box[2] - g->box[0], g->box[3] - g->box[1]) / 2 * size;
        float cx = how[0] + mx * c - my * k, cy = how[1] + mx * k + my * c;
        if (cx + r < 0 || cy + r < 0 || cx - r > how[12] || cy - r > how[13]) continue;
        uint16_t ink[4] = { half(how[5] * a), half(how[6] * a), half(how[7] * a), half(a) };
        for (uint32_t j = 0; j < g->parts && at < cap; j++) {
            struct tri *t = &out[at++];
            for (int v = 0; v < 3; v++) {
                const float *p = g->at[g->part[j].v[v]];
                float x = (from + p[0]) * size, y = -p[1] * size;
                t->p[v][0] = how[0] + x * c - y * k;
                t->p[v][1] = how[1] + x * k + y * c;
                memcpy(t->ink[v], ink, sizeof ink);
            }
            widen_cuts(t->p);
            t->clip = NO_CLIP; t->flags = g->part[j].sharp; t->rest[0] = t->rest[1] = 0;
        }
    }
    return at;
}
