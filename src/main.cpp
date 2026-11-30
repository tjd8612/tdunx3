#include <windows.h>
#include <d3d11.h>
#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ================= dpi =================
#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 ((HANDLE)-4)
#endif

static void MakeDpiAware() {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (u) {
        auto fn = (BOOL(WINAPI*)(HANDLE))GetProcAddress(u, "SetProcessDpiAwarenessContext");
        if (fn && fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
    }
    SetProcessDPIAware();
}

// ================= capture =================
struct Frame {
    int w = 0, h = 0;
    std::vector<uint32_t> px;
    uint32_t at(int x, int y) const { return px[(size_t)y * w + x]; }
};

class Capture {
public:
    HWND game = nullptr;
    ~Capture() { Release(); }
    void Release() {
        if (bmp) { SelectObject(dc, old); DeleteObject(bmp); bmp = nullptr; }
        if (dc) { DeleteDC(dc); dc = nullptr; }
        w = h = 0;
    }
    bool Grab(int x, int y, int nw, int nh, Frame& out) {
        if (!game || !IsWindow(game) || nw <= 0 || nh <= 0) return false;
        if (!Ensure(nw, nh)) return false;
        HDC src = GetDC(game);
        BOOL ok = BitBlt(dc, 0, 0, nw, nh, src, x, y, SRCCOPY | CAPTUREBLT);
        ReleaseDC(game, src);
        if (!ok) return false;
        out.w = nw; out.h = nh;
        out.px.assign(bits, bits + (size_t)nw * nh);
        return true;
    }
private:
    bool Ensure(int nw, int nh) {
        if (dc && nw == w && nh == h) return true;
        Release();
        HDC screen = GetDC(game);
        dc = CreateCompatibleDC(screen);
        ReleaseDC(game, screen);
        if (!dc) return false;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = nw;
        bi.bmiHeader.biHeight = -nh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* p = nullptr;
        bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &p, nullptr, 0);
        if (!bmp) return false;
        old = SelectObject(dc, bmp);
        bits = (uint32_t*)p;
        w = nw; h = nh;
        return true;
    }
    HDC dc = nullptr; HBITMAP bmp = nullptr; HGDIOBJ old = nullptr;
    uint32_t* bits = nullptr; int w = 0, h = 0;
};

// ================= meter detection =================
struct MeterResult { bool valid = false, inZone = false; float marker = 0, zoneA = 0, zoneB = 0; };

static bool IsGreen(uint32_t p) {
    const int r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
    return g > 110 && g > r + 35 && g > b + 35;
}
static int Lum(uint32_t p) {
    const int r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
    return (r * 299 + g * 587 + b * 114) / 1000;
}

static MeterResult Analyze(const Frame& f, float tol, int mode) {
    MeterResult res;
    const bool horiz = f.w >= f.h;
    const int len = horiz ? f.w : f.h;
    const int cross = horiz ? f.h : f.w;
    if (len < 8 || cross < 2) return res;

    auto px = [&](int i, int c) { return horiz ? f.at(i, c) : f.at(c, i); };

    std::vector<float> green(len, 0.f), lum(len, 0.f);
    for (int i = 0; i < len; ++i) {
        int gc = 0; long ls = 0;
        for (int c = 0; c < cross; ++c) {
            const uint32_t p = px(i, c);
            if (IsGreen(p)) ++gc;
            ls += Lum(p);
        }
        green[i] = (float)gc / cross;
        lum[i] = (float)ls / cross;
    }

    int a = -1, b = -1, run = -1;
    for (int i = 0; i <= len; ++i) {
        const bool on = (i < len && green[i] > 0.30f);
        if (on && run < 0) run = i;
        if (!on && run >= 0) {
            if (a < 0 || (i - run) > (b - a)) { a = run; b = i; }
            run = -1;
        }
    }
    if (a < 0 || b - a < 3) return res;

    int mk = -1;
    if (mode == 1) {
        int best = 0;
        for (int i = 1; i < len - 1; ++i) {
            const int g = std::abs((int)lum[i + 1] - (int)lum[i - 1]);
            if (g > best) { best = g; mk = i; }
        }
    } else {
        std::vector<float> s = lum;
        std::nth_element(s.begin(), s.begin() + len / 2, s.end());
        float best = s[len / 2] + 35.f;
        for (int i = 0; i < len; ++i)
            if (lum[i] > best) { best = lum[i]; mk = i; }
    }
    if (mk < 0) return res;

    res.valid = true;
    res.zoneA = (float)a / len;
    res.zoneB = (float)b / len;
    res.marker = (float)mk / len;
    res.inZone = res.marker >= res.zoneA - tol && res.marker <= res.zoneB + tol;
    return res;
}

// ================= theme =================
struct Petal { float x, y, vy, sway, phase, size, rot; };

static void ApplySakura() {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 12; s.ChildRounding = 10; s.FrameRounding = 8;
    s.GrabRounding = 6; s.PopupRounding = 8; s.ScrollbarRounding = 8;
    s.WindowPadding = { 16, 16 }; s.FramePadding = { 10, 6 };
    s.ItemSpacing = { 10, 8 }; s.WindowBorderSize = 1;
    auto* c = s.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.09f, 0.06f, 0.09f, 0.95f);
    c[ImGuiCol_Border] = ImVec4(1, 0.72f, 0.80f, 0.35f);
    c[ImGuiCol_Text] = ImVec4(0.98f, 0.93f, 0.95f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.62f, 0.52f, 0.58f, 1);
    c[ImGuiCol_FrameBg] = ImVec4(0.20f, 0.12f, 0.16f, 1);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.30f, 0.17f, 0.23f, 1);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.36f, 0.20f, 0.27f, 1);
    c[ImGuiCol_CheckMark] = ImVec4(1, 0.65f, 0.78f, 1);
    c[ImGuiCol_SliderGrab] = ImVec4(1, 0.60f, 0.74f, 1);
    c[ImGuiCol_SliderGrabActive] = ImVec4(1, 0.75f, 0.85f, 1);
    c[ImGuiCol_Button] = ImVec4(0.28f, 0.15f, 0.21f, 1);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.44f, 0.22f, 0.32f, 1);
    c[ImGuiCol_ButtonActive] = ImVec4(0.55f, 0.28f, 0.40f, 1);
    c[ImGuiCol_Header] = ImVec4(0.30f, 0.16f, 0.22f, 1);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.42f, 0.21f, 0.30f, 1);
    c[ImGuiCol_HeaderActive] = ImVec4(0.50f, 0.25f, 0.36f, 1);
    c[ImGuiCol_Separator] = ImVec4(1, 0.72f, 0.80f, 0.22f);
    c[ImGuiCol_TitleBg] = ImVec4(0.16f, 0.09f, 0.13f, 1);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.16f, 0.09f, 0.13f, 1);
}

static void DrawPetals(std::vector<Petal>& v, ImVec2 size, float dt) {
    if (v.empty())
        for (int i = 0; i < 40; ++i)
            v.push_back({ (float)(rand() % (int)size.x), (float)(rand() % (int)size.y),
                          (float)(rand() % 30 + 14) / 10.f, (float)(rand() % 60) / 10.f,
                          (float)(rand() % 628) / 100.f, (float)(rand() % 6 + 5),
                          (float)(rand() % 628) / 100.f });

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    for (auto& p : v) {
        p.y += p.vy * dt * 60.f;
        p.phase += dt * 1.6f;
        p.x += sinf(p.phase) * p.sway * dt * 60.f;
        p.rot += dt * 1.2f;
        if (p.y > size.y + 20) { p.y = -20; p.x = (float)(rand() % (int)size.x); }
        if (p.x < -20) p.x = size.x + 20;
        if (p.x > size.x + 20) p.x = -20;
        const ImVec2 c(p.x, p.y);
        const float s = p.size, cs = cosf(p.rot) * s, sn = sinf(p.rot) * s;
        dl->AddQuadFilled({ c.x - cs, c.y - sn }, { c.x + sn, c.y - cs },
                          { c.x + cs, c.y + sn }, { c.x - sn, c.y + cs },
                          ImColor(1.0f, 0.74f, 0.82f, 0.55f));
    }
}

// ================= config =================
enum class Key { Mouse1 = 0, Space = 1, E = 2 };

struct Config {
    bool autoGreen = false, fullAuto = false, aimAssist = false;
    bool autoSteal = false, autoRebound = false, watermark = true;
    float tolerance = 0.06f, aimSmooth = 6.f, stealJitter = 35.f;
    int shootKey = 0, mode = 0;
    int mx = 0, my = 0, mw = 0, mh = 0;
    int hoopX = 0, hoopY = 0;
    bool hoopSet = false;
};

// ================= globals =================
static Config cfg;
static Capture cap;
static HWND g_game = nullptr, g_ovl = nullptr;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static IDXGISwapChain* g_swap = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static ID3D11ShaderResourceView* g_freeze = nullptr;
static bool g_menu = true, g_calib = false, g_aimCalib = false;
static ImVec2 g_dragA{}, g_dragB{};
static bool g_armed = false, g_wasHeld = false;
static ULONGLONG g_stealNext = 0, g_reboundUntil = 0, g_lost = 0;
static std::vector<Petal> g_petals;

// ================= helpers =================
static bool KeyDown(Key k) {
    if (k == Key::Mouse1) return (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    return (GetAsyncKeyState(k == Key::Space ? VK_SPACE : 'E') & 0x8000) != 0;
}

static void KeyInject(Key k, bool down) {
    INPUT in{};
    if (k == Key::Mouse1) {
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
    } else {
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = (k == Key::Space) ? VK_SPACE : 'E';
        in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
    }
    SendInput(1, &in, sizeof(in));
}

static void MouseMoveRel(int dx, int dy) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    in.mi.dx = dx; in.mi.dy = dy;
    SendInput(1, &in, sizeof(in));
}

static std::string CfgPath() {
    char buf[MAX_PATH];
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    std::string p(buf);
    return p.substr(0, p.find_last_of('\\')) + "\\tdunx.ini";
}

static void SaveCfg() {
    FILE* f = fopen(CfgPath().c_str(), "w");
    if (!f) return;
    fprintf(f, "%d %d %d %d %d %d\n%f %f %f\n%d %d\n%d %d %d %d\n%d %d %d\n",
        cfg.autoGreen, cfg.fullAuto, cfg.aimAssist, cfg.autoSteal, cfg.autoRebound, cfg.watermark,
        cfg.tolerance, cfg.aimSmooth, cfg.stealJitter, cfg.shootKey, cfg.mode,
        cfg.mx, cfg.my, cfg.mw, cfg.mh, cfg.hoopX, cfg.hoopY, cfg.hoopSet);
    fclose(f);
}

static void LoadCfg() {
    FILE* f = fopen(CfgPath().c_str(), "r");
    if (!f) return;
    fscanf(f, "%d %d %d %d %d %d\n%f %f %f\n%d %d\n%d %d %d %d\n%d %d %d",
        &cfg.autoGreen, &cfg.fullAuto, &cfg.aimAssist, &cfg.autoSteal, &cfg.autoRebound, &cfg.watermark,
        &cfg.tolerance, &cfg.aimSmooth, &cfg.stealJitter, &cfg.shootKey, &cfg.mode,
        &cfg.mx, &cfg.my, &cfg.mw, &cfg.mh, &cfg.hoopX, &cfg.hoopY, &cfg.hoopSet);
    fclose(f);
}

static void SyncToGame() {
    if (!g_game || !IsWindow(g_game)) {
        g_game = nullptr;
        for (HWND h = GetForegroundWindow(); h; h = GetWindow(h, GW_HWNDNEXT)) {
            wchar_t cls[64]{}, title[128]{};
            GetClassNameW(h, cls, 64);
            GetWindowTextW(h, title, 128);
            if (!_wcsicmp(cls, L"WINDOWSCLIENT") || wcsstr(title, L"Roblox")) { g_game = h; break; }
        }
        cap.game = g_game;
    }
    if (!g_game) return;
    RECT r{}; GetClientRect(g_game, &r);
    POINT p{ 0, 0 }; ClientToScreen(g_game, &p);
    MoveWindow(g_ovl, p.x, p.y, r.right, r.bottom, TRUE);
    SetWindowPos(g_ovl, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
}

static ID3D11ShaderResourceView* MakeTex(const Frame& f) {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = f.w; d.Height = f.h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM; d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA s{};
    s.pSysMem = f.px.data(); s.SysMemPitch = f.w * 4;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&d, &s, &tex))) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    g_dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    return srv;
}

// ================= game logic =================
static void ShotLogic() {
    if (cfg.mw <= 0 || cfg.mh <= 0) return;
    Frame f;
    if (!cap.Grab(cfg.mx, cfg.my, cfg.mw, cfg.mh, f)) return;

    const MeterResult r = Analyze(f, cfg.tolerance, cfg.mode);
    const Key shoot = (Key)cfg.shootKey;
    const bool held = KeyDown(shoot);

    if (cfg.fullAuto && !g_wasHeld && r.valid && !r.inZone) {
        KeyInject(shoot, true);
        if (cfg.aimAssist && cfg.hoopSet) {
            const int dx = (int)((cfg.hoopX - GetSystemMetrics(SM_CXSCREEN) / 2) / cfg.aimSmooth);
            const int dy = (int)((cfg.hoopY - GetSystemMetrics(SM_CYSCREEN) / 2) / cfg.aimSmooth);
            if (std::abs(dx) < 400 && std::abs(dy) < 400) MouseMoveRel(dx, dy);
        }
        g_armed = true;
    }
    g_wasHeld = held;

    if (g_armed && r.valid && r.inZone) {
        KeyInject(shoot, false);
        g_armed = false;
        g_lost = 0;
        if (cfg.autoRebound) g_reboundUntil = GetTickCount64() + 900;
    }
    if (g_armed && !r.valid) {
        if (!g_lost) g_lost = GetTickCount64();
        if (GetTickCount64() - g_lost > 400) { g_armed = false; g_lost = 0; }
    }
}

static void StealLogic() {
    if (!cfg.autoSteal) return;
    const ULONGLONG now = GetTickCount64();
    if (now < g_stealNext) return;
    INPUT in{};
    in.type = INPUT_KEYBOARD; in.ki.wVk = 'E';
    SendInput(1, &in, sizeof(in));
    in.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(in));
    g_stealNext = now + (ULONGLONG)(40 + rand() % (int)std::max(1.f, cfg.stealJitter));
}

static void ReboundLogic() {
    if (!cfg.autoRebound || GetTickCount64() > g_reboundUntil) return;
    static ULONGLONG next = 0;
    if (GetTickCount64() < next) return;
    INPUT in{};
    in.type = INPUT_KEYBOARD; in.ki.wVk = VK_SPACE;
    SendInput(1, &in, sizeof(in));
    in.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &in, sizeof(in));
    next = GetTickCount64() + 120;
}

// ================= ui =================
static void StartCalib(bool aim) {
    if (!g_game) return;
    RECT rc{};
    GetClientRect(g_game, &rc);
    Frame snap;
    if (!cap.Grab(0, 0, rc.right, rc.bottom, snap)) return;
    if (g_freeze) g_freeze->Release();
    g_freeze = MakeTex(snap);
    if (aim) g_aimCalib = true; else g_calib = true;
    g_menu = true;
    g_dragA = g_dragB = { 0, 0 };
}

static void DrawWatermark() {
    if (!cfg.watermark) return;
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    dl->AddText({ 19, 17 }, ImColor(0.35f, 0.05f, 0.14f, 0.9f), "tdunx.lol");
    dl->AddText({ 18, 16 }, ImColor(1.0f, 0.70f, 0.80f, 1.0f), "tdunx.lol");
    char stat[96];
    sprintf_s(stat, "auto green %s  |  %.0f fps",
        cfg.autoGreen ? (g_armed ? "ARMED" : "on") : "off", ImGui::GetIO().Framerate);
    dl->AddText({ 18, 34 }, ImColor(0.85f, 0.80f, 0.83f, 0.85f), stat);
}

static void DrawMenu() {
    ImGui::SetNextWindowSize({ 440, 520 }, ImGuiCond_FirstUseEver);
    ImGui::Begin("tdunx.lol", nullptr, ImGuiWindowFlags_NoCollapse);
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1, 0.72f, 0.82f, 1));
    ImGui::Text("practical basketball");
    ImGui::PopStyleColor();
    ImGui::Separator();

    ImGui::Checkbox("auto green", &cfg.autoGreen);
    ImGui::Checkbox("full auto (press + release)", &cfg.fullAuto);
    ImGui::SliderFloat("zone tolerance", &cfg.tolerance, 0.f, 0.20f, "%.2f");
    ImGui::Combo("shoot key", &cfg.shootKey, "left mouse\0space\0e\0");
    ImGui::Combo("meter mode", &cfg.mode, "sliding marker\0fill edge\0");

    ImGui::Separator();
    ImGui::Checkbox("hoop aim assist", &cfg.aimAssist);
    ImGui::SliderFloat("aim smooth", &cfg.aimSmooth, 1.f, 20.f, "%.1f");

    ImGui::Separator();
    ImGui::Checkbox("auto steal (spam e)", &cfg.autoSteal);
    ImGui::SliderFloat("steal jitter", &cfg.stealJitter, 0.f, 150.f, "%.0f ms");
    ImGui::Checkbox("auto rebound", &cfg.autoRebound);
    ImGui::Checkbox("watermark", &cfg.watermark);

    ImGui::Separator();
    if (ImGui::Button("calibrate meter [F4]", { 195, 0 })) StartCalib(false);
    ImGui::SameLine();
    if (ImGui::Button("calibrate hoop [F5]", { 195, 0 })) StartCalib(true);

    ImGui::TextDisabled("meter: %d,%d %dx%d", cfg.mx, cfg.my, cfg.mw, cfg.mh);
    if (cfg.hoopSet) ImGui::TextDisabled("hoop: %d,%d", cfg.hoopX, cfg.hoopY);

    ImGui::Separator();
    if (ImGui::Button("save config", { 195, 0 })) SaveCfg();
    ImGui::SameLine();
    if (ImGui::Button("exit", { 195, 0 })) PostQuitMessage(0);
    ImGui::End();
}

static void DrawCalibration() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    if (g_freeze) dl->AddImage((ImTextureID)g_freeze, { 0, 0 }, size);

    const ImVec2 m = ImGui::GetIO().MousePos;
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (g_dragA.x == 0 && g_dragA.y == 0) g_dragA = m;
        g_dragB = m;
    }
    if (g_dragA.x || g_dragA.y) {
        dl->AddRect(g_dragA, g_dragB, ImColor(1.0f, 0.55f, 0.72f, 1.0f), 0, 0, 2.0f);
        dl->AddRectFilled(g_dragA, g_dragB, ImColor(1.0f, 0.55f, 0.72f, 0.12f));
    }
    dl->AddText({ 20, 20 }, ImColor(1.0f, 0.8f, 0.85f, 1.0f),
        g_calib ? "drag a box over the SHOT METER   enter = confirm   esc = cancel"
                : "click the CENTER OF THE HOOP   enter = confirm   esc = cancel");

    if (GetAsyncKeyState(VK_ESCAPE) & 1) { g_calib = g_aimCalib = false; g_dragA = g_dragB = { 0, 0 }; }
    if (GetAsyncKeyState(VK_RETURN) & 1) {
        if (g_calib && g_dragA.x != g_dragB.x) {
            cfg.mx = (int)std::min(g_dragA.x, g_dragB.x);
            cfg.my = (int)std::min(g_dragA.y, g_dragB.y);
            cfg.mw = (int)std::abs(g_dragB.x - g_dragA.x);
            cfg.mh = (int)std::abs(g_dragB.y - g_dragA.y);
            SaveCfg();
        }
        if (g_aimCalib) {
            cfg.hoopX = (int)g_dragB.x;
            cfg.hoopY = (int)g_dragB.y;
            cfg.hoopSet = true;
            SaveCfg();
        }
        g_calib = g_aimCalib = false;
        g_dragA = g_dragB = { 0, 0 };
    }
}

// ================= frame =================
static void Render() {
    static bool loaded = false;
    if (!loaded) { LoadCfg(); loaded = true; }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    SyncToGame();

    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const float dt = ImGui::GetIO().DeltaTime;
    DrawPetals(g_petals, size, dt);

    const bool interactive = g_menu || g_calib || g_aimCalib;
    static bool wasInteractive = true;
    if (interactive != wasInteractive) {
        LONG ex = GetWindowLongW(g_ovl, GWL_EXSTYLE);
        SetWindowLongW(g_ovl, GWL_EXSTYLE, interactive ? (ex & ~WS_EX_TRANSPARENT) : (ex | WS_EX_TRANSPARENT));
        wasInteractive = interactive;
    }

    if (GetAsyncKeyState(VK_INSERT) & 1) g_menu = !g_menu;
    if (!g_calib && !g_aimCalib) {
        if (GetAsyncKeyState(VK_F4) & 1) StartCalib(false);
        if (GetAsyncKeyState(VK_F5) & 1) StartCalib(true);
    }

    if (g_game && !g_calib && !g_aimCalib) {
        if (cfg.autoGreen) ShotLogic();
        StealLogic();
        ReboundLogic();
    }

    if (g_calib || g_aimCalib) DrawCalibration();
    if (g_menu && !g_calib && !g_aimCalib) DrawMenu();
    DrawWatermark();

    ImGui::Render();
    if (!g_rtv) { g_swap->Present(1, 0); return; }
    const float clear[4]{ 0, 0, 0, 0 };
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    g_ctx->ClearRenderTargetView(g_rtv, clear);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    g_swap->Present(1, 0);
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }

    if (m == WM_SIZE && g_swap && g_ctx) {
        const UINT nw = LOWORD(l), nh = HIWORD(l);
        if (nw && nh) {
            g_ctx->OMSetRenderTargets(0, nullptr, nullptr);
            if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
            if (SUCCEEDED(g_swap->ResizeBuffers(0, nw, nh, DXGI_FORMAT_UNKNOWN, 0))) {
                ID3D11Texture2D* back = nullptr;
                if (SUCCEEDED(g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back)) && back) {
                    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
                    back->Release();
                }
            }
        }
    }

    if (g_menu && ImGui_ImplWin32_WndProcHandler(h, m, w, l)) return true;
    return DefWindowProcW(h, m, w, l);
}

static bool InitD3D() {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = g_ovl;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &sd, &g_swap, &g_dev, nullptr, &g_ctx))) return false;
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    if (!back) return false;
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
    return true;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    MakeDpiAware();

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"tdunx_ovl";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    g_ovl = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_LAYERED,
        L"tdunx_ovl", L"tdunx.lol", WS_POPUP, 0, 0, 1920, 1080,
        nullptr, nullptr, hInst, nullptr);
    SetLayeredWindowAttributes(g_ovl, 0, 255, LWA_ALPHA);
    ShowWindow(g_ovl, SW_SHOW);

    if (!InitD3D()) return 1;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 18.0f)) {
        io.Fonts->AddFontDefault();
        io.FontGlobalScale = 1.6f;
    }

    ApplySakura();
    ImGui_ImplWin32_Init(g_ovl);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    MSG msg{};
    while (msg.message != WM_QUIT) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Render();
    }
    SaveCfg();
    return 0;
}
