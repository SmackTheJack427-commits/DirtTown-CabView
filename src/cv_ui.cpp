// Cab View 2.5: its own menu (the game's Dear ImGui, the loader's paper look) and controller bindings.
//
// Every action has two bindings: a keyboard one, kept by the loader in mod_configs\cab_view.ini under the action's
// name ("left = Ctrl+Left"), and a controller one under "pad <action>" ("pad left = LB+DPadLeft"). The menu writes
// both with the loader's SetSetting, so the ini stays the one place they live. The controller is read with Windows'
// XInput (the first pad connected), only while the game's window is in front.
#include "paper.h"
#include <windows.h>
#include <xinput.h>
#include <string.h>
#include <stdio.h>

static const char* const MOD = "cab_view";
static const MLApi* ml = nullptr;

// ---- the actions
struct Action { const char* name; const char* label; const char* key_default; const char* pad_name; };
static const Action kActions[] = {
    { "left",    "Look left",          "Ctrl+Left",     "pad left" },
    { "right",   "Look right",         "Ctrl+Right",    "pad right" },
    { "forward", "Lean forward",       "Ctrl+Up",       "pad forward" },
    { "back",    "Lean back",          "Ctrl+Down",     "pad back" },
    { "up",      "Raise head",         "Ctrl+PageUp",   "pad up" },
    { "down",    "Lower head",         "Ctrl+PageDown", "pad down" },
    { "reset",   "Back to the seat",   "Ctrl+Home",     "pad reset" },
    { "menu",    "Open this menu",     "Ctrl+End",      "pad menu" },
};
enum { NA = sizeof kActions / sizeof kActions[0] };

// ---- the controller: XInput's buttons, the triggers and the sticks' directions as one mask
enum : uint32_t {
    P_DUP = 0x0001, P_DDOWN = 0x0002, P_DLEFT = 0x0004, P_DRIGHT = 0x0008, P_START = 0x0010, P_BACK = 0x0020,
    P_LS = 0x0040, P_RS = 0x0080, P_LB = 0x0100, P_RB = 0x0200, P_A = 0x1000, P_B = 0x2000, P_X = 0x4000, P_Y = 0x8000,
    P_LT = 1u << 16, P_RT = 1u << 17, P_RSU = 1u << 18, P_RSD = 1u << 19, P_RSL = 1u << 20, P_RSR = 1u << 21,
    P_LSU = 1u << 22, P_LSD = 1u << 23, P_LSL = 1u << 24, P_LSR = 1u << 25,
};
struct PadName { uint32_t bit; const char* id; const char* shown; };
// in the order a chord is written: the buttons you hold first come first
static const PadName kPad[] = {
    { P_LB, "LB", "LB" }, { P_RB, "RB", "RB" }, { P_LT, "LT", "LT" }, { P_RT, "RT", "RT" }, { P_BACK, "Back", "View" },
    { P_START, "Start", "Menu" }, { P_LS, "LS", "L-stick click" }, { P_RS, "RS", "R-stick click" },
    { P_DUP, "DPadUp", "D-pad Up" }, { P_DDOWN, "DPadDown", "D-pad Down" }, { P_DLEFT, "DPadLeft", "D-pad Left" },
    { P_DRIGHT, "DPadRight", "D-pad Right" }, { P_A, "A", "A" }, { P_B, "B", "B" }, { P_X, "X", "X" }, { P_Y, "Y", "Y" },
    { P_RSU, "RStickUp", "R-stick Up" }, { P_RSD, "RStickDown", "R-stick Down" }, { P_RSL, "RStickLeft", "R-stick Left" },
    { P_RSR, "RStickRight", "R-stick Right" }, { P_LSU, "LStickUp", "L-stick Up" }, { P_LSD, "LStickDown", "L-stick Down" },
    { P_LSL, "LStickLeft", "L-stick Left" }, { P_LSR, "LStickRight", "L-stick Right" },
};
enum { NP = sizeof kPad / sizeof kPad[0] };

typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XINPUT_STATE*);
static XInputGetStateFn xget = nullptr;
static uint32_t g_pad = 0, g_padPrev = 0;
static int g_padConnected = 0;
static ULONGLONG g_padRetry = 0;

static bool frontWindow() {
    HWND w = GetForegroundWindow(); DWORD pid = 0;
    if (w) GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId();
}
static void padPoll() {
    g_padPrev = g_pad; g_pad = 0;
    if (!xget) {
        static bool tried = false;
        if (tried) return;
        tried = true;
        HMODULE h = LoadLibraryA("xinput1_4.dll");
        if (!h) h = LoadLibraryA("xinput9_1_0.dll");
        if (h) xget = (XInputGetStateFn)(void*)GetProcAddress(h, "XInputGetState");
        if (!xget) { ml->Log(MOD, "no XInput on this PC: controller bindings are off"); return; }
    }
    // a pad that is not there costs XInput a long wait: look for one again only every 2 seconds
    if (!g_padConnected && GetTickCount64() < g_padRetry) return;
    XINPUT_STATE s; int found = 0;
    for (DWORD i = 0; i < 4 && !found; ++i) {
        memset(&s, 0, sizeof s);
        if (xget(i, &s) == ERROR_SUCCESS) found = 1;
    }
    g_padConnected = found;
    if (!found) { g_padRetry = GetTickCount64() + 2000; return; }
    if (!frontWindow()) return;
    const XINPUT_GAMEPAD& p = s.Gamepad;
    uint32_t m = p.wButtons & 0xF3FF;
    if (p.bLeftTrigger > 128) m |= P_LT;
    if (p.bRightTrigger > 128) m |= P_RT;
    const int T = 20000;
    if (p.sThumbRY > T) m |= P_RSU; if (p.sThumbRY < -T) m |= P_RSD; if (p.sThumbRX < -T) m |= P_RSL; if (p.sThumbRX > T) m |= P_RSR;
    if (p.sThumbLY > T) m |= P_LSU; if (p.sThumbLY < -T) m |= P_LSD; if (p.sThumbLX < -T) m |= P_LSL; if (p.sThumbLX > T) m |= P_LSR;
    g_pad = m;
}

// "LB+DPadLeft" <-> mask; 0 for none or an unknown name
static uint32_t padParse(const char* t) {
    if (!t || !*t) return 0;
    uint32_t m = 0; char buf[96]; snprintf(buf, sizeof buf, "%s", t);
    for (char* part = strtok(buf, "+"); part; part = strtok(nullptr, "+")) {
        while (*part == ' ') ++part;
        size_t n = strlen(part); while (n && part[n - 1] == ' ') part[--n] = 0;
        if (!_stricmp(part, "none")) return 0;
        uint32_t bit = 0;
        for (int i = 0; i < NP; ++i) if (!_stricmp(part, kPad[i].id)) bit = kPad[i].bit;
        if (!bit) return 0;
        m |= bit;
    }
    return m;
}
static void padWrite(uint32_t m, char* out, size_t n, bool shown) {
    out[0] = 0;
    if (!m) { snprintf(out, n, "%s", shown ? "-" : "none"); return; }
    size_t k = 0;
    for (int i = 0; i < NP; ++i) if (m & kPad[i].bit)
        k += snprintf(out + k, k < n ? n - k : 0, "%s%s", k ? (shown ? " + " : "+") : "", shown ? kPad[i].shown : kPad[i].id);
}
static int bitCount(uint32_t m) { int c = 0; while (m) { m &= m - 1; ++c; } return c; }

// the controller bindings, read from the ini every second (the player may edit it by hand too)
static uint32_t g_padBind[NA];
static ULONGLONG g_padReadAt = 0;
static void padBindingsRead(bool now) {
    if (!now && GetTickCount64() - g_padReadAt < 1000) return;
    g_padReadAt = GetTickCount64();
    for (int i = 0; i < NA; ++i) {
        char t[96] = "";
        ml->Setting(MOD, kActions[i].pad_name, t, sizeof t);
        g_padBind[i] = padParse(t);
    }
}
static int actionIndex(const char* name) {
    for (int i = 0; i < NA; ++i) if (!strcmp(kActions[i].name, name)) return i;
    return -1;
}

// ---- the menu's state
static bool g_open = false, g_mouseFreed = false, g_center = true;
static int g_listenKey = -1, g_listenPad = -1;          // the action whose binding is being set
static bool g_keyWaitRelease = true;                     // wait until every key is up before taking one
static uint32_t g_padAcc = 0; static bool g_padStarted = false;
static ULONGLONG g_listenUntil = 0;
static char g_status[160] = "";
static ULONGLONG g_statusUntil = 0;

static void status(const char* t) { snprintf(g_status, sizeof g_status, "%s", t); g_statusUntil = GetTickCount64() + 4000; }
static void stopListening() { g_listenKey = g_listenPad = -1; }

// a virtual key as the loader writes it, or null for keys it does not take
static const char* vkName(int vk, char* buf) {
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) { buf[0] = (char)vk; buf[1] = 0; return buf; }
    if (vk >= VK_F1 && vk <= VK_F24) { sprintf(buf, "F%d", vk - VK_F1 + 1); return buf; }
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) { sprintf(buf, "Numpad%d", vk - VK_NUMPAD0); return buf; }
    switch (vk) {
    case VK_PRIOR: return "PageUp"; case VK_NEXT: return "PageDown"; case VK_HOME: return "Home"; case VK_END: return "End";
    case VK_INSERT: return "Insert"; case VK_DELETE: return "Delete"; case VK_UP: return "Up"; case VK_DOWN: return "Down";
    case VK_LEFT: return "Left"; case VK_RIGHT: return "Right"; case VK_SPACE: return "Space"; case VK_TAB: return "Tab";
    case VK_RETURN: return "Enter"; case VK_BACK: return "Backspace"; case VK_MBUTTON: return "Mouse3";
    case VK_XBUTTON1: return "Mouse4"; case VK_XBUTTON2: return "Mouse5";
    case VK_OEM_3: return "`"; case VK_OEM_MINUS: return "-"; case VK_OEM_4: return "["; case VK_OEM_6: return "]";
    case VK_OEM_5: return "\\"; case VK_OEM_7: return "'"; case VK_OEM_COMMA: return ","; case VK_OEM_PERIOD: return ".";
    case VK_OEM_2: return "/";
    }
    return nullptr;
}
static bool down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

static void listenKeyboard() {
    if (!frontWindow()) return;
    if (down(VK_ESCAPE)) { stopListening(); status("Not changed."); return; }
    // the click on the button, and anything else still held, must be let go of first
    bool any = false;
    for (int vk = 1; vk < 0xFF; ++vk) {
        if (vk == VK_CONTROL || vk == VK_MENU || vk == VK_SHIFT || vk == VK_LCONTROL || vk == VK_RCONTROL ||
            vk == VK_LMENU || vk == VK_RMENU || vk == VK_LSHIFT || vk == VK_RSHIFT) continue;
        if (down(vk)) { any = true; break; }
    }
    if (g_keyWaitRelease) { if (!any) g_keyWaitRelease = false; return; }
    if (!any) return;
    for (int vk = 3; vk < 0xFF; ++vk) {
        if (!down(vk)) continue;
        char b[16]; const char* nm = vkName(vk, b);
        if (!nm) continue;
        char v[64];
        snprintf(v, sizeof v, "%s%s%s%s", down(VK_CONTROL) ? "Ctrl+" : "", down(VK_MENU) ? "Alt+" : "", down(VK_SHIFT) ? "Shift+" : "", nm);
        const Action& a = kActions[g_listenKey];
        if (ml->SetSetting(MOD, a.name, v)) { char s[128]; snprintf(s, sizeof s, "%s: %s", a.label, v); status(s); }
        else status("Could not write mod_configs\\cab_view.ini.");
        stopListening();
        return;
    }
}
static void listenPad() {
    if (frontWindow() && down(VK_ESCAPE)) { stopListening(); status("Not changed."); return; }
    if (!g_padStarted) {
        if (g_pad && !g_padPrev) { g_padStarted = true; g_padAcc = g_pad; }
        return;
    }
    g_padAcc |= g_pad;
    if (g_pad) return;
    // all let go: the buttons held together are the binding (at most two)
    uint32_t m = 0; int n = 0;
    for (int i = 0; i < NP && n < 2; ++i) if (g_padAcc & kPad[i].bit) { m |= kPad[i].bit; ++n; }
    char v[96]; padWrite(m, v, sizeof v, false);
    const Action& a = kActions[g_listenPad];
    if (ml->SetSetting(MOD, a.pad_name, v)) {
        char shown[96], s[160]; padWrite(m, shown, sizeof shown, true);
        snprintf(s, sizeof s, "%s: %s%s", a.label, shown, bitCount(g_padAcc) > 2 ? " (two buttons at most)" : "");
        status(s);
    } else status("Could not write mod_configs\\cab_view.ini.");
    padBindingsRead(true);
    stopListening();
}

// ---- what the camera code asks
extern "C" int cv_menu_open() { return g_open ? 1 : 0; }

extern "C" int cv_held(const char* name) {
    const int k = ml->KeyHeld(MOD, name);
    if (g_open) return 0;
    const int i = actionIndex(name);
    const int p = i >= 0 && g_padBind[i] && (g_pad & g_padBind[i]) == g_padBind[i];
    return k || p;
}
static uint32_t g_padFired = 0;                         // actions whose chord fired and is not yet let go of
extern "C" int cv_pressed(const char* name) {
    const int k = ml->KeyPressed(MOD, name);            // asked every frame so a held key does not fire again
    const int i = actionIndex(name);
    int p = 0;
    if (i >= 0 && g_padBind[i]) {
        const bool held = (g_pad & g_padBind[i]) == g_padBind[i];
        if (held && !(g_padFired & (1u << i))) { g_padFired |= 1u << i; p = 1; }
        if (!held) g_padFired &= ~(1u << i);
    }
    if (g_open && strcmp(name, "menu") != 0) return 0;
    return k || p;
}
// the chip for a card: the keyboard key, or the controller's when there is none
extern "C" void cv_chip(const char* name, char* out, int n) {
    out[0] = 0;
    ml->KeyName(MOD, name, out, n);
    const int i = actionIndex(name);
    if (!out[0] && i >= 0 && g_padBind[i]) padWrite(g_padBind[i], out, (size_t)n, true);
}

extern "C" void cv_init(const MLApi* api) { ml = api; padBindingsRead(true); }
extern "C" void cv_settings_changed(void);              // cab_view.c: read speed and the rest again now

// ---- the menu
static void setBool(const char* name, bool on) { ml->SetSetting(MOD, name, on ? "true" : "false"); cv_settings_changed(); }
static float getFloat(const char* name, float def) {
    char t[32] = ""; if (ml->Setting(MOD, name, t, sizeof t) <= 0) return def;
    char* e; double v = strtod(t, &e); return e == t ? def : (float)v;
}
static bool getBool(const char* name) {
    char t[16] = ""; ml->Setting(MOD, name, t, sizeof t);
    return !(t[0] == 'f' || t[0] == 'F' || t[0] == '0' || t[0] == 'n' || t[0] == 'N');
}

static void drawMenu() {
    const float k = paper::S();
    const float W = std::floor(620 * k);
    if (g_center) {
        ImVec2 d = ImGui::GetIO().DisplaySize;
        ImGui::SetNextWindowPos(ImVec2(d.x * 0.5f, d.y * 0.45f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        g_center = false;
    }
    ImGui::SetNextWindowSizeConstraints(ImVec2(W, 0), ImVec2(W, FLT_MAX));
    bool keep = true;
    if (ImGui::Begin("##cab_view_menu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoScrollbar)) {
        paper::Sheet();
        if (paper::Title("CAB VIEW", "Close")) keep = false;
        paper::KeepOnScreen();

        // ---- the bindings
        paper::Sub("Controls");
        char keyText[NA][64], padText[NA][96];
        for (int i = 0; i < NA; ++i) {
            keyText[i][0] = 0; ml->Setting(MOD, kActions[i].name, keyText[i], sizeof keyText[i]);
            if (!keyText[i][0] || !_stricmp(keyText[i], "none")) snprintf(keyText[i], sizeof keyText[i], "-");
            padWrite(g_padBind[i], padText[i], sizeof padText[i], true);
        }
        const float colKey = std::floor(190 * k), colPad = std::floor(390 * k), wKey = std::floor(190 * k), wPad = W - colPad - ImGui::GetStyle().WindowPadding.x * 2;
        { paper::Font f(paper::fLabel, paper::kSmall);
          ImGui::PushStyleColor(ImGuiCol_Text, paper::kMuted);
          ImGui::TextUnformatted("ACTION"); ImGui::SameLine(colKey); ImGui::TextUnformatted("KEYBOARD"); ImGui::SameLine(colPad); ImGui::TextUnformatted("CONTROLLER");
          ImGui::PopStyleColor(); }
        for (int i = 0; i < NA; ++i) {
            ImGui::PushID(i);
            // the same binding on two actions is shown in red
            bool dupKey = false, dupPad = false;
            for (int j = 0; j < NA; ++j) if (j != i) {
                if (strcmp(keyText[i], "-") && !_stricmp(keyText[i], keyText[j])) dupKey = true;
                if (g_padBind[i] && g_padBind[i] == g_padBind[j]) dupPad = true;
            }
            const float rowY = ImGui::GetCursorPosY();
            { paper::Font f(paper::fLabel, paper::kLabel * 0.95f);
              ImGui::SetCursorPosY(rowY + std::floor(5 * k)); ImGui::TextUnformatted(kActions[i].label); }
            ImGui::SameLine(colKey); ImGui::SetCursorPosY(rowY);
            const bool lk = g_listenKey == i;
            if (dupKey && !lk) ImGui::PushStyleColor(ImGuiCol_Text, paper::kRed);
            char kb[96]; snprintf(kb, sizeof kb, "%s##key", lk ? "Press a key..." : keyText[i]);
            if (paper::Button(kb, ImVec2(wKey - 8 * k, 0), lk, paper::kCaps * 0.9f, std::floor(26 * k))) {
                stopListening(); g_listenKey = i; g_keyWaitRelease = true; g_listenUntil = GetTickCount64() + 10000;
            }
            if (dupKey && !lk) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) { paper::Font f(paper::fLabel, paper::kSmall);
                ImGui::SetTooltip(dupKey ? "Another action uses this key too.\nClick to set a key, right-click to clear it." : "Click to set a key, right-click to clear it."); }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { ml->SetSetting(MOD, kActions[i].name, "none"); stopListening(); }
            ImGui::SameLine(colPad); ImGui::SetCursorPosY(rowY);
            const bool lp = g_listenPad == i;
            char pb[128]; snprintf(pb, sizeof pb, "%s##pad", lp ? (g_padConnected ? "Press buttons..." : "No controller found") : padText[i]);
            if (paper::Button(pb, ImVec2(wPad, 0), lp, paper::kCaps * 0.9f, std::floor(26 * k))) {
                stopListening(); g_listenPad = i; g_padStarted = false; g_padAcc = 0; g_listenUntil = GetTickCount64() + 10000;
            }
            if (ImGui::IsItemHovered()) { paper::Font f(paper::fLabel, paper::kSmall);
                ImGui::SetTooltip(dupPad ? "Another action uses these buttons too.\nClick, then press one button or hold two together. Right-click to clear."
                                         : "Click, then press one button or hold two together. Right-click to clear."); }
            if (dupPad && !lp) {
                ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
                ImGui::GetWindowDrawList()->AddRect(a, b, paper::kRed, 0, 0, paper::Px(2.5f));
            }
            if (ImGui::IsItemClicked(ImGuiMouseButton_Right)) { ml->SetSetting(MOD, kActions[i].pad_name, "none"); padBindingsRead(true); stopListening(); }
            ImGui::PopID();
            ImGui::Dummy(ImVec2(0, std::floor(2 * k)));
        }
        if (g_listenKey >= 0) paper::Note("Press the key, with Ctrl, Alt or Shift if you like. Esc leaves it as it was.");
        else if (g_listenPad >= 0) paper::Note(g_padConnected ? "Press a button, or hold two together and let go. Esc leaves it as it was."
                                                              : "Plug in or turn on a controller (Xbox-style, XInput). Esc stops.");
        else paper::Note("Controller buttons still do their normal job in the game too, so a pair works best: hold LB or RB "
                         "and press a D-pad direction, for example.");

        // ---- how it moves
        paper::Rule();
        paper::Sub("Movement");
        // the sliders write while dragged (a few times a second) and once more when the mouse is let go
        static float speed = 0, reach = 0; static bool dirty = false; static ULONGLONG lastWrite = 0;
        const bool mouseDown = ImGui::IsMouseDown(ImGuiMouseButton_Left);
        if (!dirty && !mouseDown) { speed = getFloat("speed", 0.6f); reach = getFloat("reach", 1.5f); }
        if (paper::Slider("##speed", "Speed", &speed, 0.1f, 3.0f, "%.2f m/s")) dirty = true;
        if (paper::Slider("##reach", "Reach from the seat", &reach, 0.1f, 5.0f, "%.2f m")) dirty = true;
        if (dirty && (!mouseDown || GetTickCount64() - lastWrite > 150)) {
            char t[16];
            snprintf(t, sizeof t, "%.2f", speed); ml->SetSetting(MOD, "speed", t);
            snprintf(t, sizeof t, "%.2f", reach); ml->SetSetting(MOD, "reach", t);
            cv_settings_changed(); lastWrite = GetTickCount64();
            if (!mouseDown) dirty = false;
        }
        ImGui::Dummy(ImVec2(0, std::floor(4 * k)));
        {
            paper::Font f(paper::fLabel, paper::kLabel * 0.95f);
            ImGui::TextUnformatted("When you get out");
        }
        { const char* const opts[2] = { "Keep my head where it was", "Back to the seat" };
          const bool kp = getBool("keep");
          int hit = paper::ButtonRow(opts, kp ? 0 : 1, 100);
          if (hit >= 0) setBool("keep", hit == 0); }
        ImGui::Dummy(ImVec2(0, std::floor(4 * k)));
        {
            paper::Font f(paper::fLabel, paper::kLabel * 0.95f);
            ImGui::TextUnformatted("Which views it moves");
        }
        { const char* const opts[2] = { "Every view of the machine", "Only the cab seat" };
          const bool ev = getBool("every view");
          int hit = paper::ButtonRow(opts, ev ? 0 : 1, 200);
          if (hit >= 0) setBool("every view", hit == 0); }

        // ---- the foot of the sheet
        paper::Rule();
        if (g_status[0] && GetTickCount64() < g_statusUntil) paper::Dim(g_status, paper::kInk);
        else paper::Dim("Changes are saved to mod_configs\\cab_view.ini as you make them.");
        ImGui::Dummy(ImVec2(0, std::floor(2 * k)));
        const float bw = paper::ButtonW("Reset all to defaults");
        if (paper::Button("Reset all to defaults", ImVec2(bw, 0), false)) {
            for (int i = 0; i < NA; ++i) { ml->SetSetting(MOD, kActions[i].name, kActions[i].key_default); ml->SetSetting(MOD, kActions[i].pad_name, "none"); }
            ml->SetSetting(MOD, "speed", "0.6"); ml->SetSetting(MOD, "reach", "2.5");
            ml->SetSetting(MOD, "keep", "true"); ml->SetSetting(MOD, "every view", "true");
            padBindingsRead(true); cv_settings_changed(); stopListening(); status("Everything is back to its default.");
        }
        ImGui::SameLine();
        const float cw = paper::ButtonW("Close");
        ImGui::SetCursorPosX(W - ImGui::GetStyle().WindowPadding.x - cw);
        if (paper::Button("Close", ImVec2(cw, 0), true)) keep = false;
        ImGui::Dummy(ImVec2(W - ImGui::GetStyle().WindowPadding.x * 2, std::floor(4 * k)));
    }
    ImGui::End();
    if (!keep) { g_open = false; stopListening(); }
}

// once a frame, from the frame event, before the camera work: the controller, the menu key and the menu
extern "C" void cv_frame(uintptr_t site) {
    (void)site;
    padPoll();
    padBindingsRead(false);
    if (g_listenKey >= 0 || g_listenPad >= 0) {
        if (GetTickCount64() > g_listenUntil) { stopListening(); status("Not changed (nothing was pressed)."); }
        else if (g_listenKey >= 0) listenKeyboard();
        else listenPad();
        ml->KeyPressed(MOD, "menu");                      // the key being bound must not close the menu
        if (g_listenPad < 0 && g_listenKey < 0) {         // just bound: the same press must not fire anything
            const int mi = actionIndex("menu");
            if (mi >= 0 && g_padBind[mi]) g_padFired |= 1u << mi;
        }
    } else if (cv_pressed("menu")) {
        g_open = !g_open; g_center = g_open; stopListening();
    }
    if (g_open != g_mouseFreed) { ml->FreeMouse(MOD, g_open ? 1 : 0); g_mouseFreed = g_open; }
    if (!g_open) return;
    MLImGui g;
    if (!ml->ImGui(&g)) return;
    paper::Begin(g);
    drawMenu();
    if (!g_open && g_mouseFreed) { ml->FreeMouse(MOD, 0); g_mouseFreed = false; }
}
