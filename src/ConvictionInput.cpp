// ConvictionInput - Ultimate ASI Loader plugin for Splinter Cell: Conviction (PC, Conviction_game.exe 1.04).
//
// Mouse and pad camera input. Retail 1.04 or Ubisoft Connect 2015 (addresses below are retail; the
// Ubisoft Connect ones are in UseUbiAddresses), any other exe gets nothing. Every site anchor-checked
// (a mismatch turns off that feature alone); all left to another installed mod that does them
// (scc::DoneByOther).
//
//   RawInput         Relative mouse motion from WM_INPUT (RegisterRawInputDevices on the game
//                    window, subclassed from the game thread), so no motion is lost between the
//                    game's WM_MOUSEMOVE and its cursor recentre. While capturing, the game's own
//                    summed cursor deltas are not sent (0x8F29CF je -> jmp; the recentre at 0x8F2A1B
//                    still runs). After UWindowsClient::PumpMessages (vt 0x10EA814 +0xA0, chained)
//                    the summed raw dx / dy go to viewport 0 through the call the game itself makes:
//                    CauseInputEvent (vtbl+0x78; IK_MouseX 0xE4 / IK_MouseY 0xE5, IST_Axis 4).
//                    Menus (not capturing) keep the normal cursor.
//   NoNegativeAccel  NOP the clamp branches 0x5CF393 / 398 / 39D / 3AD / 3B2.
//   Smoothing=0      0x5CDE20 jne -> jmp 0x5CDEC8: no 4-frame mouse average.
//   PadCameraSpeed   mid 0x5CD967, right after the camera's input read (vtbl+0x7C at 0x5CD964 fills
//                    +0x424 / +0x428): the stick rates are scaled while the controller is in pad
//                    mode (controller +0x604 & 2).
//
// Everything is installed in DllMain and passes through while off, so ConvictionReload switches
// every key live. Log: scripts\.log\ConvictionInput.log.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SCC_LOG_LOCK
#include "scc.h"

using scc::g_ini;
using scc::g_log;
using scc::g_logLock;
using scc::Log;

namespace {

char g_dir[MAX_PATH];

struct Config {
    bool enabled = true;
    bool raw = true;
    bool noNegAccel = true;
    bool smoothing = false;
    float padSpeed = 1.0f;
} g_cfg;

void LoadConfig() {
    g_cfg.enabled = GetPrivateProfileIntA("Input", "Enable", 1, g_ini) != 0;
    g_cfg.raw = GetPrivateProfileIntA("Input", "RawInput", 1, g_ini) != 0;
    g_cfg.noNegAccel = GetPrivateProfileIntA("Input", "NoNegativeAccel", 1, g_ini) != 0;
    g_cfg.smoothing = GetPrivateProfileIntA("Input", "Smoothing", 0, g_ini) != 0;
    g_cfg.padSpeed = scc::ReadFloat("Input", "PadCameraSpeed", 1.0f);
    if (!(g_cfg.padSpeed >= 0.1f)) g_cfg.padSpeed = 0.1f;
    if (g_cfg.padSpeed > 5.0f) g_cfg.padSpeed = 5.0f;
}

// A known exe build at 0x400000 (retail 1.04 or Ubisoft Connect 2015).
bool KnownExe() {
    return reinterpret_cast<DWORD>(GetModuleHandleA(nullptr)) == 0x400000 && scc::GameBuild() != scc::BUILD_UNKNOWN;
}

bool InExe(DWORD a) {
    return a >= 0x400000 && a < 0x400000 + (scc::GameBuild() == scc::BUILD_UBI2015 ? 0x1122000u : 0x1121000u);
}

// ---------------------------------------------------------------------------------------------
// Byte patches (switched live)
// ---------------------------------------------------------------------------------------------
struct Site {
    DWORD va;
    BYTE orig[6], repl[6];
    int n;
};

struct Switch {
    const char* name;
    const Site* sites;
    int count;
    DWORD anchorVa[2];
    const char* anchor[2];
    int state;  // -1 unavailable, 0 game's bytes, 1 ours
};

Site kAccel[] = {{0x5CF393, {0x76, 0x05}, {0x90, 0x90}, 2}, {0x5CF398, {0xEB, 0x08}, {0x90, 0x90}, 2},
                 {0x5CF39D, {0x76, 0x03}, {0x90, 0x90}, 2}, {0x5CF3AD, {0x77, 0x0D}, {0x90, 0x90}, 2},
                 {0x5CF3B2, {0x76, 0x05}, {0x90, 0x90}, 2}};
Site kSmooth[] = {{0x5CDE20, {0x0F, 0x85, 0xA2, 0x00, 0x00, 0x00}, {0xE9, 0xA3, 0x00, 0x00, 0x00, 0x90}, 6}};
Site kRawGate[] = {{0x8F29CF, {0x74}, {0xEB}, 1}};

Switch g_accel = {"NoNegativeAccel", kAccel, 5, {0x5CF393, 0x5CF3AD},
                  {"76 05 0F 28 D9 EB 08 0F 2F DA", "77 0D 0F 2F C2 76 05 0F 28 CA EB 03 0F 28 C8 0F 57 C0"}, -1};
Switch g_smooth = {"Smoothing", kSmooth, 1, {0x5CDE19, 0}, {"F6 80 04 06 00 00 02 0F 85 ? ? ? ? 8B 86 34 04 00 00", nullptr}, -1};
Switch g_rawGate = {"RawInput", kRawGate, 1, {0x8F29C6, 0}, {"8B CB E8 ? ? ? ? 85 C0 74 4A 39 74 24 48", nullptr}, -1};

void CheckSwitch(Switch& s) {
    for (int i = 0; i < 2; ++i)
        if (s.anchor[i] && !scc::CheckBytes(s.anchorVa[i], s.anchor[i])) return;
    s.state = 0;
}

void SetSwitch(Switch& s, bool on) {
    if (s.state < 0 || on == (s.state == 1)) return;
    scc::PatchLock lock;
    for (int i = 0; i < s.count; ++i)
        if (!scc::WriteCodeAtomic(s.sites[i].va, on ? s.sites[i].repl : s.sites[i].orig, s.sites[i].n)) {
            Log("%s: write at %08lX failed; off", s.name, s.sites[i].va);
            s.state = -1;
            return;
        }
    s.state = on ? 1 : 0;
}

// ---------------------------------------------------------------------------------------------
// Pad camera speed
// ---------------------------------------------------------------------------------------------
volatile LONG g_padOn = 0;
float g_padScale = 1.0f;
DWORD g_padRet = 0x5CD96E;

// esi = camera, ebx = camera + 0x30. Replaces "mov ecx, [ebx]; movss xmm0, [esi+60h]" (7 bytes);
// xmm0 is loaded by that movss, so it is free here.
__declspec(naked) void Stub_Pad() {
    __asm {
        cmp dword ptr [g_padOn], 0
        je tail
        push eax
        mov eax, [esi + 0x20]
        test eax, eax
        jz skip
        test byte ptr [eax + 0x604], 2
        jz skip
        movss xmm0, dword ptr [esi + 0x424]
        mulss xmm0, dword ptr [g_padScale]
        movss dword ptr [esi + 0x424], xmm0
        movss xmm0, dword ptr [esi + 0x428]
        mulss xmm0, dword ptr [g_padScale]
        movss dword ptr [esi + 0x428], xmm0
    skip:
        pop eax
    tail:
        mov ecx, [ebx]
        movss xmm0, dword ptr [esi + 0x60]
        jmp dword ptr [g_padRet]
    }
}

bool g_padHooked = false;

// ---------------------------------------------------------------------------------------------
// Raw mouse
// ---------------------------------------------------------------------------------------------
DWORD VT_Client = 0x10EA814, FN_Pump = 0x8EF18C;
DWORD FN_IsCapturing = 0x8F002F, VT_Viewport = 0x10EAB3C, FN_CauseInput = 0x8498A4;
constexpr DWORD SLOT_Pump = 0xA0, SLOT_CauseInput = 0x78;
constexpr int IK_MouseX = 0xE4, IK_MouseY = 0xE5, IST_Axis = 4;

using PumpFn = int(__fastcall*)(BYTE*, void*);
using VpIntFn = int(__fastcall*)(BYTE*, void*);
using CauseFn = int(__fastcall*)(BYTE*, void*, DWORD, int, int, float, int, int);
PumpFn g_origPump;
bool g_pumpHooked = false;

HWND g_rawHwnd = nullptr;
WNDPROC g_rawOrig = nullptr;
bool g_rawUnicode = false;
bool g_rawFailed = false;       // registration failed: never retried
volatile LONG g_dx = 0, g_dy = 0;

LRESULT CALLBACK RawProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INPUT) {
        RAWINPUT ri;
        UINT size = sizeof(ri);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) != (UINT)-1 &&
            ri.header.dwType == RIM_TYPEMOUSE && !(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
            InterlockedExchangeAdd(&g_dx, ri.data.mouse.lLastX);
            InterlockedExchangeAdd(&g_dy, ri.data.mouse.lLastY);
        }
    }
    return g_rawUnicode ? CallWindowProcW(g_rawOrig, h, msg, wp, lp) : CallWindowProcA(g_rawOrig, h, msg, wp, lp);
}

// Game thread (PumpMessages). Subclasses once per window; never on top of itself again.
bool RawReady(BYTE* vp) {
    HWND h = nullptr;
    __try {
        BYTE* win = *reinterpret_cast<BYTE**>(vp + 0x3F4);
        if (win) h = *reinterpret_cast<HWND*>(win + 4);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        h = nullptr;
    }
    if (!h || !IsWindow(h)) return false;
    if (h == g_rawHwnd) return true;
    if (g_rawFailed) return false;
    RAWINPUTDEVICE dev = {0x01, 0x02, 0, h};  // generic desktop, mouse; legacy messages stay on
    if (!RegisterRawInputDevices(&dev, 1, sizeof(dev))) {
        Log("RawInput: RegisterRawInputDevices failed (error %lu); off", GetLastError());
        g_rawFailed = true;
        return false;
    }
    g_rawUnicode = IsWindowUnicode(h) != 0;
    LONG_PTR prev = g_rawUnicode ? GetWindowLongPtrW(h, GWLP_WNDPROC) : GetWindowLongPtrA(h, GWLP_WNDPROC);
    g_rawOrig = reinterpret_cast<WNDPROC>(prev);
    LONG_PTR was = g_rawUnicode ? SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&RawProc))
                                : SetWindowLongPtrA(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&RawProc));
    if (was && was != prev) g_rawOrig = reinterpret_cast<WNDPROC>(was);
    g_rawHwnd = h;
    InterlockedExchange(&g_dx, 0);
    InterlockedExchange(&g_dy, 0);
    Log("RawInput: registered on window %p", h);
    return true;
}

void RawPump(BYTE* client) {
    BYTE* vp = nullptr;
    __try {
        BYTE** vps = *reinterpret_cast<BYTE***>(client + 0x2C);
        if (vps && *reinterpret_cast<int*>(client + 0x30) > 0) vp = vps[0];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        vp = nullptr;
    }
    bool want = g_cfg.enabled && g_cfg.raw && g_rawGate.state >= 0 && vp && RawReady(vp);
    SetSwitch(g_rawGate, want);
    LONG dx = InterlockedExchange(&g_dx, 0), dy = InterlockedExchange(&g_dy, 0);
    if (g_rawGate.state != 1 || (!dx && !dy)) return;
    __try {
        if (!reinterpret_cast<VpIntFn>(FN_IsCapturing)(vp, nullptr)) return;  // menus: the cursor
        auto cause = reinterpret_cast<CauseFn>((*reinterpret_cast<DWORD**>(vp))[SLOT_CauseInput / 4]);
        DWORD input = *reinterpret_cast<DWORD*>(vp + 0x5C);
        if (dx) cause(vp, nullptr, input, IK_MouseX, IST_Axis, (float)dx, 0, 0);
        if (dy) cause(vp, nullptr, input, IK_MouseY, IST_Axis, (float)dy, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

int __fastcall Hook_Pump(BYTE* client, void* edx) {
    int r = g_origPump(client, edx);
    RawPump(client);
    return r;
}

// ---------------------------------------------------------------------------------------------
// Install / apply
// ---------------------------------------------------------------------------------------------
bool g_installed = false;
DWORD g_padAnchor = 0x5CD94C, g_padAt = 0x5CD967;  // camera input read, the 7 bytes replaced

// Ubisoft Connect 2015: same code and anchors at other addresses.
void UseUbiAddresses() {
    static const DWORD kAccelUbi[] = {0x5CF525, 0x5CF52A, 0x5CF52F, 0x5CF53F, 0x5CF544};
    for (int i = 0; i < 5; ++i) kAccel[i].va = kAccelUbi[i];
    g_accel.anchorVa[0] = 0x5CF525;
    g_accel.anchorVa[1] = 0x5CF53F;
    kSmooth[0].va = 0x5CDFB2;
    g_smooth.anchorVa[0] = 0x5CDFAB;
    kRawGate[0].va = 0x8F2FD6;
    g_rawGate.anchorVa[0] = 0x8F2FCD;
    g_padAnchor = 0x5CDADE;
    g_padAt = 0x5CDAF9;
    g_padRet = 0x5CDB00;
    VT_Client = 0x10EA7EC;
    FN_Pump = 0x8EF78D;
    FN_IsCapturing = 0x8F0636;
    VT_Viewport = 0x10EAB14;
    FN_CauseInput = 0x849A9D;
}

void Apply() {
    if (!g_installed) return;
    SetSwitch(g_accel, g_cfg.enabled && g_cfg.noNegAccel);
    SetSwitch(g_smooth, g_cfg.enabled && !g_cfg.smoothing);
    g_padScale = g_cfg.padSpeed;
    InterlockedExchange(&g_padOn, g_cfg.enabled && g_padHooked && g_cfg.padSpeed != 1.0f ? 1 : 0);
    // RawInput follows in the next PumpMessages (game thread).
}

const char* St(int state) { return state < 0 ? "MISMATCH" : "ok"; }

void Install() {
    if (!KnownExe()) {
        Log("Unknown game build: nothing installed");
        return;
    }
    Log("Game build: %s", scc::BuildName(scc::GameBuild()));
    if (const char* other = scc::DoneByOther(scc::Job::Input)) {
        Log("%s does this: left to it, nothing installed", other);
        return;
    }
    if (scc::GameBuild() == scc::BUILD_UBI2015) UseUbiAddresses();
    scc::PatchLock lock;
    CheckSwitch(g_accel);
    CheckSwitch(g_smooth);
    CheckSwitch(g_rawGate);
    // Pad camera speed
    if (scc::CheckBytes(g_padAnchor, "8B 4E 28 8B 01 57 8D 5E 30 53 8D 96 28 04 00 00 52 8D 96 24 04 00 00 52 FF 50 7C "
                                     "8B 0B F3 0F 10 46 60")) {
        BYTE b[7] = {0xE9, 0, 0, 0, 0, 0x90, 0x90};
        *reinterpret_cast<DWORD*>(b + 1) = reinterpret_cast<DWORD>(&Stub_Pad) - (g_padAt + 5);
        g_padHooked = scc::WriteCodeAtomic(g_padAt, b, 7);
    }
    // PumpMessages: the expected function, or another plugin's wrapper (chained)
    DWORD cur = reinterpret_cast<const DWORD*>(VT_Client)[SLOT_Pump / 4];
    bool pumpOk = cur == FN_Pump ? scc::CheckBytes(FN_Pump, "55 8B EC 83 EC 20 53 56 8B 35 ? ? ? ? 57 33 FF 33 DB 89 7D FC 43")
                                 : !InExe(cur);
    pumpOk = pumpOk && scc::CheckBytes(FN_IsCapturing, "56 8B F1 8B 4E 7C 85 C9 74 1C") &&
             reinterpret_cast<const DWORD*>(VT_Viewport)[SLOT_CauseInput / 4] == FN_CauseInput;
    if (pumpOk && g_rawGate.state == 0) {
        g_origPump = reinterpret_cast<PumpFn>(cur);
        g_pumpHooked = scc::PatchSlot(VT_Client, SLOT_Pump, reinterpret_cast<void*>(&Hook_Pump));
        if (cur != FN_Pump) Log("PumpMessages already wrapped by another plugin (%08lX): chained", cur);
    }
    if (!g_pumpHooked) g_rawGate.state = -1;
    g_installed = true;
    Apply();
    Log("Installed: RawInput %s, NoNegativeAccel %s, Smoothing %s, PadCameraSpeed %s", g_pumpHooked ? "ok" : "MISMATCH",
        St(g_accel.state), St(g_smooth.state), g_padHooked ? "ok" : "MISMATCH");
}

void LogConfig(const char* what) {
    Log("%s: Enable=%d RawInput=%d NoNegativeAccel=%d Smoothing=%d PadCameraSpeed=%.2f", what, g_cfg.enabled, g_cfg.raw,
        g_cfg.noNegAccel, g_cfg.smoothing, g_cfg.padSpeed);
}

}  // namespace

// Re-reads this mod's INI and applies every setting that can change while the game runs.
// Called by Conviction.Sync on the game thread whenever the INI changes. Returns 1.
// Every key is live; RawInput switches on the next PumpMessages.
extern "C" __declspec(dllexport) int __cdecl ConvictionReload() {
    if (!g_dir[0]) return 1;
    LoadConfig();
    Apply();
    LogConfig("Settings reloaded (Conviction.Sync)");
    return 1;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(module);
    if (!scc::IsGameProcess()) return TRUE;
    InitializeCriticalSection(&g_logLock);
    GetModuleFileNameA(module, g_dir, MAX_PATH);
    if (char* s = strrchr(g_dir, '\\')) *s = 0;
    snprintf(g_ini, sizeof(g_ini), "%s\\ConvictionInput.ini", g_dir);
    if (GetPrivateProfileIntA("Input", "Log", 1, g_ini)) g_log = scc::OpenLog(g_dir, "ConvictionInput");
    LoadConfig();
    LogConfig("ConvictionInput 1 loaded");
    Install();  // before WinMain: the window and the camera don't exist yet
    return TRUE;
}
