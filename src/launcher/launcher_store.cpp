// BOZportable launcher: settings table, profiles and the files they live in.
//
//   <game>/launcher/launcher.ini          global settings ([global] key=value) and the active profile
//   <game>/launcher/profiles/<name>.ini   one per profile: its controls settings and key binds
//   <game>/main/bo1_launch.cfg            written before each match, exec'd by the game (+exec bo1_launch.cfg)
//
// Only settings the player has set (or that the game saved) are written, so anything left alone keeps the game's own
// default. After a match the launcher reads players/config.cfg back, so a change made in the in-game menu sticks.
#include "launcher.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace bo1l
{
namespace
{
[[maybe_unused]] std::vector<std::string> Range(int from, int to, int step = 1)
{
    std::vector<std::string> v;
    for (int i = from; i <= to; i += step)
        v.push_back(std::to_string(i));
    return v;
}

std::string Trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a]))
        ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1]))
        --b;
    return s.substr(a, b - a);
}

std::string Lower(std::string s)
{
    for (char &c : s)
        c = (char)std::tolower((unsigned char)c);
    return s;
}

void SetKV(std::vector<std::pair<std::string, std::string>> &kv, const std::string &k, const std::string &v)
{
    for (auto &p : kv)
        if (!strcmp(Lower(p.first).c_str(), Lower(k).c_str()))
        {
            p.second = v;
            return;
        }
    kv.emplace_back(k, v);
}

const std::string *GetKV(const std::vector<std::pair<std::string, std::string>> &kv, const std::string &k)
{
    for (auto &p : kv)
        if (!strcmp(Lower(p.first).c_str(), Lower(k).c_str()))
            return &p.second;
    return nullptr;
}

// minimal ini: [section] headers, key=value lines; lines in [binds] are kept verbatim
struct Ini
{
    std::vector<std::pair<std::string, std::string>> values;
    std::vector<std::string> binds;
};

Ini ReadIni(const fs::path &path)
{
    Ini ini;
    std::ifstream f(path);
    std::string line, section;
    while (std::getline(f, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const std::string t = Trim(line);
        if (t.empty() || t[0] == ';' || t[0] == '#')
            continue;
        if (t[0] == '[')
        {
            section = Lower(t.substr(1, t.find(']') - 1));
            continue;
        }
        if (section == "binds")
        {
            ini.binds.push_back(t);
            continue;
        }
        const size_t eq = t.find('=');
        if (eq == std::string::npos)
            continue;
        ini.values.emplace_back(Trim(t.substr(0, eq)), Trim(t.substr(eq + 1)));
    }
    return ini;
}

bool WriteText(const fs::path &path, const std::string &text)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    const fs::path tmp = path.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f)
            return false;
        f << text;
        if (!f)
            return false;
    }
    fs::rename(tmp, path, ec);
    if (ec)
    {
        fs::remove(path, ec);
        fs::rename(tmp, path, ec);
    }
    return !ec;
}

std::string QuoteCfg(const std::string &v)
{
    std::string out = "\"";
    for (char c : v)
        if (c != '"' && c != '\n' && c != '\r' && c != ';')
            out += c;
    return out + "\"";
}

// "seta r_picmip "1"" -> key r_picmip, value 1
bool ParseSeta(const std::string &line, std::string *key, std::string *value)
{
    std::istringstream in(line);
    std::string cmd;
    in >> cmd;
    if (Lower(cmd) != "seta" && Lower(cmd) != "set")
        return false;
    in >> *key;
    std::string rest;
    std::getline(in, rest);
    rest = Trim(rest);
    if (rest.size() >= 2 && rest.front() == '"')
    {
        const size_t end = rest.find('"', 1);
        rest = rest.substr(1, end == std::string::npos ? std::string::npos : end - 1);
    }
    *value = rest;
    return !key->empty();
}
} // namespace

const std::vector<Setting> &Settings()
{
    static const std::vector<Setting> s = [] {
        std::vector<Setting> v;
        auto toggle = [&](const char *key, const char *label, const char *tab, Scope scope, const char *def,
                          const char *help = nullptr) {
            v.push_back({ key, label, tab, scope, Kind::Toggle, 0, 1, 1, nullptr, {}, {}, def, nullptr, help });
        };
        auto slider = [&](const char *key, const char *label, const char *tab, Scope scope, float mn, float mx,
                          float st, const char *fmt, const char *def, const char *help = nullptr) {
            v.push_back({ key, label, tab, scope, Kind::Slider, mn, mx, st, fmt, {}, {}, def, nullptr, help });
        };
        auto combo = [&](const char *key, const char *label, const char *tab, Scope scope,
                         std::vector<std::string> values, std::vector<std::string> labels, const char *def,
                         const char *after = nullptr, const char *help = nullptr) {
            v.push_back({ key, label, tab, scope, Kind::Combo, 0, 0, 0, nullptr, std::move(values), std::move(labels),
                          def, after, help });
        };
        const Scope G = Scope::Global, P = Scope::Profile;

        // ---- Graphics
        combo("_preset", "Quality Preset", "Graphics", G, { "", "low", "medium", "high", "ultra" },
              { "Custom", "Low", "Medium", "High", "Ultra" }, "", nullptr,
              "Sets the options below at once; change any of them afterwards to fine-tune.");
#if defined(_WIN32)
        // DXVK is console only (r_backend dxvk) and the automatic fallback; the D3D9 + Vulkan presenter mode is retired
        combo("r_backend", "Renderer", "Graphics", G, { "native", "d3d9" }, { "Vulkan", "Direct3D 9" }, "native",
              nullptr,
              "Vulkan: the game's own Vulkan renderer, the fastest, with XeSS / FSR; shaders build in the background so "
              "gameplay doesn't stall. If your GPU can't run it the game falls back by itself. Direct3D 9: Windows' "
              "own, for troubleshooting.");
        combo("r_gpuDevice", "Graphics Device", "Graphics", G, {}, {}, "auto", nullptr,
              "Choose which GPU to use on systems with both integrated (iGPU) and dedicated (dGPU) graphics.");
#endif
        combo("r_picmip", "Texture Quality", "Graphics", G, { "0", "1", "2", "3" }, { "Extra", "High", "Normal", "Low" },
              "0", "seta r_picmip_manual \"1\"\nseta r_picmip_bump \"$v\"\nseta r_picmip_spec \"$v\"\n");
        combo("r_texFilterAnisoMax", "Anisotropic Filtering", "Graphics", G, { "1", "2", "4", "8", "16" },
              { "Off", "2x", "4x", "8x", "16x" }, "16");
        toggle("sm_enable", "Dynamic Shadows", "Graphics", G, "1");
        toggle("r_glow_allowed", "Bloom / Glow", "Graphics", G, "1");
        toggle("r_dof_enable", "Depth of Field", "Graphics", G, "1");
        toggle("r_specular", "Specular Lighting", "Graphics", G, "1");
        toggle("r_distortion", "Distortion Effects", "Graphics", G, "1");
        toggle("r_zfeather", "Soft Particles", "Graphics", G, "1");
        toggle("r_drawWater", "Water", "Graphics", G, "1");
        toggle("r_gfxopt_dynamic_foliage", "Dynamic Foliage", "Graphics", G, "1");
        toggle("cg_brass", "Shell Casings", "Graphics", G, "1");
#ifdef __APPLE__
        toggle("r_asyncShaders", "Compile Shaders in Background", "Graphics", G, "1",
               "Shaders the game has not compiled yet are built while you keep playing (a few things appear a moment "
               "late) instead of the game pausing for each one. A small bar at the bottom left shows the progress.");
#else
        toggle("r_asyncShaders", "Compile Shaders in Background", "Graphics", G, "1",
               "Vulkan renderer: shaders the game has not compiled yet are built while you keep playing (a few things "
               "appear a moment late) instead of the game pausing for each one. A small bar at the bottom left shows "
               "the progress.");
#endif

        // ---- Display (r_mode and r_monitor values are filled from the system at run time)
        combo("_displaymode", "Display Mode", "Display", G, { "windowed", "borderless", "fullscreen" },
              { "Windowed", "Borderless Window", "Fullscreen" }, "borderless");
        combo("r_mode", "Resolution", "Display", G, {}, {}, "");
        combo("r_monitor", "Monitor", "Display", G, {}, {}, "0");
        combo("_refresh", "Refresh Rate", "Display", G, {}, {}, "auto", nullptr,
              "Fullscreen: the display's refresh rate. Match Display uses the rate the display already runs at, so "
              "VSync follows it (120 Hz, 144 Hz...) instead of holding the game at 60.");
        combo("r_aspectRatio", "Aspect Ratio", "Display", G, { "auto", "standard", "wide 16:10", "wide 16:9" },
              { "Automatic", "4:3", "16:10", "16:9" }, "auto");
        toggle("r_vsync", "VSync", "Display", G, "1");
        combo("com_maxfps", "Frame Rate Limit", "Display", G, { "30", "60", "90", "120", "144", "165", "240", "0" },
              { "30", "60", "90", "120", "144", "165", "240", "Unlimited" }, "0");
        slider("r_gamma", "Brightness", "Display", G, 0.5f, 2.0f, 0.05f, "%.2f", "1");
#if defined(_WIN32)
        // upscaling: the quality modes set the render resolution; the slider fine-tunes it (Custom)
        // MSAA is one of the upscaler choices (r_aaSamples, full render resolution, no upscaler): WriteLaunchCfg
        // writes "msaaN" as r_vk_upscale off + r_aaSamples N; every other choice writes r_aaSamples 1
        combo("r_vk_upscale", "Upscaler", "Display", G, { "off", "xess_on", "fsr_on", "msaa2", "msaa4", "msaa8" },
              { "Off", "Intel XeSS", "AMD FSR", "MSAA 2x", "MSAA 4x", "MSAA 8x" }, "off", nullptr,
              "Vulkan renderer: XeSS and FSR scale the frame drawn at Render Resolution up to the window (Off: a plain "
              "stretch). MSAA smooths edges at full resolution instead, at a cost in frame rate.");
        combo("_upscalequality", "Upscaler Quality", "Display", G, { "1", "0.77", "0.67", "0.59", "0.5", "custom" },
              { "Native AA (100%)", "Ultra Quality (77%)", "Quality (67%)", "Balanced (59%)", "Performance (50%)",
                "Custom" },
              "1", nullptr,
              "Native AA: full resolution with the upscaler's anti-aliasing. The others draw fewer pixels for more "
              "frames per second.");
        slider("r_renderScale", "Render Resolution", "Display", G, 0.5f, 1.0f, 0.01f, "pct", "1",
               "Vulkan: the 3D scene at this share of the resolution, upscaled, with the HUD and menus sharp at full "
               "size (any display mode). Direct3D 9, Borderless Window: the whole frame at this share of the monitor "
               "(50% of 4K is 1080p).");
        slider("r_vk_sharpness", "Upscaler Sharpness", "Display", G, 0.0f, 1.0f, 0.05f, "%.2f", "0.5");
#elif defined(__ANDROID__)
        slider("r_renderScale", "Render Resolution", "Display", G, 0.5f, 1.0f, 0.01f, "pct", "1",
               "The 3D scene at this share of the screen's resolution, upscaled, with the HUD and menus sharp at full "
               "size. Lower is faster and saves battery.");
        combo("r_sgsr", "Upscaler", "Display", G, { "2", "1", "0" },
              { "Snapdragon GSR 2 (temporal)", "Snapdragon GSR 1 (spatial)", "Off (plain stretch)" }, "2", nullptr,
              "Used below 100% Render Resolution. GSR 2 builds each frame from earlier ones too: smooth edges and more "
              "detail. GSR 1 sharpens one frame's edges: a little faster.");
        slider("r_vk_sharpness", "Upscaler Sharpness", "Display", G, 0.0f, 1.0f, 0.05f, "%.2f", "0.5");
#elif defined(__APPLE__)
        slider("r_renderScale", "Render Resolution", "Display", G, 0.5f, 1.0f, 0.01f, "pct", "1",
               "The 3D scene at this share of the resolution, with the HUD and menus sharp at full size. Metal: "
               "upscaled by Apple's MetalFX. Vulkan: a plain stretch.");
#endif
#if !defined(_WIN32)
        // with the render resolution, not the graphics presets (on Windows it is one of the Upscaler choices)
        combo("r_aaSamples", "Anti-Aliasing (MSAA)", "Display", G, { "1", "2", "4", "8" }, { "Off", "2x", "4x", "8x" },
              "1");
#endif
        toggle("bo1_crosshair", "Crosshair", "Display", P, "1",
               "Shows the weapon crosshair in game (saved per profile).");
        slider("bo1_uiScale", "HUD Size", "Display", P, 0.7f, 1.3f, 0.05f, "pct", "1",
               "Makes the in-game HUD (points, ammo, perks, round) larger or smaller (saved per profile).");
        combo("bo1_splitvertical", "Two-Player Splitscreen", "Display", G, { "0", "1" }, { "Top / Bottom", "Side by Side" },
              "0", nullptr, "How two players on this screen share it.");
        slider("safeArea_horizontal", "HUD Safe Zone (Width)", "Display", P, 0.80f, 1.0f, 0.01f, "%.2f", "0.98",
               "Brings the in-game HUD in from the left and right screen edges (saved per profile).");
        slider("safeArea_vertical", "HUD Safe Zone (Height)", "Display", P, 0.80f, 1.0f, 0.01f, "%.2f", "0.98",
               "Brings the in-game HUD in from the top and bottom screen edges (saved per profile).");
#ifdef __APPLE__
        combo("_renderer", "Renderer", "Display", G, { "metal", "dxvk" }, { "Metal (native)", "Vulkan (DXVK + MoltenVK)" },
              "metal", nullptr,
              "Metal draws the game directly on your Mac's GPU: no translation layers, shaders compiled in the background. "
              "Vulkan (DXVK + MoltenVK) is the older compatibility path.");
#endif
        toggle("_menunumbers", "Background Numbers", "Display", G, "1",
               "The flickering red numbers from the original game's main menu behind the launcher (read from your "
               "game files).");
        combo("_uiscale", "Launcher Scale", "Display", G, { "0.75", "0.9", "1", "1.1", "1.25", "1.5", "1.75", "2" },
              { "75%", "90%", "100%", "110%", "125%", "150%", "175%", "200%" }, "1", nullptr,
              "Size of this launcher's text and controls (on top of the automatic size for your screen).");

        // ---- Audio
        slider("snd_menu_master", "Master Volume", "Audio", G, 0, 1, 0.05f, "%.2f", "1");
        slider("snd_menu_music", "Music Volume", "Audio", G, 0, 1, 0.05f, "%.2f", "1");
        slider("snd_menu_sfx", "Effects Volume", "Audio", G, 0, 1, 0.05f, "%.2f", "1");
        slider("snd_menu_voice", "Dialogue Volume", "Audio", G, 0, 1, 0.05f, "%.2f", "1");
        slider("snd_menu_cinematic", "Cinematic Volume", "Audio", G, 0, 1, 0.05f, "%.2f", "1");
        combo("_voicemode", "Voice Chat", "Audio", G, { "off", "ptt", "open" }, { "Off", "Push to Talk", "Open Mic" },
              "ptt");
        slider("_voicevolume", "Voice Chat Volume", "Audio", G, 0, 1, 0.05f, "%.2f", "1");
        slider("_micthreshold", "Open Mic Sensitivity", "Audio", G, 0, 1, 0.05f, "%.2f", "0.3");
        toggle("_menumusic", "Launcher Music", "Audio", G, "1",
               "Five's elevator music in the launcher (read from your game files). Stops while the game runs.");
        slider("_menumusicvolume", "Launcher Music Volume", "Audio", G, 0, 1, 0.05f, "%.2f", "0.5");

        // ---- Controls (per profile)
        slider("sensitivity", "Mouse Sensitivity", "Controls", P, 0.5f, 30.0f, 0.5f, "%.1f", "5");
        toggle("input_invertPitch", "Invert Look", "Controls", P, "0");
        slider("input_viewSensitivity", "Stick Sensitivity", "Controls", P, 0.25f, 3.0f, 0.05f, "%.2f", "1");
        combo("gpad_sticksConfig", "Stick Layout", "Controls", P,
              { "thumbstick_default", "thumbstick_southpaw", "thumbstick_legacy", "thumbstick_legacysouthpaw" },
              { "Default", "Southpaw", "Legacy", "Legacy Southpaw" }, "thumbstick_default", "bindgpsticksconfigs\n");
        combo("gpad_aimassist", "Aim Assist", "Controls", P, { "0", "1", "2" }, { "Off", "Slowdown", "Console Default" },
              "2");
        toggle("gpad_rumble", "Controller Vibration", "Controls", P, "1");
        slider("gpad_stick_deadzone_min", "Stick Deadzone", "Controls", P, 0.0f, 0.5f, 0.01f, "%.2f", "0.2");
        combo("gpad_gyro", "Gyro Aiming", "Controls", P, { "0", "1", "2" }, { "Off", "Always On", "While Aiming" }, "2");
        slider("gpad_gyro_sens", "Gyro Sensitivity", "Controls", P, 0.1f, 10.0f, 0.05f, "%.2f", "1.00");
        toggle("gpad_gyro_invert", "Invert Gyro", "Controls", P, "0");
        slider("cg_fov", "Field of View", "Controls", P, 65.0f, 120.0f, 1.0f, "%.0f", "65",
               "Saved per profile. Changing it in game (the options menu or the settings panel) is kept here too.");
        // the game keeps its field of view in bo1_mod_fov (the options menu's slider, saved in players\bo1_shared.cfg,
        // put back whenever a map or script resets cg_fov): both carry the profile's value
        v.back().after = "seta bo1_mod_fov \"$v\"\n";
        combo("_pttbutton", "Push-to-Talk Button", "Controls", P, { "back", "dpad_down", "l3", "v", "caps", "mouse4" },
              { "Controller: View / Back", "Controller: D-Pad Down", "Controller: Left Stick Click", "Keyboard: V",
                "Keyboard: Caps Lock", "Mouse: Button 4" },
              "back");
        // ---- VR (the headset: OpenXR, BO1_VR=1 or a "vr" file in the game folder)
        toggle("_vr", "Play in VR", "VR", G, "0",
               "Starts the game in the headset (an OpenXR runtime: SteamVR, the Steam Frame). Your hands are tracked: "
               "guns are held, aimed and reloaded by hand.");
        combo("vr_eyeSize", "Headset Resolution", "VR", G, { "1088", "1216", "1344", "1536", "1728" },
              { "Low (1088)", "Medium (1216)", "High (1344)", "Very High (1536)", "Native (1728)" }, "1344", nullptr,
              "Each eye's picture, in pixels across. Lower holds the headset's frame rate on a standalone headset.");
        toggle("vr_wristLimit", "Natural Wrists", "VR", G, "1",
               "Hands bend at the wrist only as far as a wrist does; their twist is taken by the forearm.");
        toggle("vr_gripFromGame", "Game's Own Grips", "VR", G, "1",
               "Each gun held as the game's own arms hold it, its grip in your hand.");
        toggle("vr_aimFromEye", "Aim Along the Barrel", "VR", G, "1",
               "Shots land where the barrel points (aimed from the eye at what the barrel points at).");
        toggle("vr_crosshair", "Crosshairs", "VR", G, "0", "A crosshair where each gun points.");
        toggle("vr_classicControls", "Classic Reloads and Throws", "VR", G, "0",
               "A reloads the gun in your hand with the game's own animation (and guns reload themselves when empty); "
               "the right bumper throws a grenade and the left a tactical, as in the flat game. Reloading and throwing "
               "by hand still work.");
        toggle("vr_partHints", "Part Hints", "VR", G, "1",
               "A small circle marks a gun's slide, bolt, pump or magazine well when your other hand comes near it.");
        toggle("vr_hudPersistent", "Always Show Ammo and Wrist", "VR", G, "0",
               "The guns' rounds and the wrist's points and health always shown, not only when you look at them.");
        combo("vr_scope", "Scope Picture", "VR", G, { "0", "384", "512", "768" }, { "Off", "Low", "Medium", "High" }, "512",
              nullptr, "A scope shows its own zoomed view on its lens when you aim down it. It draws the world once more "
              "while you do, so a higher setting costs more GPU time.");
        combo("vr_foveation", "Foveated Rendering", "VR", G, { "0", "1", "2" }, { "Off", "Fixed (lens centre)", "Eye-tracked" },
              "2", nullptr, "Draws less detail away from where you look, for a faster frame. Eye-tracked follows your eyes; "
              "without eye tracking it falls back to the lens centre.");
        combo("vr_resolution", "VR Resolution", "VR", G, { "0.8", "1.0", "1.15", "1.3" },
              { "80% (lighter)", "100% (headset's recommended)", "115% (sharper)", "130% (sharpest)" }, "1.0", nullptr,
              "The eyes drawn at this times the headset's recommended size. Higher is sharper where you look; with "
              "eye-tracked foveation the rest stays light, and the foveated area shrinks if the GPU nears its frame time.");
        slider("vr_gunWeight", "Gun Weight", "VR", G, 0.0f, 2.0f, 0.1f, "%.1f", "1.0",
               "How much heavier guns held in one hand lag quick wrist turns (0: none). A second hand steadies them.");
        slider("vr_spread", "Gun Spread", "VR", G, 0.0f, 1.0f, 0.05f, "%.2f", "0.25",
               "How much the guns' shots spread, as a share of their aimed-down-the-sights spread (0: dead on).");
        toggle("vr_ammoOnInspect", "Ammo When Inspected", "VR", G, "1",
               "A gun's rounds shown only while you hold it up and turn it on its side; off: always beside it.");
        slider("vr_armFollow", "Shoulders Follow Hands", "VR", G, 0.0f, 1.0f, 0.05f, "%.2f", "0.6",
               "How far the arms' shoulders turn toward your hands as you reach across.");
        combo("vr_armRoot", "Shoulder Height", "VR", G, { "-1 0 -4", "-1 0 -6", "-1 0 -8", "-1 0 -10" },
              { "High", "Normal", "Low", "Very Low" }, "-1 0 -6", nullptr,
              "Where the arms hang from below your eyes (tall or short arms).");
        toggle("vr_staticHud", "Flat HUD Too", "VR", G, "0",
               "The game's own screen HUD (score, ammo, compass) drawn too, as well as what's on the guns and your arm.");
        return v;
    }();
    return s;
}

const Setting *FindSetting(const char *key)
{
    for (const Setting &s : Settings())
        if (!strcmp(Lower(s.key).c_str(), Lower(key).c_str()))
            return &s;
    return nullptr;
}

std::string SanitizeName(const std::string &name)
{
    std::string out;
    for (char c : name)
    {
        if (std::isalnum((unsigned char)c) || c == ' ' || c == '_' || c == '-' || c == '.')
            out += c;
        if (out.size() >= 24)
            break;
    }
    return Trim(out);
}

void Store::Load(const std::string &dir)
{
    gameDir = dir;
    launcherDir = (fs::path(dir) / "launcher").string();
    global.clear();
    profiles.clear();
    const Ini main = ReadIni(fs::path(launcherDir) / "launcher.ini");
    global = main.values;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(fs::path(launcherDir) / "profiles", ec))
    {
        if (e.path().extension() != ".ini")
            continue;
        const Ini ini = ReadIni(e.path());
        Profile p;
        p.name = e.path().stem().string();
        if (const std::string *n = GetKV(ini.values, "_name"))
            p.name = *n;
        for (const auto &kv : ini.values)
            if (kv.first != "_name")
                p.values.push_back(kv);
        p.binds = ini.binds;
        profiles.push_back(std::move(p));
    }
    std::sort(profiles.begin(), profiles.end(),
              [](const Profile &a, const Profile &b) { return Lower(a.name) < Lower(b.name); });
    if (profiles.empty())
    {
        Profile p;
        p.name = "Player";
        profiles.push_back(p);
    }
#if defined(_WIN32)
    // once: MSAA moved from the graphics settings (and presets) to the Upscaler choices. An MSAA level chosen before
    // carries over when no upscaler was on; with an upscaler on it is dropped (the two do not go together)
    if (GetGlobal("_msaaMoved", "") != "1")
    {
        const int aa = atoi(GetGlobal("r_aaSamples", "1").c_str());
        if (aa > 1 && GetGlobal("r_vk_upscale", "off") == "off")
            SetGlobal("r_vk_upscale", "msaa" + std::to_string(aa == 2 || aa == 4 ? aa : 8));
        SetGlobal("r_aaSamples", "");
        SetGlobal("_msaaMoved", "1");
    }
#endif
#if defined(_WIN32)
    // once: the native Vulkan renderer becomes the default for whoever was on the previous one (DXVK); an explicit
    // Direct3D 9 choice stays
    if (GetGlobal("_rendererDefault", "") != "native")
    {
        const std::string be = GetGlobal("r_backend", "2");
        if (be == "2" || be.empty())
            SetGlobal("r_backend", "3");
        SetGlobal("_rendererDefault", "native");
    }
    // the Renderer choice is Vulkan or Direct3D 9, saved by name. Once: DXVK (left the menus) becomes Vulkan; from then on
    // a DXVK the player sets from the game's console is kept. Always: the retired D3D9 + Vulkan presenter becomes Vulkan
    {
        std::string be = Lower(GetGlobal("r_backend", "native"));
        const bool once = GetGlobal("_rendererTwo", "") != "1";
        if (be == "3" || be == "1" || be == "vulkan" || be.empty() || (once && (be == "2" || be == "dxvk")))
            be = "native";
        else if (be == "0")
            be = "d3d9";
        else if (be == "2")
            be = "dxvk";
        SetGlobal("r_backend", be);
        SetGlobal("_rendererTwo", "1");
    }
#endif
    activeProfile = 0;
    const std::string want = GetGlobal("_profile");
    for (size_t i = 0; i < profiles.size(); ++i)
        if (profiles[i].name == want)
            activeProfile = (int)i;
}

void Store::Save() const
{
    std::string text = "; BOZportable launcher settings\n[global]\n";
    for (const auto &kv : global)
        text += kv.first + "=" + kv.second + "\n";
    WriteText(fs::path(launcherDir) / "launcher.ini", text);
    std::error_code ec;
    // profiles: one file each; remove files of deleted / renamed profiles
    std::vector<fs::path> keep;
    for (const Profile &p : profiles)
    {
        std::string t = "; BOZportable profile\n[profile]\n_name=" + p.name + "\n";
        for (const auto &kv : p.values)
            t += kv.first + "=" + kv.second + "\n";
        if (!p.binds.empty())
        {
            t += "[binds]\n";
            for (const std::string &b : p.binds)
                t += b + "\n";
        }
        const fs::path path = fs::path(launcherDir) / "profiles" / (SanitizeName(p.name) + ".ini");
        WriteText(path, t);
        keep.push_back(path);
    }
    for (const auto &e : fs::directory_iterator(fs::path(launcherDir) / "profiles", ec))
        if (e.path().extension() == ".ini" && std::find(keep.begin(), keep.end(), e.path()) == keep.end())
            fs::remove(e.path(), ec);
}

std::string Store::GetGlobal(const char *key, const char *def) const
{
    const std::string *v = GetKV(global, key);
    return v ? *v : std::string(def);
}

void Store::SetGlobal(const char *key, const std::string &v)
{
    SetKV(global, key, v);
}

Profile &Store::Active()
{
    activeProfile = std::clamp(activeProfile, 0, (int)profiles.size() - 1);
    return profiles[activeProfile];
}

std::string Store::Get(const char *key) const
{
    const Setting *s = FindSetting(key);
    if (s && s->scope == Scope::Profile && !profiles.empty())
    {
        const Profile &p = profiles[std::clamp(activeProfile, 0, (int)profiles.size() - 1)];
        if (const std::string *v = GetKV(p.values, key))
            return *v;
        return s->def ? s->def : "";
    }
    return GetGlobal(key, s && s->def ? s->def : "");
}

void Store::Set(const char *key, const std::string &v)
{
    const Setting *s = FindSetting(key);
    if (s && s->scope == Scope::Profile)
        SetKV(Active().values, key, v);
    else
        SetGlobal(key, v);
}

int Store::AddProfile(const std::string &name)
{
    std::string n = SanitizeName(name);
    if (n.empty())
        n = "Player";
    std::string unique = n;
    for (int i = 2;; ++i)
    {
        bool clash = false;
        for (const Profile &p : profiles)
            clash |= Lower(p.name) == Lower(unique);
        if (!clash)
            break;
        unique = n + " " + std::to_string(i);
    }
    Profile p;
    p.name = unique;
    profiles.push_back(p);
    return (int)profiles.size() - 1;
}

void Store::RemoveProfile(int idx)
{
    if (profiles.size() <= 1 || idx < 0 || idx >= (int)profiles.size())
        return;
    profiles.erase(profiles.begin() + idx);
    activeProfile = std::clamp(activeProfile, 0, (int)profiles.size() - 1);
}

bool Store::RenameProfile(int idx, const std::string &name)
{
    const std::string n = SanitizeName(name);
    if (n.empty() || idx < 0 || idx >= (int)profiles.size())
        return false;
    for (size_t i = 0; i < profiles.size(); ++i)
        if ((int)i != idx && Lower(profiles[i].name) == Lower(n))
            return false;
    profiles[idx].name = n;
    return true;
}

bool Store::WriteLaunchCfg(std::string *error) const
{
    std::string t = "// written by the BOZportable launcher before each match\n";
#if defined(_WIN32)
    const std::string upscale = GetGlobal("r_vk_upscale", "off");
    const bool msaa = upscale.rfind("msaa", 0) == 0;
#endif
    auto emit = [&](const Setting &s, const std::string &v) {
        if (s.key[0] == '_')
            return;
#if defined(_WIN32)
        if (!strcmp(s.key, "r_vk_upscale"))
        {
            t += "seta r_vk_upscale " + QuoteCfg(msaa ? "off" : v) + "\n";
            return;
        }
        if (!strcmp(s.key, "r_renderScale") && msaa)
        {
            t += "seta r_renderScale \"1\"\n";
            return;
        }
#endif
        t += "seta " + std::string(s.key) + " " + QuoteCfg(v) + "\n";
        if (s.after)
        {
            std::string a = s.after;
            for (size_t p; (p = a.find("$v")) != std::string::npos;)
                a.replace(p, 2, v);
            t += a;
            if (!a.empty() && a.back() != '\n')
                t += "\n";
        }
    };
    const Profile &prof = profiles[std::clamp(activeProfile, 0, (int)profiles.size() - 1)];
    // binds first (unbindall resets them), then the settings: a stick layout re-binds the sticks after
    if (!prof.binds.empty())
    {
        t += "unbindall\n";
        for (const std::string &b : prof.binds)
            t += b + "\n";
    }
    for (const Setting &s : Settings())
    {
        const std::string *v = s.scope == Scope::Profile ? GetKV(prof.values, s.key) : GetKV(global, s.key);
        if (v && !v->empty())
            emit(s, *v);
        else if (s.def && (!strcmp(s.key, "r_shaderWarming") || !strcmp(s.key, "r_asyncShaders")))
            emit(s, s.def); // the default too: the game's own saved value (a precompile run sets warming) must not stick
    }
#if defined(_WIN32)
    // MSAA only as an Upscaler choice: every other choice turns it off
    t += "seta r_aaSamples \"" + std::string(msaa ? upscale.substr(4) : "1") + "\"\n";
#endif
    {
        // Refresh Rate: a chosen rate (Match Display is passed on the command line: bo1_refreshAuto)
        const std::string hz = GetGlobal("_refresh", "auto");
        if (hz != "auto" && atoi(hz.c_str()) > 0)
            t += "seta r_displayRefresh \"" + std::to_string(atoi(hz.c_str())) + " Hz\"\n";
    }
    const std::string mode = GetGlobal("_displaymode", "");
    if (mode == "windowed")
        t += "seta r_fullscreen \"0\"\nseta r_borderless \"0\"\n";
    else if (mode == "borderless")
        t += "seta r_fullscreen \"0\"\nseta r_borderless \"1\"\n";
    else if (mode == "fullscreen")
        t += "seta r_fullscreen \"1\"\nseta r_borderless \"0\"\n";
    t += "seta name " + QuoteCfg(prof.name) + "\n";
    const fs::path path = fs::path(gameDir) / "main" / "bo1_launch.cfg";
    if (!WriteText(path, t))
    {
        if (error)
            *error = "Could not write " + path.string();
        return false;
    }
    return true;
}

void Store::ReadBackGameConfig()
{
    std::ifstream f(fs::path(gameDir) / "players" / "config.cfg");
    if (!f)
        return;
    Profile &prof = Active();
    std::vector<std::string> binds;
    std::string line, key, value;
    bool fullscreen = false, borderless = false, sawMode = false;
    int aaSamples = 0; // r_aaSamples as the game left it: MSAA is an Upscaler choice on Windows
    float modFov = 0.0f; // bo1_mod_fov as the game left it (the field of view the player chose in game)
    while (std::getline(f, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const std::string t = Trim(line);
        const std::string lt = Lower(t);
        if (!lt.compare(0, 5, "bind ") || !lt.compare(0, 6, "bind2 ") || !lt.compare(0, 7, "bindgp ")
            || !lt.compare(0, 8, "bindaxis"))
        {
            binds.push_back(t);
            continue;
        }
        if (!ParseSeta(t, &key, &value))
            continue;
        if (Lower(key) == "r_fullscreen")
            fullscreen = value == "1", sawMode = true;
        else if (Lower(key) == "r_borderless")
            borderless = value == "1", sawMode = true;
        else if (Lower(key) == "r_aasamples")
            aaSamples = atoi(value.c_str());
        else if (Lower(key) == "bo1_mod_fov")
            modFov = (float)atof(value.c_str());
        const Setting *s = FindSetting(key.c_str());
        if (!s || s->key[0] == '_')
            continue;
        if (s->scope == Scope::Profile)
            SetKV(prof.values, s->key, value);
        else
            SetKV(global, s->key, value);
    }
    if (!binds.empty())
        prof.binds = binds;
    if (sawMode)
        SetGlobal("_displaymode", fullscreen ? "fullscreen" : (borderless ? "borderless" : "windowed"));
    // the field of view: the engine saves the options menu's value in players\bo1_shared.cfg as it changes (newer
    // than config.cfg, which is written at exit); it becomes the profile's Field of View
    {
        std::ifstream sh(fs::path(gameDir) / "players" / "bo1_shared.cfg");
        std::string l, k, v;
        while (std::getline(sh, l))
        {
            if (!l.empty() && l.back() == '\r')
                l.pop_back();
            if (ParseSeta(Trim(l), &k, &v) && Lower(k) == "bo1_mod_fov")
                modFov = (float)atof(v.c_str());
        }
    }
    if (modFov >= 65.0f && modFov <= 120.0f)
        SetKV(prof.values, "cg_fov", std::to_string((int)(modFov + 0.5f)));
#if defined(_WIN32)
    // the game keeps MSAA as r_vk_upscale off + r_aaSamples N; the launcher shows it as the Upscaler "MSAA Nx"
    if (aaSamples > 1 && GetGlobal("r_vk_upscale", "off") == "off")
        SetGlobal("r_vk_upscale", "msaa" + std::to_string(aaSamples == 2 || aaSamples == 4 ? aaSamples : 8));
#endif
}
} // namespace bo1l
