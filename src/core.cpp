#include "core.hpp"

#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <tuple>

// =====================================================================================================================
// utils
std::wstring widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

static std::string errorText(DWORD err) {
    wchar_t* buf = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                   err, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::string s = buf ? narrow(buf) : "error " + std::to_string(err);
    if (buf) LocalFree(buf);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '.')) s.pop_back();
    return s;
}

static bool readFile(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

static fs::path knownFolder(REFKNOWNFOLDERID id) {
    wchar_t* p = nullptr;
    fs::path r;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
    CoTaskMemFree(p);
    return r;
}

static fs::path g_dataRoot;
void setDataRoot(const fs::path& p) { g_dataRoot = p; }
static fs::path dataRoot() {
    if (g_dataRoot.empty()) g_dataRoot = knownFolder(FOLDERID_LocalAppData) / L"BioShockVRLauncher";
    std::error_code ec;
    fs::create_directories(g_dataRoot, ec);
    return g_dataRoot;
}

void logLine(const std::string& line) {
    static std::mutex m;
    std::lock_guard lk(m);
    std::ofstream f(dataRoot() / L"launcher.log", std::ios::app);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char ts[32];
    snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    f << ts << line << "\n";
}

// =====================================================================================================================
// ini
bool IniText::load(const fs::path& p, std::string& err) {
    if (readFile(p, text_) && !text_.empty()) return true;
    err = "Could not read " + narrow(p.wstring());
    return false;
}

bool IniText::save(const fs::path& p, std::string& err) const {
    fs::path tmp = p;
    tmp += L".tmp";
    bool ok = false;
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(text_.data(), static_cast<std::streamsize>(text_.size()));
        f.close();
        ok = !f.fail();
    }
    if (ok && MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    DWORD e = GetLastError();
    DeleteFileW(tmp.c_str());
    err = "Could not save your settings to " + narrow(p.wstring()) + ": " + errorText(e);
    return false;
}

// Like the mod's reader: section [VR], case-insensitive keys, and the first copy of a key wins.
bool IniText::find(const std::string& key, size_t& vs, size_t& ve) const {
    bool inVr = false;
    for (size_t pos = 0; pos < text_.size();) {
        size_t eol = text_.find('\n', pos);
        if (eol == std::string::npos) eol = text_.size();
        size_t end = eol;
        if (end > pos && text_[end - 1] == '\r') --end;
        size_t b = pos;
        while (b < end && (text_[b] == ' ' || text_[b] == '\t')) ++b;
        if (b < end && text_[b] == '[') {
            inVr = end - b >= 4 && _strnicmp(&text_[b], "[VR]", 4) == 0;
        } else if (inVr && b < end && text_[b] != ';') {
            size_t eq = text_.find('=', b);
            if (eq != std::string::npos && eq < end) {
                size_t ke = eq;
                while (ke > b && (text_[ke - 1] == ' ' || text_[ke - 1] == '\t')) --ke;
                if (ke - b == key.size() && _strnicmp(&text_[b], key.c_str(), key.size()) == 0) {
                    vs = eq + 1;
                    ve = end;
                    return true;
                }
            }
        }
        pos = eol + 1;
    }
    return false;
}

std::optional<std::string> IniText::get(const std::string& key) const {
    size_t s, e;
    if (!find(key, s, e)) return std::nullopt;
    while (s < e && (text_[s] == ' ' || text_[s] == '\t')) ++s;
    while (e > s && (text_[e - 1] == ' ' || text_[e - 1] == '\t')) --e;
    return text_.substr(s, e - s);
}

void IniText::set(const std::string& key, const std::string& value) {
    size_t s, e;
    if (find(key, s, e)) {
        text_.replace(s, e - s, value);
        return;
    }
    // Not in the file (an older ini): straight after the [VR] line.
    const std::string nl = text_.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    size_t sec = text_.rfind("[VR]", 0) == 0 ? 0 : text_.find("\n[VR]");
    if (sec == std::string::npos) {
        text_ += nl + "[VR]" + nl + key + "=" + value + nl;
        return;
    }
    size_t eol = text_.find('\n', sec + 1);
    if (eol == std::string::npos) {
        text_ += nl;
        eol = text_.size() - 1;
    }
    text_.insert(eol + 1, key + "=" + value + nl);
}

// =====================================================================================================================
// options
static std::string number(double v) {
    char b[32];
    snprintf(b, sizeof(b), "%.4f", v);
    std::string s = b;
    while (s.back() == '0') s.pop_back();
    if (s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}

static Option toggle(const char* key, const char* label, const char* help, bool def) {
    Option o{key, OptType::Toggle, label, help, {key}, def ? 1.0 : 0.0};
    return o;
}
static Option slider(const char* key, const char* label, const char* help, double def, double mn, double mx,
                     const char* fmt, double mul = 1) {
    Option o{key, OptType::Slider, label, help, {key}, def, mn, mx, mul, fmt};
    return o;
}
static Option choice(const char* id, const char* label, const char* help, int def, std::vector<Choice> c) {
    Option o{id, OptType::Choice, label, help, {}, static_cast<double>(def)};
    for (auto& kv : c.front().values) o.keys.push_back(kv.first);
    o.choices = std::move(c);
    return o;
}

// Ranges sit inside the ones the mod accepts (Core/Config.cpp): it ignores a value outside its own.
// Defaults are the mod's shipping ini, plus the fork's 3D menus and the smaller HUD.
static const wchar_t* const USER_SETTINGS = L"ShockGame.ShockUserSettings";
static fs::path gameConfig(const IniText& modIni);

Settings::Settings() {
    auto& o = options;
    // comfort
    o.push_back(choice("Turn", "Turning", "Snap turning jumps the view by a set angle. It is the most comfortable choice if smooth turning makes you feel unwell.",
                       0, {{"Smooth", {{"SnapTurn", "0"}}}, {"Snap", {{"SnapTurn", "1"}}}}));
    o.push_back(slider("SnapTurnDegrees", "Snap angle", "How far each flick of the stick turns you.", 45, 15, 90, "%.0f\xC2\xB0"));
    o.push_back(slider("GameTurnSpeed", "Smooth turn speed", "The game's own turn sensitivity. 70 is the mod's default.", 70, 10, 100, "%.0f"));
    o.push_back(choice("MovementMode", "Walking follows", "What steers you when you push the stick forward. This does not change how you aim.", 2,
                       {{"Right stick only", {{"MovementMode", "0"}}},
                        {"Where you point", {{"MovementMode", "1"}}},
                        {"Where you look", {{"MovementMode", "2"}}},
                        {"Pointing + looking", {{"MovementMode", "3"}}}}));
    o.push_back(toggle("DisableHeadBob", "Remove head bob", "Stops the camera bobbing while you walk, a common cause of nausea.", true));
    o.push_back(toggle("CutsceneTheater", "Cutscenes on a fixed screen", "Plays cutscenes on a screen in the room, so a scripted camera cannot move your head. Off plays them in full VR.", true));
    o.push_back(slider("CameraHeightOffset", "Height adjustment", "Raise this if you feel too short, lower it if you feel like you are floating.", 9, -30, 40, "%+.0f cm"));
    o.push_back(slider("EyeSeparation", "Eye distance (IPD)", "Match your headset's IPD. It also changes how big the world feels.", 64, 54, 74, "%.0f mm", 0.05));
    // display
    auto res = [](const char* l, const char* x, const char* y) { return Choice{l, {{"ResolutionX", x}, {"ResolutionY", y}}}; };
    o.push_back(choice("Resolution", "Resolution per eye", "The main performance setting. Weapon positions were tuned at 2750 x 2850, so guns may sit slightly differently in your hand at other sizes.", 2,
                       {res("2060 x 2136 (fastest)", "2060", "2136"), res("2400 x 2488 (faster)", "2400", "2488"),
                        res("2750 x 2850 (recommended)", "2750", "2850"), res("3080 x 3192 (sharper)", "3080", "3192")}));
    o.push_back(choice("Anisotropy", "Texture filtering", "Sharpens floors and long corridors. Nearly free on a modern graphics card.", 3,
                       {{"2x", {{"Anisotropy", "2"}}}, {"4x", {{"Anisotropy", "4"}}}, {"8x", {{"Anisotropy", "8"}}}, {"16x", {{"Anisotropy", "16"}}}}));
    o.push_back(slider("HudWidthDeg", "HUD size", "Lower makes health, EVE and ammo smaller and pulls them in towards the centre. In game: F11 smaller, F12 larger.", 36, 20, 90, "%.0f\xC2\xB0"));
    o.push_back(slider("HudPitchDeg", "HUD height", "Moves the whole HUD up or down.", 0, -20, 20, "%+.0f\xC2\xB0"));
    o.push_back(slider("HudDistance", "HUD distance", "How far away the HUD floats. This does not change how big it looks.", 2, 0.8, 5, "%.1f m"));
    o.push_back(toggle("QuestArrow", "Objective arrow", "The game's arrow that points to your next goal. The mod holds it above your view. When it is off, your goals are still on the map.", true));
    o.back().inGame = true;
    o.push_back(toggle("EnableCrosshair", "VR aiming dot", "The dot that shows where your shot will land.", true));
    o.push_back(slider("CrosshairSize", "Dot size", "Size of the aiming dot.", 24, 6, 60, "%.0f mm", 0.001));
    o.push_back(slider("MenuScreenSize", "Screen size", "Size of the main menu and cutscene screen.", 1.5, 0.8, 4, "%.1f m"));
    o.push_back(slider("MenuScreenDistance", "Screen distance", "How far away the main menu and cutscene screen is.", 1.75, 0.8, 5, "%.2f m"));
    // menus
    o.push_back(choice("Radial", "Weapon and plasmid wheel", "Where the wheel appears when you hold a grip button.", 2,
                       {{"Flat screen", {{"RadialOnPanel", "0"}, {"RadialOnHand", "0"}}},
                        {"In front of you", {{"RadialOnPanel", "1"}, {"RadialOnHand", "0"}}},
                        {"Beside your hand", {{"RadialOnPanel", "1"}, {"RadialOnHand", "1"}}}}));
    o.push_back(slider("RadialHandSize", "Wheel size", "Height of the wheel beside your hand.", 25, 12, 60, "%.0f cm", 0.01));
    o.push_back(choice("Panels", "Pause, map, shops, manual", "Floating panel keeps the 3D world around you. Flat screen is the original mod's behaviour.", 1,
                       {{"Flat screen", {{"PanelMovies", ""}, {"AnchorMovies", "ingamemanual;Maps;craftingstationPC;PlasmidTraining;Hacking;GeneBank;PlasmidEquip;PlasmiNow;Warning"}}},
                        {"Floating panel", {{"PanelMovies", "ingamemanual;craftingstationPC;PausePC;Maps;DeveloperFilmContainer"}, {"AnchorMovies", "PlasmidTraining;Hacking;GeneBank;PlasmidEquip;PlasmiNow;Warning"}}}}));
    o.push_back(slider("PanelWidth", "Panel width", "Width of the floating panel.", 1.0, 0.4, 2.5, "%.2f m"));
    o.push_back(slider("PanelDistance", "Panel distance", "How far in front of you the panel opens.", 1.4, 0.6, 4, "%.2f m"));
    o.push_back(toggle("PanelWorldLock", "Pin panel in the room", "The panel stays where it opened, so you can look away from it. Off keeps it in front of your face.", true));
    o.push_back(toggle("PanelLiveWorld", "Keep the world visible", "Shows the world behind every panel instead of black.", true));
    o.push_back(toggle("PanelTextured", "Full panel artwork", "Moves the frames, tabs and backgrounds onto the panel along with the text.", true));
    // controls
    o.push_back(choice("LeftHanded", "Weapon hand", "Moves the gun, fire button, wheels and sticks to your other hand. The hand model still looks like a right hand.", 0,
                       {{"Right", {{"LeftHanded", "0"}}}, {"Left", {{"LeftHanded", "1"}}}}));
    o.push_back(toggle("LeftHandedSwapSticks", "Swap move and turn sticks", "Moves walking to the right stick and turning to the left.", true));
    o.push_back(choice("HeadAimAlways", "Aim with", "What the shot follows.", 0,
                       {{"Controller", {{"HeadAimAlways", "0"}}}, {"Head", {{"HeadAimAlways", "1"}}}}));
    o.push_back(toggle("SwingEnabled", "Swing to use the wrench", "Swing your arm to attack. The trigger always works too.", true));
    o.push_back(slider("SwingThreshold", "Swing speed needed", "Lower is easier. Raise it if the wrench swings when you did not mean to.", 2, 0.8, 5, "%.1f m/s"));
    o.push_back(toggle("TwoHandGrip", "Two-handed weapons", "Reach for the front of the weapon and squeeze the grip to steady it.", true));
    o.push_back(choice("TwoHandToggle", "Two-hand grip", "Hold keeps the button pressed. Press once grabs, and pressing again lets go.", 0,
                       {{"Hold", {{"TwoHandToggle", "0"}}}, {"Press once", {{"TwoHandToggle", "1"}}}}));
    o.push_back(toggle("HapticRecoil", "Recoil vibration", "Kicks the weapon hand when you fire.", true));
    o.push_back(toggle("HapticGrabZone", "Grab-point vibration", "A light buzz when your free hand can take hold of the weapon.", true));
    o.push_back(choice("ControllerDpadModifier", "D-pad modifier", "Hold this to turn the left stick into a D-pad. Index, Vive and Rift CV1 should use the right stick click.", 1,
                       {{"Off", {{"ControllerDpadModifier", "0"}}},
                        {"Right thumbrest", {{"ControllerDpadModifier", "1"}}},
                        {"Right stick click", {{"ControllerDpadModifier", "2"}}},
                        {"Left thumbrest", {{"ControllerDpadModifier", "4"}}}}));
    o.push_back(toggle("ControllerPauseChord", "Hold X+Y to pause", "Use this if your menu button does not reach the game, which is common with SteamVR.", false));
    o.push_back(slider("ControllerDeadzone", "Stick deadzone", "Raise this if a worn stick makes you drift.", 0.15, 0, 0.5, "%.2f"));
    o.push_back(slider("GripThreshold", "Grip squeeze needed", "Raise this if resting your hand on the grip opens the wheel.", 80, 50, 95, "%.0f%%", 0.01));
    resetToDefaults();
    for (auto& x : o) x.saved = x.v;
}

Option& Settings::operator[](const char* id) {
    for (auto& o : options)
        if (strcmp(o.id, id) == 0) return o;
    throw std::logic_error(std::string("no option ") + id);
}

void Settings::resetToDefaults() {
    for (auto& o : options) o.v = static_cast<float>(o.def);
}

bool Settings::dirty() const {
    return std::any_of(options.begin(), options.end(), [](const Option& o) { return o.dirty(); });
}

void Settings::read(const IniText& ini) {
    for (auto& o : options) {
        if (o.inGame) {
            wchar_t b[16]{};
            auto cfg = gameConfig(ini);
            GetPrivateProfileStringW(USER_SETTINGS, widen(o.keys[0]).c_str(), L"True", b, 16, cfg.c_str());
            o.v = _wcsicmp(b, L"True") == 0 ? 1.0f : 0.0f;
        } else if (o.type == OptType::Choice) {
            // A key missing from the file is compared as "", which only matches a choice that writes "".
            o.v = -1;
            for (size_t i = 0; i < o.choices.size() && o.v < 0; ++i) {
                bool all = true;
                for (auto& [k, val] : o.choices[i].values) {
                    auto cur = ini.get(k).value_or("");
                    all = all && (_stricmp(cur.c_str(), val) == 0 ||
                                  (*val && !cur.empty() && atof(cur.c_str()) == atof(val) && isdigit((unsigned char)*val)));
                }
                if (all) o.v = static_cast<float>(i);
            }
        } else {
            auto cur = ini.get(o.keys[0]);
            if (!cur || cur->empty()) o.v = static_cast<float>(o.def);
            else if (o.type == OptType::Toggle) o.v = atoi(cur->c_str()) ? 1.0f : 0.0f;
            else o.v = static_cast<float>(atof(cur->c_str()) / o.mul);
        }
        o.saved = o.v;
    }
}

void Settings::write(IniText& ini) const {
    for (auto& o : options) {
        if (!o.dirty() || o.inGame) continue;
        if (o.type == OptType::Choice) {
            if (o.v < 0) continue;
            for (auto& [k, val] : o.choices[static_cast<size_t>(o.v)].values) ini.set(k, val);
        } else if (o.type == OptType::Toggle) {
            ini.set(o.keys[0], o.on() ? "1" : "0");
        } else {
            ini.set(o.keys[0], number(o.v * o.mul));
        }
    }
}

bool Settings::writeGame(const IniText& modIni, std::string& err) const {
    for (auto& o : options) {
        if (!o.dirty() || !o.inGame) continue;
        auto cfg = gameConfig(modIni);
        if (cfg.empty() || !WritePrivateProfileStringW(USER_SETTINGS, widen(o.keys[0]).c_str(), o.on() ? L"True" : L"False", cfg.c_str())) {
            err = cfg.empty() ? "The game has no config file yet. Run BioShock once from Steam, quit, then try again."
                              : "Could not write the game's config: " + errorText(GetLastError());
            return false;
        }
    }
    return true;
}

// =====================================================================================================================
// prefs
void loadPrefs(Prefs& p) {
    auto f = (dataRoot() / L"launcher.ini").wstring();
    wchar_t b[2048]{};
    GetPrivateProfileStringW(L"launcher", L"exe", L"", b, 2048, f.c_str());
    p.exePath = b;
    p.closeAfterLaunch = GetPrivateProfileIntW(L"launcher", L"close_after_launch", 1, f.c_str()) != 0;
}

void savePrefs(const Prefs& p) {
    auto f = (dataRoot() / L"launcher.ini").wstring();
    WritePrivateProfileStringW(L"launcher", L"exe", p.exePath.c_str(), f.c_str());
    WritePrivateProfileStringW(L"launcher", L"close_after_launch", p.closeAfterLaunch ? L"1" : L"0", f.c_str());
}

// =====================================================================================================================
// game
static std::wstring regString(HKEY root, const wchar_t* sub, const wchar_t* value, DWORD view = 0) {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, sub, value, RRF_RT_REG_SZ | view, nullptr, buf, &size) != ERROR_SUCCESS) return {};
    return buf;
}

static fs::path findSteamExe() {
    auto steam = regString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (steam.empty()) steam = regString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath");
    if (steam.empty()) return {};
    std::vector<fs::path> libs{steam};
    std::string vdf;
    if (readFile(fs::path(steam) / L"steamapps" / L"libraryfolders.vdf", vdf)) {
        std::regex re("\"path\"\\s+\"([^\"]+)\"");
        for (std::sregex_iterator it(vdf.begin(), vdf.end(), re), end; it != end; ++it)
            libs.emplace_back(widen(std::regex_replace((*it)[1].str(), std::regex(R"(\\\\)"), "\\")));
    }
    std::error_code ec;
    for (auto& lib : libs) {
        std::string acf;
        std::smatch m;
        if (!readFile(lib / L"steamapps" / (std::wstring(L"appmanifest_") + STEAM_APPID + L".acf"), acf) ||
            !std::regex_search(acf, m, std::regex("\"installdir\"\\s+\"([^\"]+)\"")))
            continue;
        auto exe = lib / L"steamapps" / L"common" / widen(m[1].str()) / L"Build" / L"Final" / GAME_EXE;
        if (fs::exists(exe, ec)) return exe.lexically_normal();
    }
    return {};
}

GameInfo findGame(const Prefs& p) {
    GameInfo g;
    std::error_code ec;
    wchar_t self[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, self, MAX_PATH * 2);
    fs::path steamExe = findSteamExe();
    fs::path beside = fs::path(self).parent_path() / GAME_EXE;
    if (!p.exePath.empty() && fs::exists(p.exePath, ec)) g.exe = p.exePath;
    else if (fs::exists(beside, ec)) g.exe = beside;
    else g.exe = steamExe;
    if (g.exe.empty()) return g;
    g.steam = !steamExe.empty() && fs::equivalent(g.exe, steamExe, ec);
    auto has = [&](const wchar_t* f) { return fs::exists(g.dir() / f, ec); };
    g.modFiles = has(MOD_DLL) && has(L"dxgi.dll") && has(L"BioshockVR.ini");
    g.xrLoader = has(L"openxr_loader.dll");
    // Setup.bat renames the loader you pick onto the live name, so the one still under its own name is the other one.
    g.steamVrLoader = has(L"openxr_loader_standard.dll") && !has(L"openxr_loader_steam.dll");
    auto rt = regString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Khronos\\OpenXR\\1", L"ActiveRuntime", RRF_SUBKEY_WOW6432KEY);
    if (!rt.empty() && fs::exists(rt, ec)) {
        auto l = narrow(rt);
        std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return static_cast<char>(tolower(c)); });
        g.runtime = l.find("virtualdesktop") != l.npos ? "Virtual Desktop"
                    : l.find("oculus") != l.npos       ? "Meta Quest Link"
                    : l.find("steamxr") != l.npos      ? "SteamVR"
                    : l.find("pimax") != l.npos        ? "Pimax"
                    : l.find("mixedreality") != l.npos ? "Windows Mixed Reality"
                                                       : narrow(fs::path(rt).stem().wstring());
    }
    return g;
}

std::string GameInfo::problem() const {
    if (exe.empty()) return "BioShock Remastered was not found. Choose BioshockHD.exe in the Tools tab.";
    if (!modFiles) return "The VR mod is not installed in the game folder.";
    if (!xrLoader) return "The VR mod needs its first-time setup. Run Setup.bat from the Tools tab.";
    if (!steamVrLoader && runtime.empty())
        return "No 32-bit OpenXR runtime is active. Start your headset software, or run Setup.bat and pick SteamVR.";
    return {};
}

static fs::path gameConfig(const IniText& modIni) {
    fs::path ini;
    std::error_code ec;
    if (auto p = modIni.get("GameIniPath"); p && !p->empty()) ini = widen(*p);
    if (ini.empty() || !fs::exists(ini, ec)) {
        ini.clear();
        // Never the bare "Bioshock" folder: that belongs to the original 2007 game.
        for (auto& root : {knownFolder(FOLDERID_RoamingAppData), knownFolder(FOLDERID_Documents)})
            for (auto sub : {L"BioshockHD", L"My Games\\BioshockHD", L"Bioshock Epic HD", L"My Games\\Bioshock Epic HD"})
                if (auto c = root / sub / L"Bioshock" / L"Bioshock.ini"; ini.empty() && fs::exists(c, ec)) ini = c;
    }
    return ini;
}

bool syncGameConfig(const IniText& modIni, std::string& err) {
    const fs::path ini = gameConfig(modIni);
    if (ini.empty()) {
        err = "The game has no config file yet. Run BioShock once from Steam, quit, then launch from here.";
        return false;
    }
    auto num = [&](const char* k, int def) {
        auto v = modIni.get(k);
        int n = v ? static_cast<int>(std::lround(atof(v->c_str()))) : 0;
        return std::to_wstring(n > 0 ? n : def);
    };
    const auto x = num("ResolutionX", 2750), y = num("ResolutionY", 2850), fov = num("GameFovDegrees", 100),
               an = num("Anisotropy", 16);
    const wchar_t *win = L"WinDrv.WindowsClient", *user = USER_SETTINGS, *render = L"Engine.RenderConfig";
    const std::tuple<const wchar_t*, const wchar_t*, std::wstring> rows[] = {
        {win, L"WindowedViewportX", x}, {win, L"WindowedViewportY", y},
        {win, L"FullscreenViewportX", x}, {win, L"FullscreenViewportY", y},
        {win, L"MenuViewportX", x}, {win, L"MenuViewportY", y},
        {win, L"StartupFullscreen", L"False"}, {win, L"WindowDisplayMode", L"0"},
        {user, L"HorizontalFOV", fov}, {user, L"bHorizontalFOVLock", L"True"}, {render, L"HorizontalFOVLock", L"True"},
        {render, L"LevelOfAnisotropy", an}, {L"D3DDrv.D3DRenderDevice", L"LevelOfAnisotropy", an},
        {L"D3DDrv10.D3DRenderDevice10", L"LevelOfAnisotropy", an}, {L"D3DDrv11.D3DRenderDevice11", L"LevelOfAnisotropy", an}};
    for (auto& [sec, key, val] : rows)
        if (!WritePrivateProfileStringW(sec, key, val.c_str(), ini.c_str())) {
            err = "Could not write the game's config: " + errorText(GetLastError());
            return false;
        }
    WritePrivateProfileStringW(nullptr, nullptr, nullptr, ini.c_str());
    return true;
}

DWORD findGameProcess() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe{sizeof(pe)};
    DWORD pid = 0;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !pid; ok = Process32NextW(snap, &pe))
        if (_wcsicmp(pe.szExeFile, GAME_EXE) == 0) pid = pe.th32ProcessID;
    CloseHandle(snap);
    return pid;
}

bool processHasModule(DWORD pid, const wchar_t* module) {
    HANDLE snap = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 5; ++i) {
        snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (snap != INVALID_HANDLE_VALUE || GetLastError() != ERROR_BAD_LENGTH) break;
    }
    if (snap == INVALID_HANDLE_VALUE) return false;
    MODULEENTRY32W me{sizeof(me)};
    bool found = false;
    for (BOOL ok = Module32FirstW(snap, &me); ok && !found; ok = Module32NextW(snap, &me))
        found = _wcsicmp(me.szModule, module) == 0;
    CloseHandle(snap);
    return found;
}

bool launchGame(const GameInfo& g, std::string& err) {
    // Steam starts it the normal way (overlay, playtime, cloud saves); any other copy is started directly.
    std::wstring target = g.steam ? std::wstring(L"steam://rungameid/") + STEAM_APPID : g.exe.wstring();
    auto r = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, g.dir().c_str(), SW_SHOWNORMAL));
    if (r > 32) return true;
    err = g.steam ? "Could not start the game through Steam. Is Steam installed?" : "Could not start BioshockHD.exe.";
    return false;
}
