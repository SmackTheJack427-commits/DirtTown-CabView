// Cab View: moves the cab camera from the seat with the player's own keys (Dirt Town Mod Loader code mod).
//
// What the game does (game d92831bb5c11): each frame its camera update puts a seated view at the machine's pose times
// the seat's eye, which the item's [[seat]] eye = [x, y, z] gives and the game keeps in the item's definition as a
// float4 (x, y, z, z) with fov_deg 0x70 bytes after it. The camera event comes just before that update, so moving that
// eye there moves the view in the same frame. Only this game's own view changes: nothing is sent to other players.
//
// Safety: nothing is read or written until you sit in a machine and press one of the keys. The definition is looked
// for once per machine, among the pointers the machine object holds, and is only taken when it matches the camera
// the game drew last frame: its eye as far from the machine as the camera's eye was, and a fov the game would take.
// Every read and write goes through VirtualQuery first (committed, readable / writable, no guard pages).
#include "modloader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static const char* const MOD = "cab_view";
// 2.5: cv_ui.cpp: the menu, and keys from the keyboard or a controller
void cv_init(const MLApi* api); void cv_frame(uintptr_t site); int cv_held(const char* name); int cv_pressed(const char* name);
void cv_chip(const char* name, char* out, int n); int cv_menu_open(void);
static const MLApi* ml = 0;
static volatile uintptr_t g_site = 0;
static SRWLOCK g_lock = SRWLOCK_INIT;

// the camera object (game d92831bb5c11): the machine's place and the eye the camera drew, as doubles, and its fov
enum { CAM_PIVOT = 0x60, CAM_EYE = 0x4C0, CAM_FOV = 0x4E8 };
enum { DEF_EYE = 0x400, DEF_FOV = 0x470 };

static int region(uintptr_t p, size_t n, int write) {
    MEMORY_BASIC_INFORMATION mbi;
    if (p < 0x10000 || p >= 0x7fffffffffffULL || !VirtualQuery((void*)p, &mbi, sizeof mbi)) return 0;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return 0;
    DWORD ok = write ? (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)
                     : (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY);
    if (!(mbi.Protect & ok)) return 0;
    return p + n <= (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
}
static int rd(uintptr_t p, void* out, size_t n) { if (!region(p, n, 0)) return 0; memcpy(out, (const void*)p, n); return 1; }
static int wr(uintptr_t p, const void* in, size_t n) { if (!region(p, n, 1)) return 0; memcpy((void*)p, in, n); return 1; }

// ---- per kind of machine: its definition, its own eye, and where the player put the head
typedef struct Kind { uintptr_t def; float base[4]; float off[3]; float written[3]; int moved; } Kind;
enum { KINDS = 64 };
static Kind g_kinds[KINDS];
static int g_nkinds = 0;
static Kind* g_cur = 0;                 // the kind you sit in now (its eye may be ours)
static uintptr_t g_machine = 0;          // the machine it was found for
static uintptr_t g_failed = 0;           // a machine whose definition was not found: not looked for again
static uintptr_t g_triedKept = 0;        // a machine looked at once for a kept head place
static int g_seatedFrames = 0;           // frames in this seat (the camera needs a few to be the cab's)
static LARGE_INTEGER g_last;
static ULONGLONG g_cardUntil = 0;
static float g_speed = 0.6f, g_reach = 1.5f;
static int g_keep = 1, g_everyView = 1;
static ULONGLONG g_settingsAt = 0;
void cv_settings_changed(void) { g_settingsAt = 0; }

static float setting(const char* name, float def, float lo, float hi) {
    char t[32] = "";
    if (ml->Setting(MOD, name, t, sizeof t) <= 0) return def;
    char* e; double v = strtod(t, &e);
    if (e == t || !isfinite(v)) return def;
    return (float)(v < lo ? lo : v > hi ? hi : v);
}
static void readSettings(void) {
    ULONGLONG now = GetTickCount64();
    if (now - g_settingsAt < 2000 && g_settingsAt) return;
    g_settingsAt = now;
    g_speed = setting("speed", 0.6f, 0.1f, 3.f);
    g_reach = setting("reach", 1.5f, 0.1f, 5.f);
    char t[16] = "";
    ml->Setting(MOD, "keep", t, sizeof t);
    g_keep = !(t[0] == 'f' || t[0] == 'F' || t[0] == '0' || t[0] == 'n' || t[0] == 'N');
    t[0] = 0;
    ml->Setting(MOD, "every view", t, sizeof t);
    g_everyView = !(t[0] == 'f' || t[0] == 'F' || t[0] == '0' || t[0] == 'n' || t[0] == 'N');
}

static int eyeLike(const float e[4]) {
    for (int i = 0; i < 4; ++i) if (!isfinite(e[i]) || fabsf(e[i]) > 20.f) return 0;
    return e[2] == e[3] && (e[0] != 0 || e[1] != 0 || e[2] != 0);
}

// the camera's last eye, as far from the machine as the seat's eye is (the length does not care how it is turned)
static int cameraReach(uintptr_t cam, float* reach, float* fov) {
    double piv[3], eye[3]; float f;
    if (!rd(cam + CAM_PIVOT, piv, sizeof piv) || !rd(cam + CAM_EYE, eye, sizeof eye) || !rd(cam + CAM_FOV, &f, 4)) return 0;
    double dx = eye[0] - piv[0], dy = eye[1] - piv[1], dz = eye[2] - piv[2];
    double r = sqrt(dx * dx + dy * dy + dz * dz);
    if (!isfinite(r) || r > 25 || !isfinite(f) || f < 10 || f > 170) return 0;
    *reach = (float)r; *fov = f;
    return 1;
}

static int matches(uintptr_t def, float reach, float fov, float out[4]) {
    float e[4], f;
    if (!rd(def + DEF_EYE, e, sizeof e) || !rd(def + DEF_FOV, &f, 4) || !eyeLike(e)) return 0;
    (void)fov;
    if (!isfinite(f) || f < 10 || f > 170) return 0;
    float len = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
    if (fabsf(len - reach) > 0.12f) return 0;
    memcpy(out, e, sizeof e);
    return 1;
}

static uintptr_t findDefinition(uintptr_t machine, uintptr_t cam, float eye[4], int* found) {
    float reach, fov;
    *found = 0;
    if (!cameraReach(cam, &reach, &fov)) return 0;
    uintptr_t first[0x100];
    if (!rd(machine, first, sizeof first)) return 0;
    uintptr_t hit = 0;
    #define FOUND(ptr) do { if (!hit) { hit = (ptr); memcpy(eye, e, sizeof e); ++*found; } else if (hit != (ptr)) ++*found; } while (0)
    for (int i = 0; i < 0x100; ++i) {
        uintptr_t p = first[i];
        if (p < 0x10000 || p >= 0x7fffffffffffULL || (p & 7)) continue;
        float e[4];
        if (matches(p, reach, fov, e)) { FOUND(p); continue; }
        uintptr_t second[0x40];
        if (!rd(p, second, sizeof second)) continue;
        for (int j = 0; j < 0x40; ++j) {
            uintptr_t q = second[j];
            if (q < 0x10000 || q >= 0x7fffffffffffULL || (q & 7)) continue;
            if (matches(q, reach, fov, e)) FOUND(q);
        }
    }
    return hit;
}

// the eye the game should use now for a kind
static void apply(Kind* k) {
    if (!k || !k->def) return;
    if (k->off[0] == k->written[0] && k->off[1] == k->written[1] && k->off[2] == k->written[2]) return;
    float now[4];
    if (!rd(k->def + DEF_EYE, now, sizeof now)) { k->def = 0; return; }
    // the eye must still be the one we left there (ours, or the seat's own): otherwise the definition is gone
    float expect[4] = { k->base[0] + k->written[0], k->base[1] + k->written[1], k->base[2] + k->written[2], 0 };
    expect[3] = expect[2];
    if (memcmp(now, expect, sizeof now) != 0) { k->def = 0; return; }
    float e[4] = { k->base[0] + k->off[0], k->base[1] + k->off[1], k->base[2] + k->off[2], 0 };
    e[3] = e[2];
    if (wr(k->def + DEF_EYE, e, sizeof e)) memcpy(k->written, k->off, sizeof k->written);
    else k->def = 0;
}

static void putBack(Kind* k) {
    if (!k) return;
    float keepOff[3]; memcpy(keepOff, k->off, sizeof keepOff);
    k->off[0] = k->off[1] = k->off[2] = 0;
    apply(k);
    if (g_keep) memcpy(k->off, keepOff, sizeof keepOff);
}

static void leave(void) {
    if (g_cur) putBack(g_cur);
    g_cur = 0; g_machine = 0;
}

static Kind* kindFor(uintptr_t def, const float eye[4]) {
    for (int i = 0; i < g_nkinds; ++i)
        if (g_kinds[i].def == def) return &g_kinds[i];
    // a definition seen before but dropped (a new site): take a free slot
    Kind* k = 0;
    if (g_nkinds < KINDS) k = &g_kinds[g_nkinds++];
    else for (int i = 0; i < KINDS; ++i) if (!g_kinds[i].def) { k = &g_kinds[i]; break; }
    if (!k) return 0;
    memset(k, 0, sizeof *k);
    k->def = def;
    memcpy(k->base, eye, sizeof k->base);
    return k;
}

static void OnFrame(uintptr_t site) { g_site = site; }

// ---- a one-time search, on its own thread, when a seat is not found: every float4 (x, y, z, z) in the game's heap
// that is as far from the machine as the camera's eye, and how the machine's pointers reach it. Only reads, with
// ReadProcessMemory (which fails instead of faulting).
typedef struct Diag { uintptr_t machine; float reach, height; char name[64]; } Diag;
static LONG g_diagDone = 0;
static int rpm(uintptr_t p, void* out, size_t n) {
    SIZE_T got = 0;
    return p >= 0x10000 && ReadProcessMemory(GetCurrentProcess(), (const void*)p, out, n, &got) && got == n;
}
enum { HITS = 24 };
static DWORD WINAPI diagThread(void* arg) {
    Diag d = *(Diag*)arg; free(arg);
    uintptr_t hits[HITS]; float hv[HITS][4]; float hf[HITS]; int nh = 0;
    static unsigned char buf[1 << 20];
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t a = 0x10000; size_t scanned = 0; int loose = 0;
    while (a < 0x7fffffff0000ULL && VirtualQuery((void*)a, &mbi, sizeof mbi)) {
        uintptr_t base = (uintptr_t)mbi.BaseAddress, end = base + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && (mbi.Protect & PAGE_READWRITE) &&
            !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) {
            for (uintptr_t p = base; p < end && nh < HITS; p += sizeof buf) {
                size_t n = end - p < sizeof buf ? end - p : sizeof buf;
                if (!rpm(p, buf, n)) continue;
                scanned += n;
                for (size_t o = 0; o + 16 <= n; o += 16) {
                    float* e = (float*)(buf + o);
                    if (e[2] != e[3] || e[2] == 0 || !isfinite(e[0]) || !isfinite(e[1]) || !isfinite(e[2])) continue;
                    if (fabsf(e[0]) > 20 || fabsf(e[1]) > 20 || fabsf(e[2]) > 20 || e[1] < 0.3f) continue;
                    float len = sqrtf(e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
                    if (fabsf(len - d.reach) > 0.08f || fabsf(e[1] - d.height) > 0.3f) continue;
                    ++loose;
                    float f = 0;
                    if (o + 0x74 <= n) memcpy(&f, buf + o + 0x70, 4); else rpm(p + o + 0x70, &f, 4);
                    if (!isfinite(f) || f < 20 || f > 150) continue;
                    hits[nh] = p + o; memcpy(hv[nh], e, 16); hf[nh] = f;
                    if (++nh == HITS) break;
                }
            }
        }
        a = end;
    }
    ml->Log(MOD, "search for %s: %d seat-like values %.3f m from the machine, %.2f m up (%d without a fov after them; %zu MB read)",
            d.name, nh, d.reach, d.height, loose, scanned >> 20);
    // how the machine reaches each: machine -> a (0x1000) -> b (0x800) -> c (0x400), a pointer at or below the hit
    static uintptr_t l0[0x200], l1[0x100], l2[0x80];
    if (!rpm(d.machine, l0, sizeof l0)) { ml->Log(MOD, "search: the machine cannot be read"); return 0; }
    for (int h = 0; h < nh; ++h) {
        uintptr_t t = hits[h]; int shown = 0;
        ml->Log(MOD, "hit %d at %p: %.4f %.4f %.4f %.4f, +0x70 %.3f", h, (void*)t, hv[h][0], hv[h][1], hv[h][2], hv[h][3], hf[h]);
        for (int i = 0; i < 0x200 && shown < 4; ++i) {
            uintptr_t pa = l0[i];
            if (pa < 0x10000 || (pa & 7)) continue;
            if (pa <= t && t - pa < 0x4000) { ml->Log(MOD, "  machine+0x%X -> +0x%llX", i * 8, (unsigned long long)(t - pa)); ++shown; continue; }
            if (!rpm(pa, l1, sizeof l1)) continue;
            for (int j = 0; j < 0x100 && shown < 4; ++j) {
                uintptr_t pb = l1[j];
                if (pb < 0x10000 || (pb & 7)) continue;
                if (pb <= t && t - pb < 0x4000) { ml->Log(MOD, "  machine+0x%X -> +0x%X -> +0x%llX", i * 8, j * 8, (unsigned long long)(t - pb)); ++shown; continue; }
                if (!rpm(pb, l2, sizeof l2)) continue;
                for (int k = 0; k < 0x80 && shown < 4; ++k) {
                    uintptr_t pc = l2[k];
                    if (pc < 0x10000 || (pc & 7)) continue;
                    if (pc <= t && t - pc < 0x4000) { ml->Log(MOD, "  machine+0x%X -> +0x%X -> +0x%X -> +0x%llX", i * 8, j * 8, k * 8, (unsigned long long)(t - pc)); ++shown; }
                }
            }
        }
        if (!shown) ml->Log(MOD, "  not reached from the machine within 3 steps");
    }
    ml->Toast("Cab View: search done, see mods\\modloader.log");
    return 0;
}
static void startDiag(uintptr_t machine, uintptr_t cam, const char* name) {
    if (InterlockedExchange(&g_diagDone, 1)) return;
    float reach, fov;
    if (!cameraReach(cam, &reach, &fov)) { ml->Log(MOD, "search: the camera cannot be read"); return; }
    Diag* d = (Diag*)malloc(sizeof *d);
    if (!d) return;
    double piv[3], eye[3];
    d->height = (rd(cam + CAM_PIVOT, piv, sizeof piv) && rd(cam + CAM_EYE, eye, sizeof eye)) ? (float)(eye[1] - piv[1]) : 1.5f;
    d->machine = machine; d->reach = reach; snprintf(d->name, sizeof d->name, "%s", name);
    HANDLE t = CreateThread(0, 0, diagThread, d, 0, 0);
    if (t) { CloseHandle(t); ml->Toast("Cab View: searching for this seat (a few seconds)"); }
    else free(d);
}

static void OnCamera(uintptr_t cam) {
    LARGE_INTEGER now, freq; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&freq);
    double dt = g_last.QuadPart ? (double)(now.QuadPart - g_last.QuadPart) / (double)freq.QuadPart : 0;
    g_last = now;
    if (dt < 0) dt = 0; if (dt > 0.1) dt = 0.1;

    uintptr_t site = g_site;
    uintptr_t m = site ? ml->Controlled(site) : 0;
    char name[64] = "";
    int seated = m && ml->MachineName(m, name, sizeof name) > 0 && strcmp(name, "walker") != 0;

    AcquireSRWLockExclusive(&g_lock);
    static uintptr_t lastSeat = 0;
    if (!seated || m != g_machine) leave();
    if (m != lastSeat) { lastSeat = m; g_seatedFrames = 0; g_failed = 0; g_triedKept = 0; }
    if (!seated) { ReleaseSRWLockExclusive(&g_lock); return; }
    if (g_seatedFrames < 1000) ++g_seatedFrames;

    const int L = ml->KeyHeld(MOD, "left"), R = ml->KeyHeld(MOD, "right"), F = ml->KeyHeld(MOD, "forward"),
              B = ml->KeyHeld(MOD, "back"), U = ml->KeyHeld(MOD, "up"), D = ml->KeyHeld(MOD, "down");
    const int reset = ml->KeyPressed(MOD, "reset");
    const int any = L || R || F || B || U || D || reset;

    if (!g_cur && m != g_failed) {
        // only look for the seat once you ask for something, or when this kind already has a head place kept
        int kept = 0;
        for (int i = 0; i < g_nkinds && !kept; ++i) kept = g_kinds[i].def && g_keep &&
            (g_kinds[i].off[0] != 0 || g_kinds[i].off[1] != 0 || g_kinds[i].off[2] != 0);
        if (g_seatedFrames > 30 && (any || (kept && m != g_triedKept))) {
            if (!any) g_triedKept = m;
            readSettings();
            float eye[4]; int found = 0;
            uintptr_t def = findDefinition(m, cam, eye, &found);
            if (def && found == 1) {
                // a kind we know: its eye in the definition is ours or the seat's
                Kind* k = 0;
                for (int i = 0; i < g_nkinds; ++i) if (g_kinds[i].def == def) k = &g_kinds[i];
                if (!k) k = kindFor(def, eye);
                if (k) {
                    g_cur = k; g_machine = m;
                    ml->Log(MOD, "%s: seat eye %.3f %.3f %.3f at %p", name, k->base[0], k->base[1], k->base[2], (void*)def);
                }
            } else if (any) {
                g_failed = m;
                ml->Log(MOD, "%s: the seat was not found (%d matches): the view stays where the seat has it", name, found);
                ml->Toast("Cab View: this machine's seat was not found");
                startDiag(m, cam, name);
            }
        }
    }

    Kind* k = g_cur;
    if (k) {
        readSettings();
        if (reset) { k->off[0] = k->off[1] = k->off[2] = 0; ml->Toast("Cab View: back to the seat"); }
        const float s = (float)(g_speed * dt);
        k->off[0] += (L ? s : 0) - (R ? s : 0);       // x is the machine's left
        k->off[1] += (U ? s : 0) - (D ? s : 0);
        k->off[2] += (F ? s : 0) - (B ? s : 0);       // z is forward
        for (int i = 0; i < 3; ++i) { if (k->off[i] > g_reach) k->off[i] = g_reach; if (k->off[i] < -g_reach) k->off[i] = -g_reach; }
        apply(k);
        if (!k->def) { g_cur = 0; g_machine = 0; }
        if (any) g_cardUntil = GetTickCount64() + 2500;
        if (GetTickCount64() < g_cardUntil && g_cur) {
            static char state[96], kl[24], kr[24], kreset[24];
            snprintf(state, sizeof state, "%.2f m left, %.2f m up, %.2f m forward", k->off[0], k->off[1], k->off[2]);
            ml->KeyName(MOD, "left", kl, sizeof kl); ml->KeyName(MOD, "right", kr, sizeof kr);
            ml->KeyName(MOD, "reset", kreset, sizeof kreset);
            MLCard c; memset(&c, 0, sizeof c);
            c.title = "Cab view"; c.state = state; c.keys = 3;
            c.key[0] = kl; c.what[0] = "Left"; c.key[1] = kr; c.what[1] = "Right"; c.key[2] = kreset; c.what[2] = "Back to the seat";
            c.hint = "Keys in mod_configs\\cab_view.ini";
            ml->Card(&c);
        }
    }
    ReleaseSRWLockExclusive(&g_lock);
}


// ---- 1.1: move the camera's own eye. The camera event comes before the game's camera update and the frame event
// (the game's HUD) after it, where the game has its eye for this frame: the offset goes on there, turned with your
// head (+0x4E0 is where you look, in radians). Every frame the game puts the eye back where the seat has it, so
// nothing builds up and letting go of the keys is all it takes to undo.
enum { CAM_YAW = 0x4E0, CAM_HEADING = 0x160 };   // where you look / where the machine faces (radians)
static volatile uintptr_t g_cam = 0;
static volatile LONG g_seq = 0;             // 1 after a camera event, 2 after a frame event
static float g_off[3];                      // left, up, forward (metres, in the machine's seat)
static double g_wroteEye[3];
static int g_wrote = 0, g_checked = 0, g_frameAfterCamera = 0, g_frames = 0;
static uintptr_t g_offMachine = 0;
static ULONGLONG g_cardUntil2 = 0;

// ---- the cab's own axes, from the parts drawn near your head (draw_item: axes float4 x3 at +0, position double x3 at
// +0x40). Most parts of a cab share its body, so the orientation most of them agree on is the cab's; a lever or a
// wheel turned on its own is outvoted.
enum { CANDS = 96 };
typedef struct Axes { float a[3][3]; } Axes;
static Axes g_cand[CANDS];
static volatile LONG g_ncand = 0;
static volatile int g_collect = 0;
static double g_gameEye[3];                 // the game's own eye this frame, before ours
static Axes g_cab; static int g_cabOk = 0;  // the last agreed cab axes
static int g_layout = -1;                   // 0: the float4s are the axes; 1: they are the rows (axes = columns)
static int g_drawItem = 0;
static int g_loggedAxes = 0;

static void OnDrawItem(uintptr_t object, uint8_t* item) {
    (void)object;
    if (!g_collect) return;
    double p[3]; memcpy(p, item + 0x40, sizeof p);
    double dx = p[0] - g_gameEye[0], dy = p[1] - g_gameEye[1], dz = p[2] - g_gameEye[2];
    if (dx * dx + dy * dy + dz * dz > 9.0) return;           // within 3 m of your head
    LONG i = InterlockedIncrement(&g_ncand) - 1;
    if (i >= CANDS) return;
    for (int r = 0; r < 3; ++r) memcpy(g_cand[i].a[r], item + 16 * r, 12);
}

static int unitish(const float v[3]) { float l = v[0] * v[0] + v[1] * v[1] + v[2] * v[2]; return isfinite(l) && fabsf(l - 1) < 0.05f; }
static float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// the most agreed orientation among this frame's parts (rotation only; scaled or odd parts are left out)
static int agreeAxes(Axes* out) {
    LONG n = g_ncand; if (n > CANDS) n = CANDS;
    int best = -1, bestVotes = 0;
    for (int i = 0; i < n; ++i) {
        const Axes* c = &g_cand[i];
        if (!unitish(c->a[0]) || !unitish(c->a[1]) || !unitish(c->a[2]) || fabsf(dot3(c->a[0], c->a[1])) > 0.02f) continue;
        int votes = 0;
        for (int j = 0; j < n; ++j)
            if (dot3(c->a[1], g_cand[j].a[1]) > 0.999f && dot3(c->a[2], g_cand[j].a[2]) > 0.999f) ++votes;
        if (votes > bestVotes) { bestVotes = votes; best = i; }
    }
    if (best < 0 || bestVotes < 3) return 0;
    *out = g_cand[best];
    return bestVotes;
}

// a reading of the parts' 3x3: 0 = its float4s as vectors, 1 = its columns as vectors
static void vecs(const Axes* a, int reading, float v[3][3]) {
    for (int i = 0; i < 3; ++i) for (int k = 0; k < 3; ++k) v[i][k] = reading ? a->a[k][i] : a->a[i][k];
}
// which vector is up and which forward, with their signs, settled on the first key press (you face ahead then)
typedef struct Perm { int up, upSign, fwd, fwdSign, ok; } Perm;
static Perm g_perm[2];
static Perm settle(const float v[3][3], const float look[3]) {
    Perm p = { 0, 1, 0, 1, 1 };
    float best = -1;
    for (int i = 0; i < 3; ++i) if (fabsf(v[i][1]) > best) { best = fabsf(v[i][1]); p.up = i; }
    p.upSign = v[p.up][1] >= 0 ? 1 : -1;
    best = -1;
    for (int i = 0; i < 3; ++i) {
        if (i == p.up) continue;
        float d = v[i][0] * look[0] + v[i][2] * look[2];
        if (fabsf(d) > best) { best = fabsf(d); p.fwd = i; p.fwdSign = d >= 0 ? 1 : -1; }
    }
    return p;
}
static void cabFrame(const float v[3][3], const Perm* p, float L[3], float U[3], float F[3]) {
    for (int k = 0; k < 3; ++k) { U[k] = p->upSign * v[p->up][k]; F[k] = p->fwdSign * v[p->fwd][k]; }
    // x is left, y up, z forward: left = up x forward
    L[0] = U[1] * F[2] - U[2] * F[1]; L[1] = U[2] * F[0] - U[0] * F[2]; L[2] = U[0] * F[1] - U[1] * F[0];
}
// which reading turns with the cab: the game's own eye, seen from the machine's centre, is fixed in the cab, so its
// direction on the ground keeps the same angle to the right reading's forward as the machine turns
static double g_ref0[2];                    // angle of each reading's forward minus the eye's, when settled
static double g_eyeAng0;                    // the eye's angle then
static int g_reading = 0, g_readingSure = 0;
static double angOf(double x, double z) { return atan2(x, z); }
static double wrapPi(double a) { while (a > 3.14159265) a -= 6.2831853; while (a < -3.14159265) a += 6.2831853; return a; }

// ---- 1.5: the cab's own direction on the ground. The camera keeps the machine's centre (+0x60) and a second point
// of the machine (+0xE0) that does not move when you turn your head; the line between them turns only with the
// machine. When that line is too short (some machines have both at one place) the game's own eye is used instead.
// 1.8: the cab's direction from the game's own eye, which sits on the cab's body. The game turns your head about a
// neck 0.089 m behind the eye (the two dozer snapshots: a 90 degree look to the left moved the eye 0.126 m, where a
// 0.089 m neck predicts 0.126 m and the same direction), so the neck point, eye - 0.089 x where you look, stays fixed
// in the cab however you look around. Its direction from the machine's centre turns only with the cab. When the neck
// is too close above the centre, the line to the machine's second point (+0xE0) is used instead.
enum { CAM_POINT2 = 0xE0 };
#define NECK 0.089
static int cabRef(uintptr_t cam, double f[2], int* which) {
    double a[3], b[3], e[3]; float yaw, pitch = 0;
    if (!rd(cam + CAM_PIVOT, a, sizeof a)) return 0;
    if (!rd(cam + 0x4E4, &pitch, 4) || !isfinite(pitch) || fabsf(pitch) > 1.6f) pitch = 0;
    if (rd(cam + CAM_EYE, e, sizeof e) && rd(cam + CAM_YAW, &yaw, 4) && isfinite(yaw)) {
        const double h = NECK * cos(pitch);              // looking up or down brings the eye back over the neck
        const double nx = e[0] - h * sin(yaw) - a[0], nz = e[2] + h * cos(yaw) - a[2];
        const double l = sqrt(nx * nx + nz * nz);
        if (isfinite(l) && l > 0.25 && l < 30) { f[0] = nx / l; f[1] = nz / l; *which = 1; return 1; }
    }
    if (rd(cam + CAM_POINT2, b, sizeof b)) {
        double x = b[0] - a[0], z = b[2] - a[2], l = sqrt(x * x + z * z);
        if (isfinite(l) && l > 0.3 && l < 30) { f[0] = x / l; f[1] = z / l; *which = 2; return 1; }
    }
    return 0;
}
// ---- search for the machine's own pose: where its object holds its position (the camera's centre) and what lies
// around it, written at three headings so the orientation can be read from it
static int g_poseDumps = 0; static double g_poseAng[3];
static void poseDump(uintptr_t m, uintptr_t cam, const char* name, double ang) {
    double piv[3];
    if (!rd(cam + CAM_PIVOT, piv, sizeof piv)) return;
    static unsigned char buf[0x6000];
    size_t n = sizeof buf;
    while (n && !rd(m, buf, n)) n -= 0x400;
    if (!n) return;
    ml->Log(MOD, "POSE %d %s heading %.1f deg, centre %.4f %.4f %.4f, object %zu bytes", g_poseDumps + 1, name, ang * 57.2958, piv[0], piv[1], piv[2], n);
    int shown = 0;
    for (size_t o = 0; o + 24 <= n && shown < 6; o += 4) {
        double d[3]; float f[3];
        memcpy(d, buf + o, 24); memcpy(f, buf + o, 12);
        int dm = (o % 8 == 0) && fabs(d[0] - piv[0]) < 0.05 && fabs(d[1] - piv[1]) < 0.05 && fabs(d[2] - piv[2]) < 0.05;
        int fm = fabsf(f[0] - (float)piv[0]) < 0.05f && fabsf(f[1] - (float)piv[1]) < 0.05f && fabsf(f[2] - (float)piv[2]) < 0.05f;
        if (!dm && !fm) continue;
        ++shown;
        ml->Log(MOD, "P%d at +0x%zX (%s)", g_poseDumps + 1, o, dm ? "doubles" : "floats");
        char line[600];
        for (size_t q = (o >= 0x60 ? o - 0x60 : 0) & ~(size_t)0x1F; q < o + 0xA0 && q + 0x20 <= n; q += 0x20) {
            int k = snprintf(line, sizeof line, "P%d +0x%zX:", g_poseDumps + 1, q);
            for (int j = 0; j < 8; ++j) { float v; memcpy(&v, buf + q + 4 * j, 4);
                k += (isfinite(v) && fabsf(v) < 1e7f) ? snprintf(line + k, sizeof line - k, " %.5g", v) : snprintf(line + k, sizeof line - k, " x"); }
            k += snprintf(line + k, sizeof line - k, " |");
            for (int j = 0; j < 4; ++j) { double v; memcpy(&v, buf + q + 8 * j, 8);
                k += (isfinite(v) && fabs(v) < 1e7 && fabs(v) > 1e-6) ? snprintf(line + k, sizeof line - k, " %.6g", v) : snprintf(line + k, sizeof line - k, " -"); }
            ml->Log(MOD, "%s", line);
        }
    }
    if (!shown) ml->Log(MOD, "P%d: the centre is not in the first %zu bytes", g_poseDumps + 1, n);
    g_poseAng[g_poseDumps++] = ang;
}

// ---- 2.1: the cab's own pose. A machine's object keeps, for each of its bodies, a 3x3 rotation (three float4 rows:
// the body's x = left, y = up, z = forward in the world) right before the body's position (three doubles): the dozer's
// at +0x1CA0 / +0x1CE0. All such bodies near your head are collected (in the machine's object, or one pointer away),
// and the cab's is the one that faces where you look when you sit down, stands upright, and is nearest your head.
static uintptr_t g_poseFor = 0, g_poseAt = 0;      // the machine, and the address of its cab body's position
static int g_poseTried = 0;
static double g_eyeLoc[2][3];                     // your seat in the cab body's axes, when you sat down
static int rotationOk(const float r[3][4]) {
    for (int i = 0; i < 3; ++i) {
        const float l = r[i][0] * r[i][0] + r[i][1] * r[i][1] + r[i][2] * r[i][2];
        if (!isfinite(l) || fabsf(l - 1) > 0.02f) return 0;
    }
    return fabsf(r[0][0] * r[1][0] + r[0][1] * r[1][1] + r[0][2] * r[1][2]) < 0.02f &&
           fabsf(r[1][0] * r[2][0] + r[1][1] * r[2][1] + r[1][2] * r[2][2]) < 0.02f &&
           fabsf(r[0][0] * r[2][0] + r[0][1] * r[2][1] + r[0][2] * r[2][2]) < 0.02f;
}
// 2.3: every body of the machine near its centre is a candidate; the cab's is the one the camera sits still in. Any
// view attached to the machine (the seat, or the game's own first-person views outside the cab) keeps the camera at
// one place in the body it hangs on, so that body's numbers for the camera stay put while the others' move as soon
// as an upper body swings. Until something moves, the body facing where you look (and standing upright) is taken.
enum { CANDB = 48 };
typedef struct Cand { uintptr_t at; double mean[3]; double score; int seen; } Cand;
static Cand g_bodies[CANDB]; static int g_nbodies = 0, g_pick = -1;
static double g_lastEyeLoc[3]; static int g_haveLast = 0;
static int g_challenger = -1, g_challengeFrames = 0;
static void addBody(uintptr_t at, const float r[3][4], const double pos[3]) {
    for (int i = 0; i < g_nbodies; ++i) {                    // the same body kept twice (the dozer has two copies)
        double q[3]; float rr[3][4];
        if (rd(g_bodies[i].at, q, sizeof q) && rd(g_bodies[i].at - 0x40, rr, sizeof rr) &&
            fabs(q[0] - pos[0]) < 1e-3 && fabs(q[1] - pos[1]) < 1e-3 && fabs(q[2] - pos[2]) < 1e-3 &&
            fabsf(rr[2][0] - r[2][0]) < 1e-3f && fabsf(rr[2][2] - r[2][2]) < 1e-3f) return;
    }
    if (g_nbodies >= CANDB) return;
    Cand* c = &g_bodies[g_nbodies++]; memset(c, 0, sizeof *c); c->at = at;
}
static void scanBlock(uintptr_t base, size_t n, const unsigned char* buf, const double piv[3]) {
    for (size_t o = 0x40; o + 24 <= n; o += 8) {
        double d[3]; memcpy(d, buf + o, 24);
        const double dx = d[0] - piv[0], dy = d[1] - piv[1], dz = d[2] - piv[2];
        const double dist = sqrt(dx * dx + dy * dy + dz * dz);
        if (!isfinite(dist) || dist > 8) continue;
        float r[3][4]; memcpy(r, buf + o - 0x40, sizeof r);
        if (!rotationOk(r)) continue;
        addBody(base + o, r, d);
    }
}
static void findBodies(uintptr_t m, const double piv[3]) {
    static unsigned char buf[0x10000];
    static uintptr_t ptrs[0x800];
    g_nbodies = 0; g_pick = -1; g_haveLast = 0; g_challenger = -1; g_challengeFrames = 0;
    size_t n = sizeof buf;
    while (n && !rd(m, buf, n)) n -= 0x1000;
    if (!n) return;
    const size_t np = (n < sizeof ptrs ? n : sizeof ptrs) / 8;
    memcpy(ptrs, buf, np * 8);
    scanBlock(m, n, buf, piv);
    for (size_t i = 0; i < np && g_nbodies < CANDB; ++i) {
        const uintptr_t p = ptrs[i];
        if (p < 0x10000 || p >= 0x7fffffffffffULL || (p & 7) || (p >= m && p < m + n)) continue;
        size_t k = 0x2000;
        while (k >= 0x400 && !rd(p, buf, k)) k -= 0x400;
        if (k < 0x400) continue;
        scanBlock(p, k, buf, piv);
    }
}
static int cabPose(uintptr_t m, uintptr_t cam, float rows[3][4], int settle, float yaw, const char* name) {
    double eye[3], piv[3];
    if (!rd(cam + CAM_EYE, eye, sizeof eye) || !rd(cam + CAM_PIVOT, piv, sizeof piv)) return 0;
    if (m != g_poseFor) { g_poseFor = m; g_poseAt = 0; g_poseTried = 0; g_nbodies = 0; g_pick = -1; }
    if (!g_nbodies) {
        if (!settle && g_poseTried) return 0;
        if (g_poseTried >= 3) return 0;
        ++g_poseTried;
        findBodies(m, piv);
        ml->Log(MOD, "%s: %d bodies of the machine near its centre", name, g_nbodies);
        if (!g_nbodies) return 0;
    }
    // the camera in each body's axes; a jump of a metre or more is a change of view: start the watch again
    const double lx = sin(yaw), lz = -cos(yaw);
    int jumped = 0;
    double best = 1e30, totals[CANDB]; int pick = -1;
    for (int i = 0; i < g_nbodies; ++i) {
        Cand* c = &g_bodies[i];
        double pos[3]; float r[3][4];
        if (!rd(c->at, pos, sizeof pos) || !rd(c->at - 0x40, r, sizeof r) || !rotationOk(r)) { c->score += 1000; continue; }
        const double v[3] = { eye[0] - pos[0], eye[1] - pos[1], eye[2] - pos[2] };
        double loc[3];
        for (int a = 0; a < 3; ++a) loc[a] = r[a][0] * v[0] + r[a][1] * v[1] + r[a][2] * v[2];
        if (i == 0) {
            if (g_haveLast) { const double dx = loc[0] - g_lastEyeLoc[0], dy = loc[1] - g_lastEyeLoc[1], dz = loc[2] - g_lastEyeLoc[2];
                jumped = dx * dx + dy * dy + dz * dz > 1.0; }
            memcpy(g_lastEyeLoc, loc, sizeof loc); g_haveLast = 1;
        }
        if (!c->seen || jumped) { memcpy(c->mean, loc, sizeof loc); c->seen = 1; }
        else {
            const double dx = loc[0] - c->mean[0], dy = loc[1] - c->mean[1], dz = loc[2] - c->mean[2];
            c->score = c->score * 0.998 + sqrt(dx * dx + dy * dy + dz * dz);
            for (int a = 0; a < 3; ++a) c->mean[a] += (loc[a] - c->mean[a]) * 0.05;
        }
        // until something moves: facing where you look, and upright, as a small tie-break
        const double fx = r[2][0], fz = r[2][2], fl = sqrt(fx * fx + fz * fz);
        const double facing = fl > 0.3 ? (fx * lx + fz * lz) / fl : -1;
        double total = c->score + (1 - facing) * 0.05 + (1 - r[1][1]) * 0.05;
        if (r[1][1] < 0.5) total += 1e6;                        // turned over: a wheel, a sprocket, a track link
        totals[i] = total;
        if (total < best) { best = total; pick = i; }
    }
    if (jumped) for (int i = 0; i < g_nbodies; ++i) g_bodies[i].score *= 0.5;
    if (pick < 0) return 0;
    // stay with the body taken unless another holds the camera clearly stiller for a second
    if (g_pick >= 0 && g_pick < g_nbodies && pick != g_pick) {
        const double cur = totals[g_pick];
        if (best < cur * 0.6 - 0.05) {
            if (g_challenger == pick) ++g_challengeFrames; else { g_challenger = pick; g_challengeFrames = 1; }
            if (g_challengeFrames < 60) pick = g_pick;
        } else { g_challenger = -1; g_challengeFrames = 0; pick = g_pick; }
    } else { g_challenger = -1; g_challengeFrames = 0; }
    if (pick != g_pick) {
        static ULONGLONG lastLog = 0;
        if (GetTickCount64() - lastLog > 3000) { lastLog = GetTickCount64();
            ml->Log(MOD, "%s: the cab is body %d of %d%s", name, pick + 1, g_nbodies, g_pick < 0 ? "" : " (changed: the camera sits stiller in it)"); }
        g_pick = pick;
    }
    g_poseAt = g_bodies[pick].at;
    double pos[3];
    if (!rd(g_poseAt, pos, sizeof pos) || !rd(g_poseAt - 0x40, rows, sizeof(float) * 12) || !rotationOk(rows)) return 0;
    return 1;
}

static float g_cabOff[3];                   // left, up, forward in the cab (metres)
static double g_turn = 0;                   // the cab's forward, as a look angle, minus the line's angle
static int g_turnSet = 0, g_seatFrames = 0;
// the game's look angle a: you look along (sin a, -cos a) on the ground, and it goes down as you turn left (the
// dozer's seat eye, 1.02 m behind its centre, and a 90 degree look to the left in the camera snapshots show both).
// lookAng gives the angle you would have looking along (x, z).
static double lookAng(double x, double z) { return atan2(x, -z); }
static int g_refLogged = 0;

static void OnCamera2(uintptr_t cam) {
    g_cam = cam;
    InterlockedExchange(&g_seq, 1);
    if (g_wrote && !g_checked) {
        // the game has not run its update yet: our eye should still be in it (else something else rewrote it)
        double e[3];
        if (rd(cam + CAM_EYE, e, sizeof e)) {
            int same = e[0] == g_wroteEye[0] && e[1] == g_wroteEye[1] && e[2] == g_wroteEye[2];
            ml->Log(MOD, "test: the eye written in the frame event is %s at the next camera event", same ? "still there" : "already changed");
        }
        g_checked = 1;
    }
}

static void OnFrame2(uintptr_t site) {
    g_site = site;
    cv_frame(site);
    LONG seq = InterlockedExchange(&g_seq, 2);
    if (g_frames < 600) { ++g_frames; if (seq == 1) ++g_frameAfterCamera; if (g_frames == 600)
        ml->Log(MOD, "test: %d of 600 frame events came right after a camera event", g_frameAfterCamera); }
    LARGE_INTEGER now, freq; QueryPerformanceCounter(&now); QueryPerformanceFrequency(&freq);
    double dt = g_last.QuadPart ? (double)(now.QuadPart - g_last.QuadPart) / (double)freq.QuadPart : 0;
    g_last = now;
    if (dt < 0) dt = 0; if (dt > 0.1) dt = 0.1;

    uintptr_t m = site ? ml->Controlled(site) : 0;
    char name[64] = "";
    int seated = m && ml->MachineName(m, name, sizeof name) > 0 && strcmp(name, "walker") != 0;
    if (!seated) { if (!g_keep) memset(g_cabOff, 0, sizeof g_cabOff); g_offMachine = 0; return; }
    if (m != g_offMachine) { g_offMachine = m; g_refLogged = 0; g_turnSet = 0; g_seatFrames = 0; if (!g_keep) memset(g_cabOff, 0, sizeof g_cabOff); }
    readSettings();
    const int L = cv_held("left"), R = cv_held("right"), F = cv_held("forward"),
              B = cv_held("back"), U = cv_held("up"), D = cv_held("down");
    const int resetNow = cv_pressed("reset");
    if (resetNow) { memset(g_cabOff, 0, sizeof g_cabOff); ml->Toast("Cab View: back to the seat, ahead is where you look"); }
    const float st = (float)(g_speed * dt);
    const float dl = (L ? st : 0) - (R ? st : 0), du = (U ? st : 0) - (D ? st : 0), df = (F ? st : 0) - (B ? st : 0);
    if (L || R || F || B || U || D) g_cardUntil2 = GetTickCount64() + 2500;

    uintptr_t cam = g_cam;
    double ref[2]; int which = 0;
    if (!cam || seq != 1) goto card;
    {
        float yaw;
        if (!rd(cam + CAM_YAW, &yaw, 4) || !isfinite(yaw)) goto card;
        float rows[3][4];
        if (g_seatFrames < 1000) ++g_seatFrames;
        const int settle = (!g_turnSet && g_seatFrames >= 20) || resetNow;
        const int pose = cabPose(m, cam, rows, settle, yaw, name);
        double ge[3], bp[3];
        int inCab = 0;
        if (pose && rd(cam + CAM_EYE, ge, sizeof ge) && rd(g_poseAt, bp, sizeof bp)) {
            const double v[3] = { ge[0] - bp[0], ge[1] - bp[1], ge[2] - bp[2] };
            double loc[3];
            for (int i2 = 0; i2 < 3; ++i2) loc[i2] = rows[i2][0] * v[0] + rows[i2][1] * v[1] + rows[i2][2] * v[2];
            if (settle) { memcpy(g_eyeLoc[0], loc, sizeof loc); g_turnSet = 1; }
            // in the cab view the game's eye stays where your seat is (your head turns about 0.1 m); an outside view is metres away
            const double ex = loc[0] - g_eyeLoc[0][0], ey = loc[1] - g_eyeLoc[0][1], ez = loc[2] - g_eyeLoc[0][2];
            inCab = g_turnSet && ex * ex + ey * ey + ez * ez < 0.5 * 0.5;
        }
        if (!pose || !g_turnSet || (!inCab && !g_everyView)) goto card;
        float L3[3], U3[3], F3[3];
        for (int k = 0; k < 3; ++k) { L3[k] = rows[0][k]; U3[k] = rows[1][k]; F3[k] = rows[2][k]; }
        g_cabOff[0] += dl; g_cabOff[1] += du; g_cabOff[2] += df;
        for (int k = 0; k < 3; ++k) { if (g_cabOff[k] > g_reach) g_cabOff[k] = g_reach; if (g_cabOff[k] < -g_reach) g_cabOff[k] = -g_reach; }
        if (g_cabOff[0] == 0 && g_cabOff[1] == 0 && g_cabOff[2] == 0) goto card;
        double eye[3];
        if (!rd(cam + CAM_EYE, eye, sizeof eye)) goto card;
        for (int k = 0; k < 3; ++k) eye[k] += L3[k] * g_cabOff[0] + U3[k] * g_cabOff[1] + F3[k] * g_cabOff[2];
        if (wr(cam + CAM_EYE, eye, sizeof eye)) { memcpy(g_wroteEye, eye, sizeof eye); g_wrote = 1; }
    }
card:
    if (GetTickCount64() < g_cardUntil2) {
        static char state[96], kl[24], kr[24], kreset[24];
        snprintf(state, sizeof state, "%.2f m left, %.2f m up, %.2f m forward", g_cabOff[0], g_cabOff[1], g_cabOff[2]);
        cv_chip("left", kl, sizeof kl); cv_chip("up", kr, sizeof kr);
        cv_chip("reset", kreset, sizeof kreset);
        static char hint[200], kf[24], kb[24], kd[24], krt[24], km[24];
        cv_chip("forward", kf, sizeof kf); cv_chip("back", kb, sizeof kb);
        cv_chip("down", kd, sizeof kd); cv_chip("right", krt, sizeof krt); cv_chip("menu", km, sizeof km);
        snprintf(hint, sizeof hint, "%s right, %s / %s forward / back, %s down. %s: the menu", krt, kf, kb, kd, km[0] ? km : "Ctrl+End");
        MLCard c; memset(&c, 0, sizeof c);
        c.title = "Cab view"; c.state = state; c.keys = 3;
        c.key[0] = kl; c.what[0] = "Left"; c.key[1] = kr; c.what[1] = "Up"; c.key[2] = kreset; c.what[2] = "Back to the seat";
        c.hint = hint;
        ml->Card(&c);
    }
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r) {
    if (why == DLL_PROCESS_DETACH) {
        (void)r;
        return TRUE;
    }
    if (why != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(h);
    if (!(ml = MLBind())) return TRUE;
    if (ml->version < 3 || strcmp(ml->game_id, "d92831bb5c11") != 0) {
        ml->Log(MOD, "made for game d92831bb5c11, this is %s: off", ml->version >= 3 ? ml->game_id : "an old loader");
        return TRUE;
    }
    cv_init(ml);
    int a = ml->Subscribe(MOD, ML_FRAME, (void*)&OnFrame2);
    int b = ml->Subscribe(MOD, ML_CAMERA, (void*)&OnCamera2);

    char key[24] = "";
    ml->KeyName(MOD, "left", key, sizeof key);
    char menu[24] = "";
    ml->KeyName(MOD, "menu", menu, sizeof menu);
    if (a && b) ml->Log(MOD, "2.5 ready: sit in a machine and use the keys (left is %s), %s opens the menu", key[0] ? key : "off", menu[0] ? menu : "nothing");
    else ml->Log(MOD, "the %s event is not available: off", a ? "camera" : "frame");
    return TRUE;
}
