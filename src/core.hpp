#pragma once
#include <windows.h>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

inline constexpr const wchar_t* STEAM_APPID = L"409710";
inline constexpr const wchar_t* GAME_EXE = L"BioshockHD.exe";
inline constexpr const wchar_t* MOD_DLL = L"BioshockVR.dll";

std::wstring widen(const std::string& s);
std::string narrow(const std::wstring& w);
void logLine(const std::string& line);

// ---- the mod's ini -------------------------------------------------------------------------------------------------
// Edits "key=value" lines of the [VR] section in place. Comments, order, line endings and every other key are kept.
class IniText {
public:
    bool load(const fs::path& p, std::string& err);
    bool save(const fs::path& p, std::string& err) const; // temp file + rename, so a crash cannot truncate it
    std::optional<std::string> get(const std::string& key) const;
    void set(const std::string& key, const std::string& value);

private:
    bool find(const std::string& key, size_t& valueStart, size_t& valueEnd) const;
    std::string text_;
};

// ---- options -------------------------------------------------------------------------------------------------------
enum class OptType { Toggle, Choice, Slider };

struct Choice {
    const char* label;
    std::vector<std::pair<const char*, const char*>> values; // ini key -> value
};

struct Option {
    const char* id;
    OptType type;
    const char* label;
    const char* help;
    std::vector<const char*> keys; // Toggle / Slider use keys[0]; a Choice may cover several
    double def = 0;                // UI units; for a Choice the default index
    double mn = 0, mx = 1, mul = 1; // slider range, and ini value = UI value * mul
    const char* fmt = "%.0f";
    bool inGame = false; // a True/False of the game's own Bioshock.ini instead of the mod's ini
    std::vector<Choice> choices;

    float v = 0;     // UI value / choice index (-1 = the file holds something custom)
    float saved = 0; // what the file holds
    bool dirty() const { return v != saved; }
    bool on() const { return v != 0; }
};

struct Settings {
    std::vector<Option> options;
    Settings();
    Option& operator[](const char* id);
    void read(const IniText& ini);
    void write(IniText& ini) const; // changed options only
    bool writeGame(const IniText& modIni, std::string& err) const; // the same for the inGame ones
    void resetToDefaults();
    bool dirty() const;
};

// ---- game ----------------------------------------------------------------------------------------------------------
struct Prefs {
    std::wstring exePath; // chosen by hand; empty = find it
    bool closeAfterLaunch = true;
};
void loadPrefs(Prefs& p);
void savePrefs(const Prefs& p);
void setDataRoot(const fs::path& p); // tests

struct GameInfo {
    fs::path exe; // empty = not found
    bool steam = false;
    bool modFiles = false; // mod dll, loader proxy and ini are all there
    bool xrLoader = false; // Setup.bat has been run
    bool steamVrLoader = false;
    std::string runtime; // active 32-bit OpenXR runtime, "" = none
    fs::path dir() const { return exe.parent_path(); }
    fs::path modIni() const { return dir() / L"BioshockVR.ini"; }
    std::string problem() const; // "" = ready to launch
};
GameInfo findGame(const Prefs& p);

// Resolution, FOV, anisotropy and windowed mode into the game's own config (what the mod's Setup.bat does). The game
// reads that file before the mod loads, so this has to happen before launch.
bool syncGameConfig(const IniText& modIni, std::string& err);

DWORD findGameProcess();
bool processHasModule(DWORD pid, const wchar_t* module);
bool launchGame(const GameInfo& g, std::string& err);
