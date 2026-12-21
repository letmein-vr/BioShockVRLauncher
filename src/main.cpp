// BioShock VR launcher: edits the VR mod's settings (BioshockVR.ini), prepares the game's config and starts the game.
// Single exe, Dear ImGui on D3D11.
#include "core.hpp"
#include "resource.h"

#include <commdlg.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <windowsx.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <backends/imgui_impl_dx11.h>
#include <backends/imgui_impl_win32.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <functional>
#include <iterator>
#include <mutex>
#include <thread>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// =====================================================================================================================
// layout (logical pixels, multiplied by g_scale); tools\make_assets.ps1 composes the background around it
static constexpr float BASE_W = 1280, BASE_H = 672, TOPBAR_H = 40, MARGIN = 24, PANEL_W = 560;

static float g_scale = 1.0f;
static int g_width = 1280, g_height = 672;
static HWND g_hwnd = nullptr;
static ID3D11Device* g_dev = nullptr;
static ID3D11DeviceContext* g_ctx = nullptr;
static IDXGISwapChain* g_swap = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static ID3D11ShaderResourceView* g_bg = nullptr;
static ImFont *g_fontBody = nullptr, *g_fontHeader = nullptr, *g_fontTab = nullptr, *g_fontBig = nullptr, *g_fontSmall = nullptr;

static float S(float v) { return v * g_scale; }

// Rapture: brass and cream over deep-sea teal.
static const ImVec4 BRASS{0.76f, 0.57f, 0.28f, 1}, BRASS_HI{0.93f, 0.77f, 0.46f, 1}, BRASS_LO{0.42f, 0.29f, 0.13f, 1};
static const ImVec4 CREAM{0.95f, 0.92f, 0.83f, 1}, DIM{0.62f, 0.70f, 0.69f, 1}, INK{0.10f, 0.07f, 0.03f, 1};
static const ImVec4 GOOD{0.49f, 0.85f, 0.74f, 1}, BAD{1.0f, 0.50f, 0.40f, 1};
static ImU32 col(ImVec4 c, float a = 1) { c.w *= a * (ImGui::GetCurrentContext() ? ImGui::GetStyle().Alpha : 1); return ImGui::ColorConvertFloat4ToU32(c); }

// =====================================================================================================================
// state
struct App {
    Prefs prefs;
    GameInfo game;
    IniText ini;
    Settings settings;
    bool iniLoaded = false;

    std::atomic<bool> gameRunning{false}, vrRunning{false}, busy{false}, quit{false}, closeWhenDone{false};
    bool wasRunning = false;
    std::thread poller, worker;

    std::mutex statusMutex;
    std::string status;
    bool statusError = false;

    void say(const std::string& s, bool error = false) {
        std::lock_guard lk(statusMutex);
        if (s != status) logLine((error ? "error: " : "status: ") + s);
        status = s;
        statusError = error;
    }
};
static App g_app;

// keepEdits: options changed here but not saved yet stay as they are; the rest comes from the file.
static void reload(bool keepEdits = false) {
    std::vector<std::pair<const char*, float>> edits;
    if (keepEdits)
        for (auto& o : g_app.settings.options)
            if (o.dirty()) edits.emplace_back(o.id, o.v);
    g_app.game = findGame(g_app.prefs);
    std::string err;
    g_app.iniLoaded = g_app.game.modFiles && g_app.ini.load(g_app.game.modIni(), err);
    if (g_app.iniLoaded) g_app.settings.read(g_app.ini);
    for (auto& [id, v] : edits) g_app.settings[id].v = v;
    auto problem = !err.empty() ? err : g_app.game.problem();
    g_app.say(problem.empty() ? "Ready. Would you kindly put on your headset?" : problem, !problem.empty());
}

// Re-reads the file first, so anything the mod saved itself since (grip tuning, HUD size) is kept.
static bool saveSettings(std::string& err) {
    if (!g_app.iniLoaded || !g_app.settings.dirty()) return true;
    IniText fresh;
    if (!fresh.load(g_app.game.modIni(), err)) return false;
    g_app.settings.write(fresh);
    if (!fresh.save(g_app.game.modIni(), err) || !g_app.settings.writeGame(fresh, err)) return false;
    g_app.ini = fresh;
    for (auto& o : g_app.settings.options) o.saved = o.v;
    logLine("settings saved");
    return true;
}

static bool waitFor(int seconds, const std::function<bool()>& cond) {
    for (int t = 0; t < seconds * 4 && !g_app.quit; ++t) {
        if (cond()) return true;
        Sleep(250);
    }
    return false;
}

static void launchWorker(GameInfo game, bool closeAfter) {
    std::string err;
    DWORD pid = 0;
    g_app.say(game.steam ? "Starting BioShock through Steam..." : "Starting BioShock...");
    if (!launchGame(game, err)) {
        g_app.say(err, true);
    } else if (!waitFor(120, [&] { return (pid = findGameProcess()) != 0; })) {
        g_app.say("BioShock did not start. Check Steam for a message, then try again.", true);
    } else {
        g_app.say("BioShock is starting. Loading VR...");
        if (!waitFor(45, [&] { return processHasModule(pid, MOD_DLL) || findGameProcess() != pid; }) || findGameProcess() != pid)
            g_app.say(findGameProcess() == pid ? "BioShock started, but the VR mod did not load. See the logs in the Tools tab."
                                               : "BioShock closed while starting. See the logs in the Tools tab.", true);
        else {
            g_app.say("VR is running. Welcome to Rapture.");
            if (closeAfter && !g_app.quit) {
                Sleep(2500);
                g_app.closeWhenDone = true;
            }
        }
    }
    g_app.busy = false;
}

static void onLaunch() {
    std::string err;
    reload(true); // Setup.bat or the mod may have written the file since
    if (auto p = g_app.game.problem(); !p.empty()) return g_app.say(p, true);
    if (!g_app.iniLoaded || !saveSettings(err) || !syncGameConfig(g_app.ini, err)) return g_app.say(err, true);
    if (g_app.worker.joinable()) g_app.worker.join();
    g_app.busy = true;
    g_app.worker = std::thread(launchWorker, g_app.game, g_app.prefs.closeAfterLaunch);
}

static void pollerThread() {
    while (!g_app.quit) {
        DWORD pid = findGameProcess();
        g_app.vrRunning = pid && processHasModule(pid, MOD_DLL);
        g_app.gameRunning = pid != 0;
        for (int i = 0; i < 10 && !g_app.quit; ++i) Sleep(100);
    }
}

// =====================================================================================================================
// D3D / images
template <typename T> struct ComPtr {
    T* p = nullptr;
    ~ComPtr() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() { return p; }
    operator T*() { return p; }
};

static void createRenderTarget() {
    ComPtr<ID3D11Texture2D> back;
    if (SUCCEEDED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back.p)))) g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
}
static void cleanupRenderTarget() {
    if (g_rtv) g_rtv->Release();
    g_rtv = nullptr;
}

static bool createDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    for (auto type : {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP})
        if (SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, levels, 2, D3D11_SDK_VERSION, &sd, &g_swap,
                                                    &g_dev, nullptr, &g_ctx))) {
            createRenderTarget();
            return true;
        }
    return false;
}

static ID3D11ShaderResourceView* loadBackground(int w, int h) {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_BACKGROUND), RT_RCDATA);
    HGLOBAL hg = res ? LoadResource(nullptr, res) : nullptr;
    auto data = hg ? static_cast<BYTE*>(LockResource(hg)) : nullptr;
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    ComPtr<IWICBitmapScaler> scaler;
    std::vector<BYTE> px(static_cast<size_t>(w) * h * 4);
    if (!data || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f.p))) ||
        FAILED(f->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(data, SizeofResource(nullptr, res))) ||
        FAILED(f->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) || FAILED(f->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
        FAILED(f->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(conv, w, h, WICBitmapInterpolationModeHighQualityCubic)) ||
        FAILED(scaler->CopyPixels(nullptr, w * 4, static_cast<UINT>(px.size()), px.data())))
        return nullptr;
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = td.ArraySize = td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd{px.data(), static_cast<UINT>(w * 4), 0};
    ComPtr<ID3D11Texture2D> tex;
    ID3D11ShaderResourceView* srv = nullptr;
    if (SUCCEEDED(g_dev->CreateTexture2D(&td, &sd, &tex))) g_dev->CreateShaderResourceView(tex, nullptr, &srv);
    return srv;
}

// --shot: the launcher's own frame as a PNG (used to check the layout without showing a window).
static bool savePng(const std::wstring& path) {
    ComPtr<ID3D11Texture2D> back, st;
    if (FAILED(g_swap->GetBuffer(0, IID_PPV_ARGS(&back.p)))) return false;
    D3D11_TEXTURE2D_DESC td;
    back->GetDesc(&td);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = td.MiscFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(g_dev->CreateTexture2D(&td, nullptr, &st))) return false;
    g_ctx->CopyResource(st, back);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) return false;
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICBitmap> bmp;
    ComPtr<IWICFormatConverter> conv;
    ComPtr<IWICStream> s;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fr;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    bool ok = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f.p))) &&
              SUCCEEDED(f->CreateBitmapFromMemory(td.Width, td.Height, GUID_WICPixelFormat32bppRGBA, m.RowPitch,
                                                  m.RowPitch * td.Height, static_cast<BYTE*>(m.pData), &bmp)) &&
              SUCCEEDED(f->CreateFormatConverter(&conv)) &&
              SUCCEEDED(conv->Initialize(bmp, fmt, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) &&
              SUCCEEDED(f->CreateStream(&s)) && SUCCEEDED(s->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(s, WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&fr, nullptr)) &&
              SUCCEEDED(fr->Initialize(nullptr)) && SUCCEEDED(fr->SetSize(td.Width, td.Height)) &&
              SUCCEEDED(fr->SetPixelFormat(&fmt)) && SUCCEEDED(fr->WriteSource(conv, nullptr)) && SUCCEEDED(fr->Commit()) &&
              SUCCEEDED(enc->Commit());
    g_ctx->Unmap(st, 0);
    return ok;
}

// =====================================================================================================================
// widgets
static void Tooltip(const char* help) {
    if (!help || !*help || !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled | ImGuiHoveredFlags_DelayShort)) return;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {S(12), S(9)});
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(S(330));
    ImGui::TextUnformatted(help);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
    ImGui::PopStyleVar();
}

// An Art Deco plate: dark glass, a double brass line with stepped corners, and rivets.
static void DecoPlate(ImDrawList* dl, ImVec2 a, ImVec2 b, float alpha) {
    auto stepped = [&](float in, float st) {
        ImVec2 p{a.x + in, a.y + in}, q{b.x - in, b.y - in};
        const ImVec2 pts[] = {{p.x + st, p.y}, {q.x - st, p.y}, {q.x - st, p.y + st}, {q.x, p.y + st},
                              {q.x, q.y - st}, {q.x - st, q.y - st}, {q.x - st, q.y}, {p.x + st, q.y},
                              {p.x + st, q.y - st}, {p.x, q.y - st}, {p.x, p.y + st}, {p.x + st, p.y + st}};
        for (auto& v : pts) dl->PathLineTo(v);
    };
    const float st = S(9);
    ImU32 fill = IM_COL32(3, 20, 28, static_cast<int>(255 * alpha));
    dl->AddRectFilled({a.x + st, a.y}, {b.x - st, a.y + st}, fill);
    dl->AddRectFilled({a.x, a.y + st}, {b.x, b.y - st}, fill);
    dl->AddRectFilled({a.x + st, b.y - st}, {b.x - st, b.y}, fill);
    stepped(0, st);
    dl->PathStroke(col(BRASS), ImDrawFlags_Closed, S(1.6f));
    stepped(S(5), st);
    dl->PathStroke(col(BRASS, 0.38f), ImDrawFlags_Closed, S(1));
    for (float x : {a.x + S(4), b.x - S(4)})
        for (float y : {a.y + S(4), b.y - S(4)}) {
            dl->AddCircleFilled({x, y}, S(2.6f), col(BRASS), 12);
            dl->AddCircleFilled({x - S(0.6f), y - S(0.6f)}, S(1.1f), col(BRASS_HI), 8);
        }
}

static void Header(const char* text, bool first = false) {
    if (!first) ImGui::Dummy({0, S(8)});
    ImGui::PushFont(g_fontHeader);
    ImGui::TextColored(BRASS_HI, "%s", text);
    ImGui::PopFont();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x, y = p.y + S(1);
    auto dl = ImGui::GetWindowDrawList();
    dl->AddRectFilledMultiColor({p.x + S(14), y}, {p.x + w, y + S(1.4f)}, col(BRASS), col(BRASS, 0), col(BRASS, 0), col(BRASS));
    dl->AddQuadFilled({p.x, y + S(0.7f)}, {p.x + S(5), y - S(4.3f)}, {p.x + S(10), y + S(0.7f)}, {p.x + S(5), y + S(5.7f)}, col(BRASS));
    ImGui::Dummy({0, S(8)});
}

static void Note(const char* text) {
    ImGui::PushStyleColor(ImGuiCol_Text, DIM);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

static bool Switch(const char* label, bool on, const char* help) {
    float h = ImGui::GetFrameHeight(), w = ImGui::GetContentRegionAvail().x;
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ImGui::InvisibleButton("##row", {w, h}), hov = ImGui::IsItemHovered();
    Tooltip(help);
    auto dl = ImGui::GetWindowDrawList();
    float* anim = ImGui::GetStateStorage()->GetFloatRef(ImGui::GetID("anim"), on ? 1.0f : 0.0f);
    *anim += ((on ? 1.0f : 0.0f) - *anim) * std::min(1.0f, ImGui::GetIO().DeltaTime * 14);
    if (hov) dl->AddRectFilled(p, {p.x + w, p.y + h}, IM_COL32(255, 255, 255, 12), S(3));
    float th = S(20), tw = S(40);
    ImVec2 t{p.x + w - tw - S(2), p.y + (h - th) / 2};
    dl->AddRectFilled(t, {t.x + tw, t.y + th}, col(ImLerp(ImVec4(0.07f, 0.17f, 0.21f, 1), BRASS_LO, *anim)), th / 2);
    dl->AddRect(t, {t.x + tw, t.y + th}, col(ImLerp(ImVec4(0.30f, 0.42f, 0.44f, 1), BRASS, *anim)), th / 2, 0, S(1.3f));
    ImVec2 k{t.x + th / 2 + (tw - th) * *anim, t.y + th / 2};
    dl->AddCircleFilled(k, th / 2 - S(3.5f), col(ImLerp(ImVec4(0.50f, 0.60f, 0.61f, 1), BRASS_HI, *anim)), 24);
    dl->AddText({p.x + S(4), p.y + (h - ImGui::GetTextLineHeight()) / 2}, ImGui::GetColorU32(ImGuiCol_Text), label);
    return clicked;
}

static void RowLabel(const char* label, const char* help) {
    ImVec2 p = ImGui::GetCursorPos();
    float w = ImGui::GetContentRegionAvail().x;
    ImGui::SetCursorPos({p.x + S(4), p.y + (ImGui::GetFrameHeight() - ImGui::GetTextLineHeight()) / 2});
    ImGui::TextUnformatted(label);
    Tooltip(help);
    ImGui::SetCursorPos({p.x + w * 0.47f, p.y});
    ImGui::SetNextItemWidth(w * 0.53f - S(2));
}

static void Draw(const char* id, bool enabled = true, bool sub = false) {
    Option& o = g_app.settings[id];
    ImGui::BeginDisabled(!enabled);
    if (sub) ImGui::Indent(S(18));
    ImGui::PushID(id);
    if (o.type == OptType::Toggle) {
        if (Switch(o.label, o.on(), o.help)) o.v = o.on() ? 0.0f : 1.0f;
    } else if (o.type == OptType::Choice) {
        RowLabel(o.label, o.help);
        int cur = static_cast<int>(o.v);
        if (ImGui::BeginCombo("##v", cur < 0 ? "Custom (from the ini)" : o.choices[cur].label)) {
            for (int i = 0; i < static_cast<int>(o.choices.size()); ++i)
                if (ImGui::Selectable(o.choices[i].label, i == cur)) o.v = static_cast<float>(i);
            ImGui::EndCombo();
        }
        Tooltip(o.help);
    } else {
        RowLabel(o.label, o.help);
        // The value sits beside the track, where the handle cannot cover it.
        float valueW = S(64);
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - S(2) - valueW);
        ImGui::SliderFloat("##v", &o.v, static_cast<float>(o.mn), static_cast<float>(o.mx), "", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoInput);
        Tooltip(o.help);
        char txt[32];
        snprintf(txt, sizeof(txt), o.fmt, o.v);
        // Keep what is saved equal to what is shown.
        if (ImGui::IsItemEdited()) {

            o.v = static_cast<float>(atof(txt));
        }
        ImVec2 r1 = ImGui::GetItemRectMax(), r0 = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddText({r1.x + valueW - ImGui::CalcTextSize(txt).x, r0.y + (r1.y - r0.y - ImGui::GetTextLineHeight()) / 2},
                                            col(CREAM), txt);
    }
    ImGui::PopID();
    if (sub) ImGui::Unindent(S(18));
    ImGui::EndDisabled();
}

static bool LaunchButton(const char* label, ImVec2 sz, bool enabled) {
    ImGui::BeginDisabled(!enabled);
    ImVec2 a = ImGui::GetCursorScreenPos(), b{a.x + sz.x, a.y + sz.y};
    bool clicked = ImGui::InvisibleButton("##launch", sz), hov = ImGui::IsItemHovered(), held = ImGui::IsItemActive();
    ImGui::EndDisabled();
    auto dl = ImGui::GetWindowDrawList();
    float al = enabled ? 1.0f : 0.40f, boost = held ? -0.06f : hov ? 0.10f : 0.0f;
    auto tone = [&](ImVec4 c) { return col({ImSaturate(c.x + boost), ImSaturate(c.y + boost), ImSaturate(c.z + boost), 1}, al); };
    if (enabled) {
        float pulse = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 2.2f);
        for (int i = 4; i > 0; --i) {
            float g = S(2.0f * i);
            dl->AddRectFilled({a.x - g, a.y - g}, {b.x + g, b.y + g}, col(BRASS_HI, 0.025f + 0.025f * pulse + (hov ? 0.03f : 0)), S(6) + g);
        }
    }
    float mid = a.y + sz.y * 0.5f;
    ImU32 t = tone({0.93f, 0.77f, 0.47f, 1}), m = tone({0.78f, 0.58f, 0.29f, 1}), l = tone({0.56f, 0.38f, 0.17f, 1});
    dl->AddRectFilledMultiColor(a, {b.x, mid}, t, t, m, m);
    dl->AddRectFilledMultiColor({a.x, mid}, b, m, m, l, l);
    dl->AddRect(a, b, col({0.99f, 0.88f, 0.62f, 1}, al), 0, 0, S(1.5f));
    dl->AddRect({a.x + S(5), a.y + S(5)}, {b.x - S(5), b.y - S(5)}, col(INK, 0.45f * al), 0, 0, S(1));
    ImGui::PushFont(g_fontBig);
    ImVec2 ts = ImGui::CalcTextSize(label);
    ImVec2 tp{a.x + (sz.x - ts.x) / 2, a.y + (sz.y - ts.y) / 2};
    dl->AddText({tp.x, tp.y + S(1)}, col({1, 0.92f, 0.72f, 0.45f}, al), label);
    dl->AddText(tp, col(INK, enabled ? 1.0f : 0.7f), label);
    ImGui::PopFont();
    for (float s : {-1.0f, 1.0f}) { // deco chevrons either side of the text
        float x = a.x + sz.x / 2 + s * (ts.x / 2 + S(22));
        for (int i = 0; i < 3; ++i) {
            float cx = x + s * S(8.0f * i), h = S(8.0f - 1.5f * i);
            dl->AddLine({cx, mid - h}, {cx, mid + h}, col(INK, 0.75f * al), S(2));
        }
    }
    return clicked && enabled;
}

// =====================================================================================================================
// tabs
static void TabComfort() {
    auto& s = g_app.settings;
    Header("Turning and walking", true);
    Draw("Turn");
    Draw(s["Turn"].v == 1 ? "SnapTurnDegrees" : "GameTurnSpeed", true, true);
    Draw("MovementMode");
    Header("Comfort");
    Draw("DisableHeadBob");
    Draw("CutsceneTheater");
    Header("Your body");
    Draw("CameraHeightOffset");
    Draw("EyeSeparation");
}
static void TabDisplay() {
    auto& s = g_app.settings;
    Header("Picture", true);
    Draw("Resolution");
    Draw("Anisotropy");
    if (s["Resolution"].v != 2) Note("Weapon positions were tuned at 2750 x 2850. At other sizes guns can sit a little differently in your hand.");
    Header("HUD");
    Draw("HudWidthDeg");
    Draw("HudPitchDeg");
    Draw("HudDistance");
    Draw("QuestArrow");
    Header("Aiming dot");
    Draw("EnableCrosshair");
    Draw("CrosshairSize", s["EnableCrosshair"].on(), true);
    Header("Main menu and cutscene screen");
    Draw("MenuScreenSize");
    Draw("MenuScreenDistance");
}
static void TabMenus() {
    auto& s = g_app.settings;
    Header("Weapon and plasmid wheel", true);
    Draw("Radial");
    Draw("RadialHandSize", s["Radial"].v == 2, true);
    Header("Menus in the world");
    Draw("Panels");
    bool on = s["Panels"].v != 0;
    Draw("PanelWidth", on && s["PanelWorldLock"].on(), true);
    Draw("PanelDistance", on && s["PanelWorldLock"].on(), true);
    Draw("PanelWorldLock", on, true);
    Draw("PanelLiveWorld", on, true);
    Draw("PanelTextured", on, true);
}
static void TabControls() {
    auto& s = g_app.settings;
    Header("Weapons", true);
    Draw("LeftHanded");
    Draw("LeftHandedSwapSticks", s["LeftHanded"].v == 1, true);
    Draw("HeadAimAlways");
    Draw("TwoHandGrip");
    Draw("TwoHandToggle", s["TwoHandGrip"].on(), true);
    Draw("SwingEnabled");
    Draw("SwingThreshold", s["SwingEnabled"].on(), true);
    Header("Vibration");
    Draw("HapticRecoil");
    Draw("HapticGrabZone");
    Header("Controllers");
    Draw("ControllerDpadModifier");
    Draw("ControllerPauseChord");
    Draw("ControllerDeadzone");
    Draw("GripThreshold");
}

// ---------------------------------------------------------------------------------------------------------------------
// The controls page: a drawing of the Quest 3 controllers with what each part does. It follows the mod's own mapping
// (Input\InputHook.cpp) and the settings that change it, so it is right for left-handed play as well.
struct Callout {
    const char* part;
    std::string action; // up to two lines
    ImVec2 at;          // on the controller, for the left one; mirrored for the right
};

static void DrawController(ImDrawList* dl, ImVec2 c, float m, bool menu) {
    auto P = [&](float x, float y) { return ImVec2{c.x + S(x) * m, c.y + S(y)}; };
    const ImU32 line = col(BRASS), body = IM_COL32(16, 44, 54, 255), top = IM_COL32(24, 60, 71, 255), dark = IM_COL32(6, 24, 31, 255);
    // trigger, behind the face
    dl->PathLineTo(P(-26, -44));
    dl->PathBezierCubicCurveTo(P(-24, -74), P(16, -78), P(24, -46));
    dl->PathFillConvex(dark);
    dl->PathLineTo(P(-26, -44));
    dl->PathBezierCubicCurveTo(P(-24, -74), P(16, -78), P(24, -46));
    dl->PathStroke(line, 0, S(1.5f));
    // handle, leaning towards the palm
    const ImVec2 h[] = {P(-30, 26), P(30, 26), P(27, 70), P(16, 128), P(-14, 128), P(-25, 70)};
    dl->AddConvexPolyFilled(h, 6, body);
    dl->AddPolyline(h, 6, line, ImDrawFlags_Closed, S(1.5f));
    // grip button on the inner edge
    const ImVec2 g[] = {P(24, 50), P(33, 54), P(28, 92), P(18, 92)};
    dl->AddConvexPolyFilled(g, 4, dark);
    dl->AddPolyline(g, 4, line, ImDrawFlags_Closed, S(1.5f));
    // face
    dl->AddCircleFilled(P(0, 0), S(50), top, 64);
    dl->AddCircle(P(0, 0), S(50), line, 64, S(1.8f));
    dl->AddCircle(P(0, 0), S(45), col(BRASS, 0.3f), 64, S(1));
    // thumbstick
    dl->AddCircleFilled(P(-16, -4), S(18), dark, 40);
    dl->AddCircle(P(-16, -4), S(18), line, 40, S(1.4f));
    dl->AddCircleFilled(P(-16, -4), S(11.5f), body, 32);
    dl->AddCircle(P(-16, -4), S(11.5f), col(BRASS_HI, 0.8f), 32, S(1.2f));
    // face buttons
    const char* names[2] = {m > 0 ? "Y" : "B", m > 0 ? "X" : "A"};
    const ImVec2 bp[2] = {P(16, -26), P(26, -3)};
    ImGui::PushFont(g_fontSmall);
    for (int i = 0; i < 2; ++i) {
        dl->AddCircleFilled(bp[i], S(9.5f), dark, 28);
        dl->AddCircle(bp[i], S(9.5f), line, 28, S(1.3f));
        ImVec2 t = ImGui::CalcTextSize(names[i]);
        dl->AddText({bp[i].x - t.x / 2, bp[i].y - t.y / 2}, col(CREAM), names[i]);
    }
    ImGui::PopFont();
    // menu button (left) / Meta button (right), and the thumbrest
    dl->AddCircleFilled(P(-6, 32), S(4.5f), dark, 16);
    dl->AddCircle(P(-6, 32), S(4.5f), col(BRASS, menu ? 1.0f : 0.45f), 16, S(1.2f));
    dl->AddCircleFilled(P(19, 24), S(8.5f), IM_COL32(38, 80, 90, 255), 24);
    dl->AddCircle(P(19, 24), S(8.5f), col(BRASS, 0.55f), 24, S(1));
}

static void TabButtons() {
    auto& s = g_app.settings;
    auto iniOn = [](const char* key, int def) { return atoi(g_app.ini.get(key).value_or(std::to_string(def)).c_str()); };
    const bool lefty = s["LeftHanded"].v == 1, swapSticks = lefty && s["LeftHandedSwapSticks"].on();
    const bool chord = s["ControllerPauseChord"].on(), twoHand = s["TwoHandGrip"].on();
    const bool jumpClick = iniOn("JumpOnR3", 1) != 0 || chord, altLayout = iniOn("ControllerLayout", 0) == 1;
    const bool flip = iniOn("ControllerDpadFlip", 0) != 0;
    int mod = iniOn("ControllerDpadModifier", 1); // 3 (left grip) has no entry in the launcher
    if (s["ControllerDpadModifier"].v >= 0) mod = atoi(s["ControllerDpadModifier"].choices[static_cast<int>(s["ControllerDpadModifier"].v)].values[0].second);

    // "left" and "right" below are the game's; left-handed mode swaps which controller they are on.
    const int gameLeft = lefty ? 1 : 0;
    const int walkSide = swapSticks ? 1 : 0;
    const int modGame = mod == 4 || mod == 3 || (mod == 1 && flip) ? 0 : 1;
    const int modSide = modGame == 0 ? gameLeft : 1 - gameLeft;

    std::vector<Callout> rows[2];
    std::string useButton, backButton, chordButtons;
    for (int side = 0; side < 2; ++side) {
        const bool plasmid = side == gameLeft;
        auto& r = rows[side];
        std::string low = plasmid ? (altLayout ? "Use / pick up" : "Reload / EVE hypo\nHack a machine") : (altLayout ? "Jump" : "Use / pick up");
        std::string high = plasmid ? (altLayout ? "First aid kit" : "Jump") : (altLayout ? "Reload / EVE hypo\nHack a machine" : "First aid kit");
        const char *lowName = side ? "A" : "X", *highName = side ? "B" : "Y";
        if (plasmid) chordButtons = std::string(lowName) + "+" + highName;
        else {
            useButton = lowName;
            backButton = highName;
        }
        std::string click = plasmid ? "crouch" : mod == 2 ? "D-pad (below)" : jumpClick ? "jump" : "zoom";
        r.push_back({"TRIGGER", plasmid ? "Use plasmid" : "Fire weapon", {-4, -60}});
        r.push_back({side ? "B BUTTON" : "Y BUTTON", high, {16, -26}});
        r.push_back({"THUMBSTICK", std::string(side == walkSide ? "Walk" : "Turn") + "\nClick: " + click, {-16, -4}});
        r.push_back({side ? "A BUTTON" : "X BUTTON", low, {26, -3}});
        if ((mod == 1 || mod == 4) && side == modSide) r.push_back({"THUMBREST", "Rest thumb: D-pad\n(see below)", {19, 24}});
        if (side == 0) r.push_back({"MENU", chord ? "Pause" + std::string("\nor hold ") : "Pause", {-6, 32}});
        r.push_back({"GRIP", plasmid ? (mod == 3 ? "Hold: D-pad (below)" : "Tap: plasmids\nHold: plasmid wheel") : "Tap: weapons\nHold: weapon wheel", {26, 72}});
    }
    if (chord)
        for (auto& r : rows[0])
            if (!strcmp(r.part, "MENU")) r.action += chordButtons;

    Header(lefty ? "Quest 3 controllers (left-handed)" : "Quest 3 controllers", true);
    auto dl = ImGui::GetWindowDrawList();
    const ImVec2 o = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x, area = S(290), labelW = S(124);
    const float cy = o.y + S(112);
    const float cx[2] = {o.x + w / 2 - S(55), o.x + w / 2 + S(55)};
    DrawController(dl, {cx[0], cy}, 1, true);
    DrawController(dl, {cx[1], cy}, -1, false);
    for (int side = 0; side < 2; ++side) {
        const float m = side ? -1.0f : 1.0f, lineH = S(16.5f);
        // rows are as tall as their text; what is left over is shared out between them
        float gap = area;
        for (auto& r : rows[side]) gap -= S(15) + lineH * (r.action.find('\n') == std::string::npos ? 1.0f : 2.0f);
        gap /= static_cast<float>(rows[side].size());
        float y = o.y;
        const float lx = side ? o.x + w - labelW : o.x + S(4);
        for (size_t i = 0; i < rows[side].size(); ++i) {
            auto& r = rows[side][i];
            ImGui::PushFont(g_fontSmall);
            dl->AddText({lx, y}, col(BRASS), r.part);
            const float lineY = y + ImGui::GetTextLineHeight() / 2, partW = ImGui::CalcTextSize(r.part).x;
            ImGui::PopFont();
            dl->AddText(g_fontBody, S(14.5f), {lx, y + S(14)}, col(CREAM), r.action.c_str());
            // leader: along the row, then across to the part
            const ImVec2 to{cx[side] + S(r.at.x) * m, cy + S(r.at.y)};
            const ImVec2 from{side ? lx - S(6) : lx + partW + S(6), lineY}, knee{cx[side] - S(56) * m, lineY};
            const ImU32 lc = col(BRASS_HI, 0.75f);
            dl->AddLine(from, knee, lc, S(1.1f));
            const bool button = strstr(r.part, "BUTTON") != nullptr; // stop at its rim, or the letter is covered
            const float dx = knee.x - to.x, dy = knee.y - to.y, len = std::sqrt(dx * dx + dy * dy), stop = button ? S(9.5f) : 0;
            const ImVec2 end{to.x + dx / len * stop, to.y + dy / len * stop};
            dl->AddLine(knee, end, lc, S(1.1f));
            dl->AddCircleFilled(end, S(button ? 2.0f : 2.8f), col(BRASS_HI), 12);
            y += S(15) + lineH * (r.action.find('\n') == std::string::npos ? 1.0f : 2.0f) + gap;
        }
    }
    ImGui::Dummy({w, area});

    auto item = [&](const std::string& what, const std::string& does) {
        ImVec2 p = ImGui::GetCursorPos();
        ImGui::SetCursorPosX(p.x + S(4));
        ImGui::TextColored(BRASS_HI, "%s", what.c_str());
        ImGui::SetCursorPos({p.x + S(172), p.y});
        ImGui::PushTextWrapPos(0);
        ImGui::TextUnformatted(does.c_str());
        ImGui::PopTextWrapPos();
    };
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {S(8), S(3)});
    Header("Good to know");
    if (mod != 0) {
        const std::string hand = modSide ? "Right" : "Left";
        const std::string m = hand + (mod == 2 ? " stick click" : mod == 3 ? " grip" : " thumbrest");
        const bool dpadOnTurn = flip;
        const bool stickRight = dpadOnTurn ? walkSide == 0 : walkSide == 1;
        item(m, std::string("Hold it and push the ") + (stickRight ? "right" : "left") + " stick: up, left or down changes ammo, right gives a hint");
        item(m + " + menu", "Map and goals");
    }
    item("Weapon wheel", std::string("Hold a grip, pick with the ") + (walkSide ? "left" : "right") + " stick, let go");
    if (s["SwingEnabled"].on()) item("Wrench", "Swing your arm, or pull the trigger");
    if (twoHand) item("Shotgun, machine gun", "Hold the front with your other hand's grip");
    item("In menus", useButton + " selects, " + backButton + " goes back");
    ImGui::PopStyleVar();
}

static void openPath(const fs::path& p) {
    auto r = reinterpret_cast<INT_PTR>(ShellExecuteW(g_hwnd, L"open", p.c_str(), nullptr, p.parent_path().c_str(), SW_SHOWNORMAL));
    if (r <= 32) g_app.say("Could not open " + narrow(p.wstring()), true);
}

static void TabTools() {
    auto& g = g_app.game;
    float w = (ImGui::GetContentRegionAvail().x - S(10)) / 2;
    Header("Settings", true);
    if (ImGui::Button("Reset all to defaults", {w, 0})) ImGui::OpenPopup("Reset settings");
    ImGui::SameLine(0, S(10));
    ImGui::BeginDisabled(!g_app.settings.dirty());
    if (ImGui::Button("Undo unsaved changes", {w, 0})) reload();
    ImGui::EndDisabled();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {S(18), S(16)});
    if (ImGui::BeginPopupModal("Reset settings", nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::TextUnformatted("Set every option in this launcher back to its default?\nYour weapon grip tuning is not touched.");
        ImGui::Dummy({0, S(6)});
        if (ImGui::Button("Reset", {S(120), 0})) {
            g_app.settings.resetToDefaults();
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", {S(120), 0})) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGui::PushID("close");
    if (Switch("Close launcher once VR is running", g_app.prefs.closeAfterLaunch, "Off keeps the launcher open while you play."))
        g_app.prefs.closeAfterLaunch = !g_app.prefs.closeAfterLaunch;
    ImGui::PopID();
    Header("Headset");
    Note("Run the mod's own setup after changing headset, or to switch between OpenXR and SteamVR.");
    ImGui::BeginDisabled(!g.modFiles);
    if (ImGui::Button("Run Setup.bat", {w, 0})) {
        std::string err;
        if (saveSettings(err)) openPath(g.dir() / L"Setup.bat"); // it edits the same ini
        else g_app.say(err, true);
    }
    ImGui::EndDisabled();
    ImGui::SameLine(0, S(10));
    if (ImGui::Button("Check again", {w, 0})) {
        std::string err;
        if (saveSettings(err)) reload();
        else g_app.say(err, true);
    }
    Header("Files");
    ImGui::BeginDisabled(g.exe.empty());
    if (ImGui::Button("Open game folder", {w, 0})) openPath(g.dir());
    ImGui::SameLine(0, S(10));
    if (ImGui::Button("Open mod logs", {w, 0})) openPath(g.dir() / L"logs");
    ImGui::EndDisabled();
    if (ImGui::Button("Choose BioshockHD.exe...", {w, 0})) {
        wchar_t buf[2048]{};
        OPENFILENAMEW of{sizeof(of)};
        of.hwndOwner = g_hwnd;
        of.lpstrFilter = L"BioShock Remastered\0BioshockHD.exe\0";
        of.lpstrFile = buf;
        of.nMaxFile = 2048;
        of.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&of)) {
            g_app.prefs.exePath = buf;
            savePrefs(g_app.prefs);
            reload();
        }
    }
    ImGui::Dummy({0, S(2)});
    Note(g.exe.empty() ? "Game not found." : narrow(g.exe.wstring()).c_str());
}

// =====================================================================================================================
// frame
static int g_tab = 0;

static void DrawTopBar() {
    auto dl = ImGui::GetWindowDrawList();
    ImGui::PushFont(g_fontSmall);
    dl->AddText({S(26), S(13)}, col(BRASS_HI, 0.9f), "BIOSHOCK VR");
    dl->AddText({S(26) + ImGui::CalcTextSize("BIOSHOCK VR  ").x, S(13)}, col(DIM, 0.7f), "LAUNCHER " LAUNCHER_VERSION);
    ImGui::PopFont();
    for (int i = 0; i < 2; ++i) {
        ImGui::PushID(i);
        ImVec2 sz{S(46), S(TOPBAR_H - 6)}, p{g_width - S(46.0f * (2 - i)), 0};
        ImGui::SetCursorScreenPos(p);
        bool clicked = ImGui::InvisibleButton("##wb", sz);
        if (ImGui::IsItemHovered()) dl->AddRectFilled(p, {p.x + sz.x, p.y + sz.y}, i ? IM_COL32(170, 50, 36, 240) : IM_COL32(255, 255, 255, 30));
        ImVec2 c{p.x + sz.x / 2, p.y + sz.y / 2};
        float r = S(5);
        if (i == 0) dl->AddLine({c.x - r, c.y}, {c.x + r, c.y}, col(CREAM), S(1.4f));
        else {
            dl->AddLine({c.x - r, c.y - r}, {c.x + r, c.y + r}, col(CREAM), S(1.4f));
            dl->AddLine({c.x - r, c.y + r}, {c.x + r, c.y - r}, col(CREAM), S(1.4f));
        }
        if (clicked) i ? (void)PostMessageW(g_hwnd, WM_CLOSE, 0, 0) : (void)ShowWindow(g_hwnd, SW_MINIMIZE);
        ImGui::PopID();
    }
}

static void DrawPanel() {
    static const struct { const char* name; void (*fn)(); } tabs[] = {
        {"COMFORT", TabComfort}, {"DISPLAY", TabDisplay}, {"MENUS", TabMenus}, {"CONTROLS", TabControls},
        {"BUTTONS", TabButtons}, {"TOOLS", TabTools}};
    constexpr int count = static_cast<int>(std::size(tabs));
    ImVec2 a{S(MARGIN), S(TOPBAR_H + 8)}, b{S(MARGIN + PANEL_W), g_height - S(MARGIN)};
    auto dl = ImGui::GetWindowDrawList();
    DecoPlate(dl, a, b, 0.88f);

    const float x0 = a.x + S(18), w = b.x - a.x - S(36), ty = a.y + S(14), th = S(34);
    // Each tab as wide as its name plus an equal share of what is left.
    ImGui::PushFont(g_fontTab);
    float names = 0;
    for (auto& t : tabs) names += ImGui::CalcTextSize(t.name).x;
    ImGui::PopFont();
    float x = x0;
    for (int i = 0; i < count; ++i) {
        ImGui::PushFont(g_fontTab);
        const float tw = ImGui::CalcTextSize(tabs[i].name).x + (w - names) / count;
        ImGui::PopFont();
        ImVec2 p{x, ty};
        x += tw;
        ImGui::SetCursorScreenPos(p);
        ImGui::PushID(100 + i);
        if (ImGui::InvisibleButton("##tab", {tw, th})) g_tab = i;
        bool hov = ImGui::IsItemHovered(), act = g_tab == i;
        ImGui::PopID();
        if (act) {
            dl->AddRectFilledMultiColor(p, {p.x + tw, p.y + th}, col(BRASS, 0.05f), col(BRASS, 0.05f), col(BRASS, 0.38f), col(BRASS, 0.38f));
            dl->AddRectFilled({p.x, p.y + th - S(2.5f)}, {p.x + tw, p.y + th}, col(BRASS_HI));
        } else if (hov) dl->AddRectFilled(p, {p.x + tw, p.y + th}, IM_COL32(255, 255, 255, 14));
        ImGui::PushFont(g_fontTab);
        ImVec2 ts = ImGui::CalcTextSize(tabs[i].name);
        dl->AddText({p.x + (tw - ts.x) / 2, p.y + (th - ts.y) / 2}, col(act ? BRASS_HI : hov ? CREAM : DIM), tabs[i].name);
        ImGui::PopFont();
    }
    dl->AddLine({x0, ty + th}, {x0 + w, ty + th}, col(BRASS, 0.55f), S(1));

    ImGui::SetCursorScreenPos({x0, ty + th + S(12)});
    ImGui::PushID(g_tab); // each tab keeps its own scroll position
    ImGui::BeginChild("##content", {w + S(6), b.y - (ty + th + S(12)) - S(14)}, false);
    const bool tools = tabs[g_tab].fn == TabTools, guide = tabs[g_tab].fn == TabButtons;
    if (g_app.gameRunning && !tools && !guide) {
        ImGui::TextColored(BRASS_HI, "Close BioShock to change settings.");
        ImGui::Dummy({0, S(4)});
    }
    ImGui::BeginDisabled(!guide && (g_app.gameRunning || g_app.busy || (!g_app.iniLoaded && !tools)));
    tabs[g_tab].fn();
    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::PopID();
}

static void DrawLaunchCard() {
    ImVec2 a{S(MARGIN + PANEL_W + 24), g_height - S(MARGIN) - S(124)}, b{g_width - S(MARGIN), g_height - S(MARGIN)};
    auto dl = ImGui::GetWindowDrawList();
    DecoPlate(dl, a, b, 0.80f);
    ImVec2 bs{S(286), S(66)};
    ImGui::SetCursorScreenPos({b.x - bs.x - S(24), a.y + (b.y - a.y - bs.y) / 2});
    bool running = g_app.gameRunning, busy = g_app.busy;
    const char* label = busy ? "LAUNCHING" : running ? (g_app.vrRunning ? "VR RUNNING" : "RUNNING") : "LAUNCH VR";
    if (LaunchButton(label, bs, !busy && !running && g_app.iniLoaded)) onLaunch();

    std::string status;
    bool err;
    {
        std::lock_guard lk(g_app.statusMutex);
        status = g_app.status;
        err = g_app.statusError;
    }
    float tw = b.x - bs.x - S(24) - S(20) - (a.x + S(22));
    ImGui::SetCursorScreenPos({a.x + S(22), a.y + S(20)});
    ImGui::BeginChild("##status", {tw, b.y - a.y - S(36)}, false, ImGuiWindowFlags_NoScrollbar);
    ImGui::PushStyleColor(ImGuiCol_Text, err ? BAD : CREAM);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(status.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    if (!err) {
        ImGui::Dummy({0, S(1)});
        ImGui::PushFont(g_fontSmall);
        auto& g = g_app.game;
        ImGui::TextColored(GOOD, "%s", g.steamVrLoader ? "Headset: SteamVR" : ("Headset: " + g.runtime).c_str());
        if (g_app.settings.dirty()) ImGui::TextColored(BRASS_HI, "Changes save when you launch or close");
        ImGui::PopFont();
    }
    ImGui::EndChild();
}

static void DrawUI() {
    // The mod saves HUD size and grip tuning while you play: pick those up when the game closes.
    bool running = g_app.gameRunning;
    if (g_app.wasRunning && !running && !g_app.busy) reload(true);
    if (!g_app.wasRunning && running && !g_app.busy) g_app.say("BioShock is running.");
    g_app.wasRunning = running;

    ImVec2 sz{static_cast<float>(g_width), static_cast<float>(g_height)};
    auto bg = ImGui::GetBackgroundDrawList();
    if (g_bg) bg->AddImage(reinterpret_cast<ImTextureID>(g_bg), {0, 0}, sz);
    else bg->AddRectFilled({0, 0}, sz, IM_COL32(3, 20, 28, 255));
    bg->AddRectFilledMultiColor({0, 0}, {sz.x, S(64)}, IM_COL32(0, 8, 12, 190), IM_COL32(0, 8, 12, 190), 0, 0);

    // bubbles drifting up past the Big Daddy
    float t = static_cast<float>(ImGui::GetTime());
    for (int i = 0; i < 26; ++i) {
        float seed = std::fmod(i * 0.61803f, 1.0f), sp = 0.035f + 0.05f * std::fmod(i * 0.377f, 1.0f);
        float y = 1.0f - std::fmod(t * sp + std::fmod(i * 0.7548f, 1.0f), 1.0f);
        float x = S(600) + seed * S(670) + S(7) * std::sin(t * 0.9f + i), r = S(1.2f + 2.6f * std::fmod(i * 0.531f, 1.0f));
        float a = 0.42f * std::min(1.0f, std::min(y, 1 - y) * 6);
        bg->AddCircle({x, y * sz.y}, r, col({0.70f, 0.95f, 1, 1}, a), 14, S(0.9f));
        bg->AddCircleFilled({x - r * 0.3f, y * sz.y - r * 0.3f}, r * 0.28f, col({0.9f, 1, 1, 1}, a), 8);
    }

    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(sz);
    ImGui::Begin("##root", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);
    DrawTopBar();
    DrawPanel();
    DrawLaunchCard();
    ImGui::End();
}

static void ApplyStyle() {
    ImGuiStyle& st = ImGui::GetStyle();
    st.WindowPadding = {0, 0};
    st.FrameRounding = st.GrabRounding = S(2);
    st.PopupRounding = S(2);
    st.ScrollbarRounding = S(3);
    st.FramePadding = {S(10), S(5)};
    st.ItemSpacing = {S(8), S(6)};
    st.ScrollbarSize = S(8);
    st.GrabMinSize = S(13);
    st.FrameBorderSize = st.PopupBorderSize = 1;
    st.WindowBorderSize = 0;
    st.DisabledAlpha = 0.42f;
    ImVec4* c = st.Colors;
    c[ImGuiCol_Text] = CREAM;
    c[ImGuiCol_TextDisabled] = DIM;
    c[ImGuiCol_WindowBg] = c[ImGuiCol_ChildBg] = {0, 0, 0, 0};
    c[ImGuiCol_PopupBg] = {0.02f, 0.10f, 0.13f, 0.98f};
    c[ImGuiCol_Border] = {BRASS.x, BRASS.y, BRASS.z, 0.42f};
    c[ImGuiCol_FrameBg] = {0.03f, 0.13f, 0.17f, 0.95f};
    c[ImGuiCol_FrameBgHovered] = {0.05f, 0.20f, 0.25f, 1};
    c[ImGuiCol_FrameBgActive] = {0.06f, 0.24f, 0.29f, 1};
    c[ImGuiCol_Button] = {0.05f, 0.19f, 0.24f, 0.95f};
    c[ImGuiCol_ButtonHovered] = {0.36f, 0.26f, 0.12f, 1};
    c[ImGuiCol_ButtonActive] = {0.50f, 0.36f, 0.17f, 1};
    c[ImGuiCol_Header] = {0.36f, 0.26f, 0.12f, 0.9f};
    c[ImGuiCol_HeaderHovered] = {0.44f, 0.32f, 0.15f, 1};
    c[ImGuiCol_HeaderActive] = {0.52f, 0.38f, 0.18f, 1};
    c[ImGuiCol_SliderGrab] = BRASS;
    c[ImGuiCol_SliderGrabActive] = BRASS_HI;
    c[ImGuiCol_ScrollbarBg] = {0, 0, 0, 0};
    c[ImGuiCol_ScrollbarGrab] = {BRASS.x, BRASS.y, BRASS.z, 0.45f};
    c[ImGuiCol_ScrollbarGrabHovered] = {BRASS.x, BRASS.y, BRASS.z, 0.7f};
    c[ImGuiCol_ScrollbarGrabActive] = BRASS;
    c[ImGuiCol_ModalWindowDimBg] = {0, 0.03f, 0.05f, 0.65f};
}

static void LoadFonts() {
    wchar_t win[MAX_PATH]{};
    GetWindowsDirectoryW(win, MAX_PATH);
    auto load = [&](std::initializer_list<const wchar_t*> files, float px) -> ImFont* {
        std::error_code ec;
        for (auto f : files)
            if (auto p = fs::path(win) / L"Fonts" / f; fs::exists(p, ec))
                return ImGui::GetIO().Fonts->AddFontFromFileTTF(narrow(p.wstring()).c_str(), px);
        ImFontConfig cfg;
        cfg.SizePixels = px;
        return ImGui::GetIO().Fonts->AddFontDefault(&cfg);
    };
    // Gill Sans (the logo's cousin) comes with Office; Segoe UI is always there.
    g_fontBody = load({L"segoeui.ttf"}, S(17));
    g_fontHeader = load({L"GILB____.TTF", L"seguisb.ttf"}, S(20));
    g_fontTab = load({L"GILB____.TTF", L"seguisb.ttf"}, S(16));
    g_fontBig = load({L"GILB____.TTF", L"segoeuib.ttf"}, S(29));
    g_fontSmall = load({L"seguisb.ttf", L"segoeui.ttf"}, S(13.5f));
    ImGui::GetIO().FontDefault = g_fontBody;
}

// =====================================================================================================================
// window
static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd, &pt);
        return pt.y >= 0 && pt.y < static_cast<int>(S(TOPBAR_H)) && pt.x < g_width - static_cast<int>(S(96)) ? HTCAPTION : HTCLIENT;
    }
    case WM_NCLBUTTONDBLCLK: return 0; // no maximise
    case WM_SIZE:
        if (g_dev && wp != SIZE_MINIMIZED) {
            cleanupRenderTarget();
            g_swap->ResizeBuffers(0, LOWORD(lp), HIWORD(lp), DXGI_FORMAT_UNKNOWN, 0);
            createRenderTarget();
        }
        return 0;
    case WM_CLOSE: {
        std::string err;
        if (!g_app.gameRunning && !saveSettings(err) &&
            MessageBoxW(hwnd, widen(err + "\n\nClose without saving?").c_str(), L"BioShock VR", MB_YESNO | MB_ICONWARNING) != IDYES)
            return 0;
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;

    // Checks, without showing a window:
    //   --data <dir>  --exe <BioshockHD.exe>   work on a sandbox instead of the real install
    //   --set <option> <value>  --save         change options, save, and prepare the game's config
    //   --launch                               press Launch VR
    //   --shot <png>  --tab <0-5>              draw a tab into a PNG; --live shows whether the game runs
    std::wstring shot, exe;
    std::vector<std::pair<std::string, float>> sets;
    bool testSave = false, testLaunch = false, live = false;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"--data" && i + 1 < argc) setDataRoot(argv[++i]);
        else if (a == L"--exe" && i + 1 < argc) exe = argv[++i];
        else if (a == L"--shot" && i + 1 < argc) shot = argv[++i];
        else if (a == L"--tab" && i + 1 < argc) g_tab = std::clamp(_wtoi(argv[++i]), 0, 5);
        else if (a == L"--set" && i + 2 < argc) { sets.emplace_back(narrow(argv[i + 1]), static_cast<float>(_wtof(argv[i + 2]))); i += 2; }
        else if (a == L"--save") testSave = true;
        else if (a == L"--launch") testLaunch = true;
        else if (a == L"--live") live = true;
    }
    LocalFree(argv);

    HANDLE mutex = nullptr;
    if (shot.empty() && !testSave && !testLaunch) {
        mutex = CreateMutexW(nullptr, TRUE, L"BioShockVRLauncher_SingleInstance");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            if (HWND other = FindWindowW(L"BioShockVRLauncher", nullptr)) {
                ShowWindow(other, SW_RESTORE);
                SetForegroundWindow(other);
            }
            return 0;
        }
    }

    logLine("---- launcher " LAUNCHER_VERSION " started");
    loadPrefs(g_app.prefs);
    if (!exe.empty()) g_app.prefs.exePath = exe;
    reload();
    for (auto& [id, v] : sets) g_app.settings[id.c_str()].v = v;
    if (testLaunch) { // the Launch VR button, without the window
        onLaunch();
        if (g_app.worker.joinable()) g_app.worker.join();
        return g_app.statusError ? 1 : 0;
    }
    if (testSave) {
        std::string err;
        bool ok = g_app.iniLoaded && saveSettings(err) && syncGameConfig(g_app.ini, err);
        logLine(ok ? "test save ok" : "test save failed: " + err);
        return ok ? 0 : 1;
    }

    // 1280x672 at the system DPI, shrunk to fit small screens.
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    float fit = std::min((work.right - work.left) * 0.95f / BASE_W, (work.bottom - work.top) * 0.95f / BASE_H);
    g_scale = shot.empty() ? std::min(GetDpiForSystem() / 96.0f, fit) : 1.25f;
    g_width = static_cast<int>(BASE_W * g_scale);
    g_height = static_cast<int>(BASE_H * g_scale);

    WNDCLASSEXW wc{sizeof(wc), CS_CLASSDC, WndProc, 0, 0, hInst, LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP)),
                   LoadCursorW(nullptr, IDC_ARROW), nullptr, nullptr, L"BioShockVRLauncher", LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APP))};
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, wc.lpszClassName, L"BioShock VR", WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
                             work.left + (work.right - work.left - g_width) / 2, work.top + (work.bottom - work.top - g_height) / 2,
                             g_width, g_height, nullptr, nullptr, hInst, nullptr);
    DWORD corner = 2; // rounded, Windows 11
    DwmSetWindowAttribute(g_hwnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &corner, sizeof(corner));
    if (!createDevice(g_hwnd)) {
        MessageBoxW(nullptr, L"Could not create a Direct3D 11 device.", L"BioShock VR", MB_ICONERROR);
        return 1;
    }
    g_bg = loadBackground(g_width, g_height);
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;
    LoadFonts();
    ApplyStyle();
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);
    if (shot.empty()) {
        ShowWindow(g_hwnd, SW_SHOWDEFAULT);
        UpdateWindow(g_hwnd);
        g_app.poller = std::thread(pollerThread);
    }

    if (live) { // --shot with the real state of the game process
        DWORD pid = findGameProcess();
        g_app.gameRunning = pid != 0;
        g_app.vrRunning = pid && processHasModule(pid, MOD_DLL);
    }

    int rc = 0;
    for (int frame = 0;; ++frame) {
        MSG msg;
        bool done = false;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            done = done || msg.message == WM_QUIT;
        }
        if (done) break;
        if (g_app.closeWhenDone.exchange(false)) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        if (IsIconic(g_hwnd)) {
            Sleep(50);
            continue;
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        DrawUI();
        ImGui::Render();
        const float clear[4] = {0, 0, 0, 1};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        if (!shot.empty() && frame == 5) {
            rc = savePng(shot) ? 0 : 1;
            break;
        }
        // Occluded or on a sleeping display Present returns at once: do not spin.
        if (g_swap->Present(1, 0) == DXGI_STATUS_OCCLUDED) Sleep(50);
    }

    g_app.quit = true;
    if (g_app.worker.joinable()) g_app.worker.join();
    if (g_app.poller.joinable()) g_app.poller.join();
    if (shot.empty()) savePrefs(g_app.prefs);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanupRenderTarget();
    if (g_bg) g_bg->Release();
    g_swap->Release();
    g_ctx->Release();
    g_dev->Release();
    if (mutex) CloseHandle(mutex);
    CoUninitialize();
    return rc;
}
