// Wii U Native for Linux — the launcher: setup, the library and play, made for the AYN Thor's top screen and its controller (touch and mouse work too).
// Its look, file browser and setting rows come from the Peanuts Native for Linux port's launcher.
#include "core.hpp"
#include "imgui.h"
#include "imgui_internal.h"
#include "backends/imgui_impl_sdl3.h"
#include "backends/imgui_impl_sdlrenderer3.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstring>
#include <dirent.h>
#include <functional>
#include <map>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_TGA
#include "stb_image.h"

using namespace wn;

// ---------- look ----------
static float S = 1.f;   // scale: 1 at 1080 pixels of height
static ImFont *F_REG, *F_SEMI, *F_DISP;
static const ImU32 C_BG = IM_COL32(13, 15, 20, 255), C_PANEL = IM_COL32(22, 25, 32, 255), C_CARD = IM_COL32(28, 32, 41, 255), C_CARD_HI = IM_COL32(37, 42, 54, 255),
    C_ACCENT = IM_COL32(47, 179, 240, 255), C_ACCENT_SOFT = IM_COL32(140, 214, 248, 255), C_TEXT = IM_COL32(236, 239, 244, 255), C_DIM = IM_COL32(154, 163, 178, 255),
    C_FAINT = IM_COL32(98, 106, 122, 255), C_OK = IM_COL32(91, 209, 139, 255), C_WARN = IM_COL32(242, 166, 90, 255), C_ERR = IM_COL32(242, 109, 109, 255);
static ImVec4 v4(ImU32 c) { return ImGui::ColorConvertU32ToFloat4(c); }
static float px(float v) { return std::round(v * S); }

static void apply_style() {
    ImGuiStyle &st = ImGui::GetStyle(); st = ImGuiStyle();
    st.WindowRounding = px(18); st.ChildRounding = px(16); st.FrameRounding = px(12); st.GrabRounding = px(12); st.PopupRounding = px(16); st.ScrollbarRounding = px(10);
    st.WindowPadding = ImVec2(px(28), px(24)); st.FramePadding = ImVec2(px(22), px(14)); st.ItemSpacing = ImVec2(px(16), px(14)); st.ItemInnerSpacing = ImVec2(px(12), px(10));
    st.ScrollbarSize = px(14); st.WindowBorderSize = 0; st.ChildBorderSize = 0; st.FrameBorderSize = 0; st.PopupBorderSize = 0;
    st.FontSizeBase = px(26); st.FontScaleMain = 1.f;
    ImVec4 *c = st.Colors;
    c[ImGuiCol_Text] = v4(C_TEXT); c[ImGuiCol_TextDisabled] = v4(C_FAINT); c[ImGuiCol_WindowBg] = v4(C_BG); c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = v4(C_PANEL); c[ImGuiCol_FrameBg] = v4(C_CARD); c[ImGuiCol_FrameBgHovered] = v4(C_CARD_HI); c[ImGuiCol_FrameBgActive] = v4(C_CARD_HI);
    c[ImGuiCol_Button] = v4(C_CARD); c[ImGuiCol_ButtonHovered] = v4(C_CARD_HI); c[ImGuiCol_ButtonActive] = v4(IM_COL32(48, 54, 68, 255));
    c[ImGuiCol_Header] = v4(C_CARD); c[ImGuiCol_HeaderHovered] = v4(C_CARD_HI); c[ImGuiCol_HeaderActive] = v4(IM_COL32(48, 54, 68, 255));
    c[ImGuiCol_CheckMark] = v4(C_ACCENT); c[ImGuiCol_SliderGrab] = v4(C_ACCENT); c[ImGuiCol_SliderGrabActive] = v4(C_ACCENT_SOFT);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0); c[ImGuiCol_ScrollbarGrab] = v4(IM_COL32(52, 58, 72, 255)); c[ImGuiCol_ScrollbarGrabHovered] = v4(IM_COL32(70, 77, 94, 255));
    c[ImGuiCol_NavCursor] = v4(C_ACCENT); c[ImGuiCol_Separator] = v4(IM_COL32(40, 45, 57, 255)); c[ImGuiCol_TextSelectedBg] = v4(IM_COL32(47, 179, 240, 90));
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.6f); c[ImGuiCol_PlotHistogram] = v4(C_ACCENT);
}

// ---------- textures ----------
static SDL_Renderer *R;
static std::map<std::string, SDL_Texture *> g_tex;
static SDL_Texture *texture(const std::string &path) {
    if (path.empty()) return nullptr;
    auto it = g_tex.find(path); if (it != g_tex.end()) return it->second;
    int w, h, n; unsigned char *px_ = stbi_load(path.c_str(), &w, &h, &n, 4); SDL_Texture *t = nullptr;
    if (px_) { t = SDL_CreateTexture(R, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h); if (t) { SDL_UpdateTexture(t, nullptr, px_, w * 4); SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND); SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR); } stbi_image_free(px_); }
    g_tex[path] = t; return t;
}

// ---------- drawing helpers ----------
static void text_at(ImDrawList *dl, ImFont *f, float size, ImVec2 p, ImU32 col, const char *s, float wrap = 0) { dl->AddText(f, px(size), p, col, s, nullptr, wrap); }
static ImVec2 text_size(ImFont *f, float size, const char *s, float wrap = -1) { return f->CalcTextSizeA(px(size), FLT_MAX, wrap < 0 ? 0 : wrap, s); }
static void draw_mark(ImDrawList *dl, ImVec2 c, float r, ImU32 col) {   // the mark: a Wii U GamePad (body, screen, two sticks)
    dl->AddRectFilled(ImVec2(c.x - r * 1.9f, c.y - r), ImVec2(c.x + r * 1.9f, c.y + r), col, r * 0.55f);
    dl->AddRectFilled(ImVec2(c.x - r * 1.05f, c.y - r * 0.62f), ImVec2(c.x + r * 1.05f, c.y + r * 0.62f), IM_COL32(13, 15, 20, 255), r * 0.12f);
    dl->AddCircleFilled(ImVec2(c.x - r * 1.45f, c.y - r * 0.32f), r * 0.2f, IM_COL32(13, 15, 20, 255), 20);
    dl->AddCircleFilled(ImVec2(c.x + r * 1.45f, c.y - r * 0.32f), r * 0.2f, IM_COL32(13, 15, 20, 255), 20);
    dl->AddRectFilled(ImVec2(c.x - r * 0.85f, c.y - r * 0.45f), ImVec2(c.x - r * 0.2f, c.y - r * 0.1f), IM_COL32(255, 255, 255, 40), r * 0.08f);
}
static void button_glyph(ImDrawList *dl, ImVec2 c, float r, const char *label, ImU32 bg) {
    dl->AddCircleFilled(c, r, bg, 32);
    ImVec2 ts = text_size(F_SEMI, 18, label); text_at(dl, F_SEMI, 18, ImVec2(c.x - ts.x / 2, c.y - ts.y / 2), IM_COL32(13, 15, 20, 255), label);
}
static void pill(ImDrawList *dl, ImVec2 p, const char *s, ImU32 fg, ImU32 bg) {
    ImVec2 ts = text_size(F_SEMI, 18, s); ImVec2 q(p.x + ts.x + px(24), p.y + ts.y + px(10));
    dl->AddRectFilled(p, q, bg, px(100)); text_at(dl, F_SEMI, 18, ImVec2(p.x + px(12), p.y + px(5)), fg, s);
}
static ImU32 alpha(ImU32 c, float a) { return (c & 0x00FFFFFF) | ((ImU32)(a * 255) << 24); }

// A big button: accent (primary) or plain. Returns true when pressed (click, tap, A on the controller)
static bool big_button(const char *label, float w, bool primary = false, bool enabled = true) {
    ImGui::PushFont(F_SEMI, px(26));
    ImGui::BeginDisabled(!enabled);
    if (primary) { ImGui::PushStyleColor(ImGuiCol_Button, v4(C_ACCENT)); ImGui::PushStyleColor(ImGuiCol_ButtonHovered, v4(C_ACCENT_SOFT)); ImGui::PushStyleColor(ImGuiCol_ButtonActive, v4(C_ACCENT_SOFT)); ImGui::PushStyleColor(ImGuiCol_Text, v4(IM_COL32(20, 16, 8, 255))); }
    bool r = ImGui::Button(label, ImVec2(w, px(68)));
    if (primary) ImGui::PopStyleColor(4);
    ImGui::EndDisabled(); ImGui::PopFont();
    return r && enabled;
}

// ---------- state ----------
enum class Screen { Setup, Library, Game, GameSettings, Patches, Settings, Browser, Job, Log };
static std::vector<Screen> g_stack;
static Screen cur() { return g_stack.empty() ? Screen::Library : g_stack.back(); }
static void go(Screen s) { g_stack.push_back(s); }
static void back() { if (g_stack.size() > 1) g_stack.pop_back(); }
static std::string g_sel_tid;
static std::shared_ptr<Job> g_job;
static std::function<void()> g_after_job;   // run when the job on screen ends well (Steam closed: add the games)
static std::string g_message, g_message_title; static bool g_message_open = false;
static std::string g_log_path, g_log_text;
static pid_t g_play_pid = -1; static std::string g_play_log; static double g_play_start = 0;
static SDL_Window *W;
static bool g_focus_first = true;
static std::string g_confirm_label; static std::function<void()> g_confirm;
static void message(const std::string &title, const std::string &text) { g_message_title = title; g_message = text; g_message_open = true; g_confirm = nullptr; }
static void confirm(const std::string &title, const std::string &text, const std::string &yes, std::function<void()> on_yes) { message(title, text); g_confirm_label = yes; g_confirm = std::move(on_yes); }

struct Browser { std::string title, cwd; bool dirs = false; std::vector<std::string> exts; std::function<void(const std::string &)> pick; } B;
static void browse(const std::string &title, const std::string &start, bool dirs, std::vector<std::string> exts, std::function<void(const std::string &)> pick) {
    B.title = title; B.dirs = dirs; B.exts = std::move(exts); B.pick = std::move(pick);
    B.cwd = is_dir(start) ? start : is_file(start) ? dirname_of(start) : home();
    go(Screen::Browser); g_focus_first = true;
}

// ---------- frame pieces ----------
static void topbar(const char *subtitle) {
    ImDrawList *dl = ImGui::GetWindowDrawList(); ImVec2 o = ImGui::GetWindowPos(); float w = ImGui::GetWindowWidth();
    draw_mark(dl, ImVec2(o.x + px(84), o.y + px(62)), px(17), C_ACCENT);
    text_at(dl, F_DISP, 40, ImVec2(o.x + px(130), o.y + px(36)), C_TEXT, "Wii U Native");
    if (subtitle && *subtitle) { ImVec2 t = text_size(F_DISP, 40, "Wii U Native"); text_at(dl, F_REG, 26, ImVec2(o.x + px(146) + t.x, o.y + px(46)), C_DIM, subtitle); }
    char ver[64]; snprintf(ver, sizeof ver, "Linux · %s", P.version.c_str()); ImVec2 vs = text_size(F_REG, 20, ver);
    text_at(dl, F_REG, 20, ImVec2(o.x + w - px(56) - vs.x, o.y + px(50)), C_FAINT, ver);
    ImGui::SetCursorPosY(px(124)); ImGui::Dummy(ImVec2(0, 0)); ImGui::SetCursorPosY(px(124));
}
static void hints(std::initializer_list<std::pair<const char *, const char *>> items) {
    ImDrawList *dl = ImGui::GetForegroundDrawList(); ImVec2 ds = ImGui::GetIO().DisplaySize;
    float y = ds.y - px(48), x = ds.x - px(48);
    std::vector<std::pair<const char *, const char *>> v(items); std::reverse(v.begin(), v.end());
    dl->AddRectFilled(ImVec2(0, ds.y - px(88)), ds, alpha(C_BG, 0.92f));
    for (auto &it : v) {
        ImVec2 ts = text_size(F_REG, 22, it.second); x -= ts.x; text_at(dl, F_REG, 22, ImVec2(x, y - ts.y / 2), C_DIM, it.second);
        x -= px(30); ImU32 bg = !strcmp(it.first, "A") ? C_OK : !strcmp(it.first, "B") ? C_ERR : !strcmp(it.first, "X") ? IM_COL32(110, 160, 255, 255) : C_ACCENT;
        button_glyph(dl, ImVec2(x, y), px(18), it.first, bg); x -= px(40);
    }
}
static bool pad_pressed(ImGuiKey k) { return ImGui::IsKeyPressed(k, false); }
static bool back_pressed() { return pad_pressed(ImGuiKey_GamepadFaceRight) || pad_pressed(ImGuiKey_Escape) || (ImGui::IsMouseClicked(3)); }
static void focus_here() { if (g_focus_first) { ImGui::SetItemDefaultFocus(); ImGui::SetKeyboardFocusHere(-1); g_focus_first = false; } }
static void para(const std::string &t, float w, ImU32 col = C_DIM, float size = 21) {
    ImGui::PushFont(F_REG, px(size)); ImGui::PushStyleColor(ImGuiCol_Text, v4(col)); ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
    ImGui::TextWrapped("%s", t.c_str()); ImGui::PopTextWrapPos(); ImGui::PopStyleColor(); ImGui::PopFont();
}
static std::string region_name(int r) {
    switch (r) { case 1: return "Japan"; case 2: return "USA"; case 4: return "Europe"; case 7: return "all regions"; default: return ""; }
}
static void draw_cover(ImDrawList *dl, const Game &g, ImVec2 a, ImVec2 b, float rounding) {
    SDL_Texture *t = texture(g.icon_path);
    if (t) dl->AddImageRounded((ImTextureID)(intptr_t)t, a, b, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, rounding);
    else {
        dl->AddRectFilledMultiColor(a, b, IM_COL32(44, 50, 64, 255), IM_COL32(34, 38, 50, 255), IM_COL32(26, 29, 38, 255), IM_COL32(34, 38, 50, 255));
        std::string ini; for (auto &w : split(g.name, ' ')) if (!w.empty() && isalnum((unsigned char)w[0]) && ini.size() < 2) ini += (char)toupper((unsigned char)w[0]);
        float sz = (b.y - a.y) * 0.32f / S; ImVec2 ts = text_size(F_DISP, sz, ini.c_str());
        text_at(dl, F_DISP, sz, ImVec2((a.x + b.x - ts.x) / 2, (a.y + b.y - ts.y) / 2), IM_COL32(120, 130, 150, 255), ini.c_str());
    }
}

// ---------- Setup ----------
static void setup_card_begin(int n, const char *title, const char *text, bool done, const std::string &status, float w, float h) {
    ImGui::BeginChild(title, ImVec2(w, h), 0, ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    ImDrawList *dl = ImGui::GetWindowDrawList(); ImVec2 p = ImGui::GetWindowPos();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), C_PANEL, px(20));
    if (done) dl->AddRect(p, ImVec2(p.x + w, p.y + h), alpha(C_OK, 0.5f), px(20), 0, px(2));
    ImVec2 c(p.x + px(52), p.y + px(56));
    dl->AddCircleFilled(c, px(26), done ? C_OK : C_ACCENT, 40);
    if (done) { dl->AddLine(ImVec2(c.x - px(11), c.y + px(1)), ImVec2(c.x - px(3), c.y + px(9)), IM_COL32(13, 15, 20, 255), px(4)); dl->AddLine(ImVec2(c.x - px(3), c.y + px(9)), ImVec2(c.x + px(12), c.y - px(8)), IM_COL32(13, 15, 20, 255), px(4)); }
    else { char t[4]; snprintf(t, sizeof t, "%d", n); ImVec2 ts = text_size(F_SEMI, 26, t); text_at(dl, F_SEMI, 26, ImVec2(c.x - ts.x / 2, c.y - ts.y / 2), IM_COL32(13, 15, 20, 255), t); }
    text_at(dl, F_SEMI, 30, ImVec2(p.x + px(96), p.y + px(36)), C_TEXT, title);
    text_at(dl, F_REG, 21, ImVec2(p.x + px(28), p.y + px(110)), C_DIM, text, w - px(56));
    if (!status.empty()) {
        dl->PushClipRect(ImVec2(p.x + px(28), p.y), ImVec2(p.x + w - px(28), p.y + h), true);
        text_at(dl, F_SEMI, 20, ImVec2(p.x + px(28), p.y + h - px(196)), done ? C_OK : C_WARN, status.c_str());
        dl->PopClipRect();
    }
    ImGui::SetCursorPosY(h - px(162)); ImGui::Indent(px(24));
}
static void setup_card_end() { ImGui::Unindent(px(24)); ImGui::EndChild(); }
static void pick_keys() {
    browse("Choose your keys.txt", C.get("keys_src").empty() ? home() : C.get("keys_src"), false, {".txt"}, [](const std::string &p) {
        std::string msg; if (keys_install(p, msg)) { C.set("keys_src", p); message("Keys added", msg + " Disc images (.wud / .wux) of those games can start now."); LIB.rescan(); }
        else message("No keys added", msg); });
}
static void setup_clocks() {
    std::string inst = clocks_installer_path();
    std::string out; int rc = run_capture({"pkexec", "env", "WN_USER=" + std::string(getenv("USER") ? getenv("USER") : ""), "sh", inst}, {}, out);
    if (clocks_helper_installed()) message("Max clocks are set up", "Games now run with the CPU and GPU at their highest clocks, and the clocks go back to normal when a game ends. You can turn it off per game in Game settings.");
    else message("Max clocks are not set up", (rc == 127 ? std::string("No password prompt is available here (Game Mode has none).") : trim(out)) + "\n\nIn Desktop Mode, open Konsole and run once:\nsudo sh " + inst);
}
static void screen_setup() {
    topbar("Setup");
    ImVec2 ds = ImGui::GetIO().DisplaySize; float m = px(72), gap = px(28), w = ds.x - 2 * m, cw = (w - 2 * gap) / 3, ch = std::min(px(450), ds.y - px(470));
    ImGui::SetCursorPos(ImVec2(m, px(132)));
    ImGui::PushFont(F_DISP, px(50)); ImGui::TextUnformatted("Welcome"); ImGui::PopFont();
    ImGui::SetCursorPosX(m); para("Wii U Native plays the Wii U games you own on this handheld: their PowerPC code is translated to ARM64 and their graphics to Vulkan, with the TV picture on the top screen and the GamePad on the bottom screen, touch included. Set up these things once.", w, C_DIM, 25);
    float y = ImGui::GetCursorPosY() + px(26), bw = cw - px(48);

    std::string gd = C.get("games_dir"); bool g = is_dir(gd);
    ImGui::SetCursorPos(ImVec2(m, y));
    setup_card_begin(1, "Your games", "The folder with your Wii U games: .wua, .wud / .wux, .wuhb or game folders (code, content, meta), with their updates and DLC. Sub-folders count too.", g, g ? gd : "Not set", cw, ch);
    ImGui::Dummy(ImVec2(bw, px(68)));
    if (big_button(g ? "Choose another folder" : "Choose games folder", bw, !g)) browse("Choose your games folder", gd.empty() ? home() : gd, true, {}, [](const std::string &p) { C.set("games_dir", p); });
    if (!g) focus_here();
    setup_card_end();

    bool k = keys_ok();
    ImGui::SetCursorPos(ImVec2(m + cw + gap, y));
    setup_card_begin(2, "Disc keys", "Only for disc images (.wud / .wux): a keys.txt with each disc's key, from your own console. Not needed for .wua or game folders.", k, k ? "keys.txt is set" : "Optional", cw, ch);
    ImGui::Dummy(ImVec2(bw, px(68)));
    if (big_button(k ? "Add more keys" : "Choose keys.txt", bw)) pick_keys();
    setup_card_end();

    bool c = clocks_helper_installed();
    ImGui::SetCursorPos(ImVec2(m + 2 * (cw + gap), y));
    setup_card_begin(3, "Max clocks", "Optional, recommended: the CPU and GPU stay at their highest clocks while a game runs. Asks for your password once.", c, c ? "Set up" : "Not set up", cw, ch);
    ImGui::Dummy(ImVec2(bw, px(68)));
    if (big_button(c ? "Set up again" : "Set up max clocks", bw)) setup_clocks();
    setup_card_end();

    ImGui::SetCursorPos(ImVec2((ds.x - px(560)) / 2, y + ch + px(34)));
    if (big_button("Go to my games", px(560), true, g)) { C.set("setup_done", "1"); g_stack.clear(); go(Screen::Library); LIB.rescan(); g_focus_first = true; }
    if (g) focus_here();
    hints({{"A", "Select"}});
}

// ---------- updates ----------
static std::atomic<int> g_upd_state{0};   // 0 not checked, 1 checking, 2 a newer one, 3 up to date, 4 could not check
static UpdateInfo g_upd; static std::string g_upd_why; static std::mutex g_upd_mu; static bool g_upd_offered = false;
static void update_check_async() {
    if (g_upd_state == 1) return;
    g_upd_state = 1;
    std::thread([] {
        UpdateInfo u; std::string why; bool ok = update_check(u, why);
        std::lock_guard<std::mutex> l(g_upd_mu);
        if (!ok) { g_upd_why = why; g_upd_state = 4; return; }
        g_upd = u; g_upd_state = version_newer(u.version, P.version) ? 2 : 3;
    }).detach();
}
static void restart_self() {
    const char *ai = getenv("APPIMAGE"); if (!ai) return;
    fflush(nullptr); execl(ai, ai, (char *)nullptr);
    message("Restart Wii U Native", std::string("The update is installed. Close Wii U Native and open it again (") + strerror(errno) + ").");
}
static void update_start() {
    UpdateInfo u; { std::lock_guard<std::mutex> l(g_upd_mu); u = g_upd; }
    std::string why; if (!update_possible(why)) { message("Cannot update here", "Wii U Native can only update itself when it runs from its AppImage file: " + why + ".\n\nDownload it from github.com/" + update_repo() + "/releases instead."); return; }
    g_job = update_job(u);
    std::string ver = u.version;
    g_after_job = [ver] { confirm("Updated to " + ver, "Wii U Native " + ver + " is installed. Restart now to use it? Your games, saves, settings and Steam shortcuts stay as they are.", "Restart now", [] { restart_self(); }); };
    go(Screen::Job); g_focus_first = true;
}
static void update_offer() {
    UpdateInfo u; { std::lock_guard<std::mutex> l(g_upd_mu); u = g_upd; }
    std::string notes = u.notes.size() > 700 ? u.notes.substr(0, 700) + "…" : u.notes;
    confirm("Update available: " + u.version, "You have " + P.version + ". " + (notes.empty() ? std::string("") : "What's new:\n" + notes + "\n\n") + "The update downloads the new AppImage and puts it in place of this one.",
            "Update now", [] { update_start(); });
}

// ---------- play ----------
static void start_play(const Game &g) {
    std::string err;
    pid_t pid = play_start(g, g_play_log, err);
    if (pid < 0) { message("The game could not start", err); return; }
    g_play_pid = pid; g_play_start = ImGui::GetTime();
    C.set(g.tid + ".last_played", std::to_string(time(nullptr)));
    SDL_HideWindow(W);   // the game takes the screen; the launcher comes back when it ends
}
static void add_to_steam(const std::vector<Game> &games) {
    auto run = [games] {
        std::string msg, all; int ok = 0;
        for (auto &g : games) { if (steam_add(g, msg)) ok++; else { message("Not added to Steam", msg); return; } all = msg; }
        if (games.size() == 1) message("Added to Steam", all);
        else message("Added to Steam", std::to_string(ok) + " games were added with their artwork. They show up the next time Steam starts: in Game Mode they are under Library → Non-Steam.");
    };
    if (games.empty()) { message("No games", "There are no games to add yet."); return; }
    if (steam_users().empty()) { message("Steam is not set up", "No Steam account was found on this handheld. Open Steam once and sign in, then try again."); return; }
    if (!steam_running()) { run(); return; }
    if (steam_game_mode()) { std::string m; steam_add(games[0], m); message("Switch to Desktop Mode first", m); return; }
    confirm("Close Steam first?", "Steam is open, and it rewrites its list of shortcuts when it closes, which would undo this. Wii U Native can close Steam now, add the "
            + std::string(games.size() == 1 ? "game" : "games") + ", and you start Steam again afterwards (or switch back to Game Mode).", "Close Steam and add", [run] {
        g_job = start_job("Adding to Steam", P.logs + "/steam-" + now_stamp() + ".log", {[](Job &j) {
            j.set_phase("Closing Steam");
            std::string out; run_capture({"steam", "-shutdown"}, {}, out);
            if (steam_running()) run_capture({"flatpak", "run", "com.valvesoftware.Steam", "-shutdown"}, {}, out);
            for (int i = 0; i < 300 && steam_running(); i++) { if (j.cancelled) return 1; usleep(100000); }
            if (steam_running()) { j.add_line("[RED] Steam did not close within 30 seconds. Close it yourself (Steam menu → Exit) and try again."); return 1; }
            j.add_line("Steam is closed"); return 0; }});
        g_after_job = run; go(Screen::Job); g_focus_first = true; });
}

// ---------- Library ----------
static void screen_library() {
    if (g_upd_state == 2 && !g_upd_offered && !g_message_open && !(g_job && g_job->running)) { g_upd_offered = true; update_offer(); }
    auto games = LIB.snapshot();
    char sub[96]; snprintf(sub, sizeof sub, "%d game%s", (int)games.size(), games.size() == 1 ? "" : "s"); topbar(sub);
    ImDrawList *dl = ImGui::GetWindowDrawList(); ImVec2 ds = ImGui::GetIO().DisplaySize; ImVec2 o = ImGui::GetWindowPos();
    if (LIB.scanning) text_at(dl, F_REG, 22, ImVec2(o.x + px(56), o.y + px(96)), C_ACCENT_SOFT, "Looking through your games…");
    else if (!LIB.scan_error.empty()) text_at(dl, F_REG, 22, ImVec2(o.x + px(56), o.y + px(96)), C_WARN, LIB.scan_error.c_str());
    if (games.empty()) {
        const char *t = LIB.scanning ? "Looking for games…" : "No games found yet";
        std::string s = "Put your .wua, .wud / .wux, .wuhb files or game folders in\n" + C.get("games_dir") + "\nand rescan.";
        draw_mark(dl, ImVec2(ds.x / 2, ds.y / 2 - px(120)), px(40), IM_COL32(40, 90, 120, 255));
        ImVec2 ts = text_size(F_SEMI, 34, t); text_at(dl, F_SEMI, 34, ImVec2((ds.x - ts.x) / 2, ds.y / 2 - px(30)), C_TEXT, t);
        int i = 0; for (auto &l : split(s, '\n')) { ts = text_size(F_REG, 22, l.c_str()); text_at(dl, F_REG, 22, ImVec2((ds.x - ts.x) / 2, ds.y / 2 + px(24) + i++ * px(32)), C_DIM, l.c_str()); }
        ImGui::SetCursorPos(ImVec2((ds.x - px(640)) / 2, ds.y / 2 + px(140)));
        ImGui::BeginGroup();
        if (big_button("Rescan", px(310), true)) LIB.rescan();
        focus_here();
        ImGui::SameLine(); if (big_button("Change folder", px(310))) browse("Choose your games folder", C.get("games_dir"), true, {}, [](const std::string &p) { C.set("games_dir", p); LIB.rescan(); });
        ImGui::EndGroup();
    } else {
        float cw = px(264), ch = px(350), gap = px(30), avail = ImGui::GetContentRegionAvail().x - px(96);
        int cols = std::max(1, (int)((avail + gap) / (cw + gap)));
        float total = cols * cw + (cols - 1) * gap, x0 = (ImGui::GetWindowWidth() - total) / 2;
        ImGui::SetCursorPos(ImVec2(0, px(150)));
        ImGui::BeginChild("grid", ImVec2(ImGui::GetWindowWidth(), ds.y - px(150) - px(92)), 0, ImGuiWindowFlags_NoBackground);
        int col = 0; float y = px(8);
        for (size_t i = 0; i < games.size(); i++) {
            const Game &g = games[i];
            ImGui::SetCursorPos(ImVec2(x0 + col * (cw + gap), y));
            ImGui::PushID(g.tid.c_str());
            bool pressed = ImGui::InvisibleButton("card", ImVec2(cw, ch));
            if (i == 0) focus_here();
            bool hov = ImGui::IsItemHovered() || ImGui::IsItemFocused();
            ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax(); ImDrawList *gdl = ImGui::GetWindowDrawList();
            float lift = hov ? px(6) : 0; a.y -= lift; b.y -= lift;
            if (hov) gdl->AddRect(ImVec2(a.x - px(5), a.y - px(5)), ImVec2(b.x + px(5), b.y + px(5)), C_ACCENT, px(22), 0, px(4));
            gdl->AddRectFilled(a, b, hov ? C_CARD_HI : C_CARD, px(18));
            draw_cover(gdl, g, ImVec2(a.x + px(12), a.y + px(12)), ImVec2(b.x - px(12), a.y + px(12) + (cw - px(24))), px(12));
            float ty = a.y + cw + px(4);
            gdl->PushClipRect(ImVec2(a.x + px(14), ty), ImVec2(b.x - px(14), b.y - px(8)), true);
            text_at(gdl, F_SEMI, 22, ImVec2(a.x + px(16), ty), C_TEXT, g.name.c_str(), b.x - a.x - px(32));
            gdl->PopClipRect();
            if (pressed) { g_sel_tid = g.tid; go(Screen::Game); g_focus_first = true; }
            ImGui::PopID();
            if (++col == cols) { col = 0; y += ch + gap; }
        }
        ImGui::SetCursorPos(ImVec2(0, y + (col ? ch + gap : 0) + px(40))); ImGui::Dummy(ImVec2(1, 1));
        ImGui::EndChild();
    }
    if (pad_pressed(ImGuiKey_GamepadFaceUp) || pad_pressed(ImGuiKey_F2)) { go(Screen::Settings); g_focus_first = true; }
    if (pad_pressed(ImGuiKey_GamepadFaceLeft) || pad_pressed(ImGuiKey_F5)) LIB.rescan();
    hints({{"A", "Open"}, {"X", "Rescan"}, {"Y", "Settings"}});
}

// ---------- Game page ----------
static void info_row(const char *k, const std::string &v, ImU32 col = C_TEXT) {
    ImGui::PushFont(F_REG, px(22)); ImGui::PushStyleColor(ImGuiCol_Text, v4(C_DIM)); ImGui::TextUnformatted(k); ImGui::PopStyleColor();
    ImGui::SameLine(px(260)); ImGui::PushStyleColor(ImGuiCol_Text, v4(col)); ImGui::TextWrapped("%s", v.c_str()); ImGui::PopStyleColor(); ImGui::PopFont();
}
static void screen_game() {
    Game g; if (!find_game(g_sel_tid, g)) { back(); return; }
    topbar("");
    ImVec2 ds = ImGui::GetIO().DisplaySize; float m = px(56), cover = std::min(px(420), ds.y - px(330));
    ImDrawList *dl = ImGui::GetWindowDrawList(); ImVec2 o = ImGui::GetWindowPos();
    dl->AddRectFilledMultiColor(ImVec2(o.x, o.y + px(110)), ImVec2(o.x + ds.x, o.y + ds.y), alpha(C_ACCENT, 0.08f), alpha(C_ACCENT, 0.02f), alpha(C_ACCENT, 0.0f), alpha(C_ACCENT, 0.0f));
    draw_cover(dl, g, ImVec2(o.x + m, o.y + px(140)), ImVec2(o.x + m + cover, o.y + px(140) + cover), px(22));
    float x = m + cover + px(56), w = ds.x - x - m;
    ImGui::SetCursorPos(ImVec2(x, px(132)));
    ImGui::BeginChild("info", ImVec2(w, ds.y - px(132) - px(100)), 0, ImGuiWindowFlags_NoBackground);
    ImGui::PushFont(F_DISP, px(44)); ImGui::PushTextWrapPos(w); ImGui::TextUnformatted(g.name.c_str()); ImGui::PopTextWrapPos(); ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, px(8)));
    info_row("Title ID", g.tid);
    info_row("Version", (g.version ? "v" + std::to_string(g.version) + " (with its update)" : std::string("v0 (no update found)")) + (g.dlc ? ", DLC v" + std::to_string(g.dlc) : std::string("")));
    if (!region_name(g.region).empty()) info_row("Region", region_name(g.region));
    info_row("File", g.path);
    { std::string cc = code_cache_info(g);
      info_row("Code cache", cc.empty() ? "made the first time you play (the next start then translates the game's code ahead of time)" : cc + " ready for the next start", cc.empty() ? C_DIM : C_OK); }
    info_row("Bottom screen", C.game(g.tid, "bottom_screen", "1") == "1" ? "the GamePad, with touch" : "off (Game settings)", C.game(g.tid, "bottom_screen", "1") == "1" ? C_OK : C_DIM);
    ImGui::Dummy(ImVec2(0, px(18)));
    float bw = std::min(w, px(560));
    if (big_button("Play", bw, true)) start_play(g);
    focus_here();
    if (big_button(steam_has(g) ? "Update Steam shortcut" : "Add to Steam", bw)) add_to_steam({g});
    if (big_button("Game settings", bw)) { go(Screen::GameSettings); g_focus_first = true; }
    ImGui::Dummy(ImVec2(0, px(6)));
    para("While playing: press Select + Start for the menu (screens, volume, audio buffer, graphics, restart, quit); hold Select + Start to quit. Select + R swaps the TV and GamePad pictures.", bw, C_DIM, 20);
    ImGui::EndChild();
    if (back_pressed()) back();
    hints({{"A", "Select"}, {"B", "Back"}});
}

// ---------- Job progress (updates, closing Steam) ----------
static void screen_job() {
    if (!g_job) { back(); return; }
    topbar(g_job->title.c_str());
    ImVec2 ds = ImGui::GetIO().DisplaySize; float m = px(56), w = ds.x - 2 * m;
    ImDrawList *dl = ImGui::GetWindowDrawList(); ImVec2 o = ImGui::GetWindowPos();
    bool done = g_job->done, ok = done && g_job->rc == 0;
    if (done && g_after_job) { auto f = g_after_job; g_after_job = nullptr; if (ok) { g_job.reset(); back(); f(); return; } }
    std::string ph = done ? (ok ? "Done" : (g_job->cancelled ? "Stopped" : "It did not work")) : g_job->get_phase();
    text_at(dl, F_DISP, 40, ImVec2(o.x + m, o.y + px(136)), done ? (ok ? C_OK : C_ERR) : C_TEXT, ph.c_str());
    float by = o.y + px(206), p = g_job->progress;
    dl->AddRectFilled(ImVec2(o.x + m, by), ImVec2(o.x + m + w, by + px(12)), C_CARD, px(6));
    if (done) dl->AddRectFilled(ImVec2(o.x + m, by), ImVec2(o.x + m + w, by + px(12)), ok ? C_OK : C_ERR, px(6));
    else if (p >= 0) dl->AddRectFilled(ImVec2(o.x + m, by), ImVec2(o.x + m + w * std::min(1.f, p), by + px(12)), C_ACCENT, px(6));
    else { float t = std::fmod((float)ImGui::GetTime() * 0.5f, 1.3f) - 0.3f; dl->AddRectFilled(ImVec2(o.x + m + w * std::max(0.f, t), by), ImVec2(o.x + m + w * std::min(1.f, t + 0.3f), by + px(12)), C_ACCENT, px(6)); }
    ImGui::SetCursorPos(ImVec2(m, px(246)));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(C_PANEL));
    ImGui::BeginChild("log", ImVec2(w, ds.y - px(246) - px(200)), 0, 0);
    ImGui::PushFont(F_REG, px(19));
    { std::lock_guard<std::mutex> lk(g_job->mu);
      for (auto &l : g_job->lines) { bool red = l.find("[RED]") != std::string::npos; ImGui::PushStyleColor(ImGuiCol_Text, v4(red ? C_ERR : C_DIM)); ImGui::TextWrapped("%s", l.c_str()); ImGui::PopStyleColor(); } }
    if (!done) ImGui::SetScrollHereY(1.0f);
    ImGui::PopFont(); ImGui::EndChild(); ImGui::PopStyleColor();
    ImGui::SetCursorPos(ImVec2(m, ds.y - px(178)));
    if (!done) { if (big_button("Stop", px(300))) g_job->cancel(); focus_here(); }
    else { if (big_button("Done", px(300), true)) { g_job.reset(); back(); g_focus_first = true; return; } focus_here(); }
    if (back_pressed() && done) { g_job.reset(); back(); }
    hints({{"A", "Select"}, {"B", done ? "Close" : "Back"}});
}

// ---------- Log viewer ----------
static void screen_log() {
    topbar(basename_of(g_log_path).c_str());
    ImVec2 ds = ImGui::GetIO().DisplaySize; float m = px(56);
    ImGui::SetCursorPos(ImVec2(m, px(130)));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(C_PANEL));
    ImGui::BeginChild("logv", ImVec2(ds.x - 2 * m, ds.y - px(130) - px(110)), 0, 0);
    ImGui::PushFont(F_REG, px(18));
    ImGui::TextUnformatted(g_log_text.c_str(), g_log_text.c_str() + g_log_text.size());
    if (g_focus_first) { ImGui::SetScrollHereY(1.0f); g_focus_first = false; }
    float sy = ImGui::GetScrollY(), step = px(60);
    if (ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown) || ImGui::IsKeyDown(ImGuiKey_DownArrow) || ImGui::IsKeyDown(ImGuiKey_GamepadLStickDown)) ImGui::SetScrollY(sy + step * 0.5f);
    if (ImGui::IsKeyDown(ImGuiKey_GamepadDpadUp) || ImGui::IsKeyDown(ImGuiKey_UpArrow) || ImGui::IsKeyDown(ImGuiKey_GamepadLStickUp)) ImGui::SetScrollY(sy - step * 0.5f);
    ImGui::PopFont(); ImGui::EndChild(); ImGui::PopStyleColor();
    if (back_pressed()) back();
    hints({{"B", "Back"}});
}
// ---------- Browser ----------
static void screen_browser() {
    topbar(B.title.c_str());
    ImVec2 ds = ImGui::GetIO().DisplaySize; float m = px(56), w = ds.x - 2 * m;
    ImGui::SetCursorPos(ImVec2(m, px(124)));
    ImGui::PushFont(F_SEMI, px(24)); ImGui::PushStyleColor(ImGuiCol_Text, v4(C_ACCENT_SOFT)); ImGui::TextUnformatted(B.cwd.c_str()); ImGui::PopStyleColor(); ImGui::PopFont();
    // places
    std::vector<std::pair<std::string, std::string>> places = {{"Home", home()}};
    const char *user = getenv("USER");
    for (std::string base : {std::string("/run/media/") + (user ? user : ""), std::string("/run/media"), std::string("/media/") + (user ? user : ""), std::string("/mnt")}) {
        DIR *d = opendir(base.c_str()); if (!d) continue;
        while (auto *e = readdir(d)) { if (e->d_name[0] == '.') continue; std::string p = base + "/" + e->d_name; if (is_dir(p) && base != "/run/media") places.push_back({e->d_name, p}); }
        closedir(d);
    }
    for (auto &n : {"Downloads", "Emulation", "Games", "ROMs"}) if (is_dir(home() + "/" + n)) places.push_back({n, home() + "/" + n});
    ImGui::SetCursorPosX(m);
    for (size_t i = 0; i < places.size() && i < 8; i++) { if (i) ImGui::SameLine(); ImGui::PushFont(F_REG, px(22)); if (ImGui::Button(places[i].first.c_str())) B.cwd = places[i].second; ImGui::PopFont(); }
    // entries
    std::vector<std::pair<std::string, bool>> ents;
    if (DIR *d = opendir(B.cwd.c_str())) {
        while (auto *e = readdir(d)) {
            std::string n = e->d_name; if (n == "." || n == ".." || n[0] == '.') continue;
            std::string p = B.cwd + "/" + n; bool dir = is_dir(p);
            if (!dir) { if (B.dirs) continue; bool okx = B.exts.empty(); for (auto &x : B.exts) if (x != "/" && lower(n).size() >= x.size() && lower(n).compare(n.size() - x.size(), x.size(), x) == 0) okx = true; if (!okx) continue; }
            ents.push_back({n, dir});
        }
        closedir(d);
    }
    std::sort(ents.begin(), ents.end(), [](auto &a, auto &b) { if (a.second != b.second) return a.second; return lower(a.first) < lower(b.first); });
    float listh = ds.y - ImGui::GetCursorPosY() - px(200);
    ImGui::SetCursorPosX(m);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, v4(C_PANEL));
    ImGui::BeginChild("ents", ImVec2(w, listh), 0, 0);
    ImGui::PushFont(F_REG, px(24));
    bool first = true; float rw = w - px(24);
    auto row = [&](const std::string &name, int kind) -> bool {   // kind: 0 up, 1 folder, 2 file
        ImGui::PushID(name.c_str()); ImVec2 p = ImGui::GetCursorScreenPos(); float h = px(58);
        bool pressed = ImGui::InvisibleButton("r", ImVec2(rw, h));
        bool hov = ImGui::IsItemHovered() || ImGui::IsItemFocused(); ImDrawList *dl = ImGui::GetWindowDrawList();
        if (hov) { dl->AddRectFilled(p, ImVec2(p.x + rw, p.y + h), C_CARD_HI, px(10)); dl->AddRect(p, ImVec2(p.x + rw, p.y + h), C_ACCENT, px(10), 0, px(2)); }
        float ix = p.x + px(22), iy = p.y + h / 2;
        if (kind == 1) { dl->AddRectFilled(ImVec2(ix, iy - px(10)), ImVec2(ix + px(30), iy + px(12)), C_ACCENT, px(3)); dl->AddRectFilled(ImVec2(ix, iy - px(14)), ImVec2(ix + px(13), iy - px(8)), C_ACCENT, px(2)); }
        else if (kind == 2) { dl->AddRectFilled(ImVec2(ix + px(4), iy - px(14)), ImVec2(ix + px(26), iy + px(14)), C_DIM, px(3)); dl->AddRectFilled(ImVec2(ix + px(8), iy - px(6)), ImVec2(ix + px(22), iy - px(4)), C_PANEL); dl->AddRectFilled(ImVec2(ix + px(8), iy + px(1)), ImVec2(ix + px(22), iy + px(3)), C_PANEL); }
        else { dl->AddTriangleFilled(ImVec2(ix + px(15), iy - px(12)), ImVec2(ix + px(3), iy + px(6)), ImVec2(ix + px(27), iy + px(6)), C_DIM); }
        ImVec2 ts = text_size(F_REG, 24, name.c_str());
        text_at(dl, kind == 2 ? F_SEMI : F_REG, 24, ImVec2(p.x + px(72), iy - ts.y / 2), kind == 2 ? C_ACCENT_SOFT : C_TEXT, name.c_str());
        ImGui::PopID(); return pressed;
    };
    if (B.cwd != "/") { if (row("Up one folder", 0)) { B.cwd = dirname_of(B.cwd); g_focus_first = true; } if (first) focus_here(); first = false; }
    for (auto &e : ents) {
        if (row(e.first, e.second ? 1 : 2)) {
            std::string p = B.cwd + "/" + e.first;
            if (e.second) { B.cwd = p; g_focus_first = true; }
            else { auto pick = B.pick; back(); g_focus_first = true; pick(p); ImGui::PopFont(); ImGui::EndChild(); ImGui::PopStyleColor(); return; }
        }
        if (first) focus_here();
        first = false;
    }
    if (ents.empty()) { ImGui::PushStyleColor(ImGuiCol_Text, v4(C_FAINT)); ImGui::TextUnformatted(B.dirs ? "No folders here." : "No matching files here."); ImGui::PopStyleColor(); }
    ImGui::PopFont(); ImGui::EndChild(); ImGui::PopStyleColor();
    ImGui::SetCursorPos(ImVec2(m, ds.y - px(170)));
    bool want_dir = B.dirs || std::find(B.exts.begin(), B.exts.end(), "/") != B.exts.end();
    if (want_dir) { if (big_button("Use this folder", px(380), true)) { auto pick = B.pick; std::string p = B.cwd; back(); g_focus_first = true; pick(p); return; } ImGui::SameLine(); }
    if (big_button("Cancel", px(260))) { back(); g_focus_first = true; return; }
    if (back_pressed()) { if (B.cwd != "/" && !pad_pressed(ImGuiKey_Escape)) { B.cwd = dirname_of(B.cwd); g_focus_first = true; } else back(); }
    if (pad_pressed(ImGuiKey_GamepadFaceUp) && want_dir) { auto pick = B.pick; std::string p = B.cwd; back(); pick(p); return; }
    hints(want_dir ? std::initializer_list<std::pair<const char *, const char *>>{{"A", "Open"}, {"Y", "Use this folder"}, {"B", "Up"}}
                   : std::initializer_list<std::pair<const char *, const char *>>{{"A", "Open / choose"}, {"B", "Up"}});
}

// ---------- Settings rows ----------
static bool toggle_row(const char *label, const char *desc, bool v, float w) {
    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos(); float h = px(desc ? 96 : 70);
    bool pressed = ImGui::InvisibleButton("row", ImVec2(w, h));
    bool hov = ImGui::IsItemHovered() || ImGui::IsItemFocused(); ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), hov ? C_CARD_HI : C_CARD, px(14));
    if (hov) dl->AddRect(p, ImVec2(p.x + w, p.y + h), C_ACCENT, px(14), 0, px(3));
    text_at(dl, F_SEMI, 25, ImVec2(p.x + px(24), p.y + px(desc ? 14 : 20)), C_TEXT, label);
    if (desc) text_at(dl, F_REG, 20, ImVec2(p.x + px(24), p.y + px(54)), C_DIM, desc);
    float sw = px(72), sh = px(38), sx = p.x + w - sw - px(24), sy = p.y + (h - sh) / 2;
    dl->AddRectFilled(ImVec2(sx, sy), ImVec2(sx + sw, sy + sh), v ? C_ACCENT : IM_COL32(60, 66, 80, 255), sh / 2);
    dl->AddCircleFilled(ImVec2(v ? sx + sw - sh / 2 : sx + sh / 2, sy + sh / 2), sh / 2 - px(4), IM_COL32(245, 245, 245, 255), 24);
    ImGui::PopID();
    return pressed;
}
static bool choice_row(const char *label, const char *desc, const std::vector<std::pair<std::string, std::string>> &opts, std::string &value, float w) {
    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos(); float h = px(desc ? 96 : 70);
    bool pressed = ImGui::InvisibleButton("row", ImVec2(w, h));
    bool hov = ImGui::IsItemHovered() || ImGui::IsItemFocused(); ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), hov ? C_CARD_HI : C_CARD, px(14));
    if (hov) dl->AddRect(p, ImVec2(p.x + w, p.y + h), C_ACCENT, px(14), 0, px(3));
    text_at(dl, F_SEMI, 25, ImVec2(p.x + px(24), p.y + px(desc ? 14 : 20)), C_TEXT, label);
    if (desc) text_at(dl, F_REG, 20, ImVec2(p.x + px(24), p.y + px(54)), C_DIM, desc);
    size_t idx = 0; for (size_t i = 0; i < opts.size(); i++) if (opts[i].first == value) idx = i;
    std::string shown = "<  " + opts[idx].second + "  >";
    ImVec2 ts = text_size(F_SEMI, 24, shown.c_str()); text_at(dl, F_SEMI, 24, ImVec2(p.x + w - ts.x - px(28), p.y + (h - ts.y) / 2), C_ACCENT_SOFT, shown.c_str());
    bool changed = false;
    if (pressed || (ImGui::IsItemFocused() && (pad_pressed(ImGuiKey_GamepadDpadRight) || pad_pressed(ImGuiKey_RightArrow)))) { idx = (idx + 1) % opts.size(); changed = true; }
    if (ImGui::IsItemFocused() && (pad_pressed(ImGuiKey_GamepadDpadLeft) || pad_pressed(ImGuiKey_LeftArrow))) { idx = (idx + opts.size() - 1) % opts.size(); changed = true; }
    if (changed) value = opts[idx].first;
    ImGui::PopID();
    return changed;
}
static void link_row(const char *label, const std::string &value, float w, std::function<void()> on) {
    ImGui::PushID(label);
    ImVec2 p = ImGui::GetCursorScreenPos(); float h = px(96);
    bool pressed = ImGui::InvisibleButton("row", ImVec2(w, h));
    bool hov = ImGui::IsItemHovered() || ImGui::IsItemFocused(); ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), hov ? C_CARD_HI : C_CARD, px(14));
    if (hov) dl->AddRect(p, ImVec2(p.x + w, p.y + h), C_ACCENT, px(14), 0, px(3));
    text_at(dl, F_SEMI, 25, ImVec2(p.x + px(24), p.y + px(14)), C_TEXT, label);
    dl->PushClipRect(p, ImVec2(p.x + w - px(60), p.y + h), true);
    text_at(dl, F_REG, 20, ImVec2(p.x + px(24), p.y + px(54)), value.empty() ? C_FAINT : C_DIM, value.empty() ? "not set" : value.c_str());
    dl->PopClipRect();
    text_at(dl, F_SEMI, 30, ImVec2(p.x + w - px(48), p.y + px(28)), C_DIM, ">");
    ImGui::PopID();
    if (pressed) on();
}
static void section(const char *t) { ImGui::Dummy(ImVec2(0, px(10))); ImGui::PushFont(F_SEMI, px(22)); ImGui::PushStyleColor(ImGuiCol_Text, v4(C_ACCENT_SOFT)); ImGui::TextUnformatted(t); ImGui::PopStyleColor(); ImGui::PopFont(); }

static void open_log(const std::string &path) { g_log_path = path; g_log_text = read_file(path, 4 << 20); if (g_log_text.empty()) g_log_text = "(empty)"; go(Screen::Log); g_focus_first = true; }
static std::string newest_log(const std::string &prefix) {
    std::string best; DIR *d = opendir(P.logs.c_str()); if (!d) return best;
    while (auto *e = readdir(d)) { std::string n = e->d_name; if (n.rfind(prefix, 0) == 0 && n.size() > 4 && n.substr(n.size() - 4) == ".log" && n.find("bottom") == std::string::npos && n > best) best = n; }
    closedir(d); return best.empty() ? "" : P.logs + "/" + best;
}

// ---------- Patches: the game's graphic packs (fixes, FPS++, enhancements) with their options ----------
struct PackCat { std::string name, def; std::vector<std::string> presets; };
struct Pack { std::string path, name, desc; bool def = false; std::vector<PackCat> cats; };
static std::vector<Pack> g_packs;
static std::string g_packs_err;
static std::vector<std::string> split_tabs(const std::string &l) {
    std::vector<std::string> f; size_t a = 0;
    for (;;) { size_t b = l.find('\t', a); f.push_back(l.substr(a, b == std::string::npos ? std::string::npos : b - a)); if (b == std::string::npos) break; a = b + 1; }
    return f;
}
static void load_packs(const Game &g) {
    g_packs.clear(); g_packs_err.clear();
    std::string file = P.cache + "/packs-" + g.tid + ".txt", out;
    unlink(file.c_str());
    int rc = run_capture({P.bin + "/wiiu-run", "--packs", g.tid, file}, {}, out);
    if (rc != 0) { g_packs_err = "The graphic packs could not be read (wiiu-run ended with " + std::to_string(rc) + ")."; return; }
    std::string text = read_file(file, 8 << 20); size_t a = 0;
    while (a < text.size()) {
        size_t b = text.find('\n', a); if (b == std::string::npos) b = text.size();
        auto f = split_tabs(text.substr(a, b - a)); a = b + 1;
        if (f[0] == "P" && f.size() >= 5) { Pack p; p.path = f[1]; p.name = f[2]; p.def = f[3] == "1"; p.desc = f[4]; g_packs.push_back(p); }
        else if (f[0] == "C" && f.size() >= 3 && !g_packs.empty()) g_packs.back().cats.push_back({f[1], f[2], {}});
        else if (f[0] == "O" && f.size() >= 2 && !g_packs.empty() && !g_packs.back().cats.empty()) g_packs.back().cats.back().presets.push_back(f[1]);
    }
    std::sort(g_packs.begin(), g_packs.end(), [](const Pack &x, const Pack &y) { return lower(x.path) < lower(y.path); });
}
static void screen_patches() {
    Game g; if (!find_game(g_sel_tid, g)) { back(); return; }
    topbar(("Patches - " + g.name).c_str());
    ImVec2 ds = ImGui::GetIO().DisplaySize; float w = std::min(ds.x - px(112), px(1240));
    ImGui::SetCursorPos(ImVec2((ds.x - w) / 2, px(124)));
    ImGui::BeginChild("patches", ImVec2(w + px(20), ds.y - px(124) - px(100)), 0, ImGuiWindowFlags_NoBackground);
    w -= px(4);
    ImGui::PushFont(F_REG, px(21)); ImGui::PushStyleColor(ImGuiCol_Text, v4(C_DIM));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w);
    ImGui::TextUnformatted("The community graphic packs for this game: fixes, frame rate unlocks (FPS++) and enhancements. Changes apply the next time the game starts. The TV resolution option in the game settings picks the Resolution pack's preset when it is not 1280x720.");
    ImGui::PopTextWrapPos(); ImGui::PopStyleColor(); ImGui::PopFont();
    if (!g_packs_err.empty()) { section("Not available"); ImGui::TextUnformatted(g_packs_err.c_str()); }
    else if (g_packs.empty()) { section("None"); ImGui::TextUnformatted("There are no graphic packs or patches for this game."); }
    std::string group; bool first = true;
    for (auto &pk : g_packs) {
        // "Game/Category/Name": sections by category, rows by the rest
        std::string rest = pk.path; size_t s1 = rest.find('/'); if (s1 != std::string::npos) rest = rest.substr(s1 + 1);
        std::string grp = rest, label = rest; size_t s2 = rest.find('/');
        if (s2 != std::string::npos) { grp = rest.substr(0, s2); label = rest.substr(s2 + 1); } else grp = "Other";
        if (grp != group) { section(grp.c_str()); group = grp; }
        ImGui::PushID(pk.path.c_str());
        std::string desc = pk.desc; if (desc.size() > 95) desc = desc.substr(0, 92) + "...";
        if (desc.empty()) desc = pk.def ? "On by default" : " ";
        const std::string key = "pack:" + pk.path;
        bool on = C.game(g.tid, key, pk.def ? "1" : "0") == "1";
        if (toggle_row(label.c_str(), desc.c_str(), on, w)) { on = !on; C.set(g.tid + "." + key, on ? "1" : "0"); }
        if (first) { focus_here(); first = false; }
        if (on)
            for (auto &cat : pk.cats) {
                if (cat.presets.size() < 2) continue;
                std::vector<std::pair<std::string, std::string>> opts;
                for (auto &pr : cat.presets) opts.push_back({pr, pr});
                const std::string pkey = "packpreset:" + pk.path + "|" + cat.name;
                std::string v = C.game(g.tid, pkey, cat.def.empty() ? cat.presets[0] : cat.def);
                std::string lbl = "      " + (cat.name.empty() ? std::string("Option") : cat.name);
                ImGui::PushID(cat.name.c_str());
                if (choice_row(lbl.c_str(), nullptr, opts, v, w)) C.set(g.tid + "." + pkey, v);
                ImGui::PopID();
            }
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, px(30)));
    ImGui::EndChild();
    if (back_pressed()) back();
    hints({{"A", "Change"}, {"B", "Back"}});
}

// ---------- Game settings ----------
static void screen_game_settings() {
    Game g; if (!find_game(g_sel_tid, g)) { back(); return; }
    topbar(g.name.c_str());
    ImVec2 ds = ImGui::GetIO().DisplaySize; float w = std::min(ds.x - px(112), px(1240));
    ImGui::SetCursorPos(ImVec2((ds.x - w) / 2, px(124)));
    ImGui::BeginChild("gset", ImVec2(w + px(20), ds.y - px(124) - px(100)), 0, ImGuiWindowFlags_NoBackground);
    w -= px(4);
    auto tog = [&](const char *key, const char *label, const char *desc, const char *def) {
        bool v = C.game(g.tid, key, def) == "1";
        if (toggle_row(label, desc, v, w)) C.set(g.tid + "." + key, v ? "0" : "1");
    };
    section("Screens");
    tog("bottom_screen", "GamePad on the bottom screen", "The GamePad's picture and touch on the second screen. Off: Select + R shows it on the top screen.", "1");
    tog("pad_audio", "GamePad speaker", "Also play the sound games send to the GamePad (some games play it on both: then it echoes).", "0");
    focus_here();
    section("Controls");
    { std::string v = C.game(g.tid, "buttons", "position");
      if (choice_row("A / B / X / Y", "Where the Wii U's A, B, X and Y buttons are on this controller", {{"position", "By position (as on a Wii U)"}, {"labels", "By the letters printed"}}, v, w)) C.set(g.tid + ".buttons", v); }
    tog("bottom_fill", "Fill the bottom screen", "Stretch the GamePad picture over the whole bottom screen (no black bars)", "1");
    tog("gyro", "Gyro", "Tilting the Thor moves the GamePad's motion controls (aiming, steering). Also in the in-game menu.", "1");
    section("Graphics");
    { std::string v = graphics_mode(g.tid);
      if (choice_row("Graphics", "Accurate turns off GPU shortcuts that can make textures flicker (a little slower). Also in the in-game menu.", {{"fast", "Fast"}, {"accurate", "Accurate"}}, v, w)) C.set(g.tid + ".graphics", v); }
    { std::string v = C.game(g.tid, "tv_res", "720");
      if (choice_row("TV resolution", "A smaller picture runs faster when the GPU is the slow part (uses the game's resolution pack)", {{"720", "1280x720"}, {"540", "960x540"}, {"360", "640x360"}}, v, w)) C.set(g.tid + ".tv_res", v); }
    { std::string v = C.game(g.tid, "gpu_mode", "auto");
      if (choice_row("GPU mode", "Tiled or Direct rendering on the Thor's GPU: try the other one if a game is slow or flickers", {{"auto", "Auto"}, {"tiled", "Tiled"}, {"direct", "Direct"}}, v, w)) C.set(g.tid + ".gpu_mode", v); }
    link_row("Patches & graphic packs", "Turn the game's fixes, FPS++ and enhancements on or off", w, [g] { load_packs(g); go(Screen::Patches); g_focus_first = true; });
    section("Sound");
    { std::string v = C.game(g.tid, "audio_stretch", "1");
      if (choice_row("Slow-down sound", "When the game runs below full speed, stretch its sound smoothly instead of crackling", {{"1", "Smooth"}, {"0", "Off"}}, v, w)) C.set(g.tid + ".audio_stretch", v); }
    section("Speed");
    tog("max_clocks", "Max clocks", clocks_helper_installed() ? "CPU and GPU at their highest clocks while this game runs" : "Set up max clocks in Settings first", "1");
    tog("code_cache", "Code cache", "Translate ahead of time the code this game used in earlier sessions", "1");
    link_row("Clear the code cache", code_cache_info(g), w, [g] { confirm("Clear the code cache?", "The next start of " + g.name + " translates its code as it goes again, and makes a new code cache.", "Clear", [g] { code_cache_clear(g); }); });
    link_row("Clear the shader cache", "Shaders are compiled again the next time (stutters until then); for a game whose graphics look broken", w, [g] {
        confirm("Clear the shader cache?", "The game's shaders and pipelines are made again as it plays (expect stutters at first).", "Clear", [g] { bool ok = shader_cache_clear(g); message(ok ? "Shader cache cleared" : "No shader cache", ok ? "It is made again the next time you play." : "There was none for this game."); }); });
    section("Logs");
    link_row("The last session's log", newest_log(g.tid), w, [g] { std::string l = newest_log(g.tid); if (l.empty()) message("No log yet", "Play the game once first."); else open_log(l); });
    link_row("The bottom screen's log", is_file(P.logs + "/" + g.tid + "-bottom.log") ? P.logs + "/" + g.tid + "-bottom.log" : "", w, [g] { open_log(P.logs + "/" + g.tid + "-bottom.log"); });
    ImGui::Dummy(ImVec2(0, px(30)));
    ImGui::EndChild();
    if (back_pressed()) back();
    hints({{"A", "Change"}, {"B", "Back"}});
}

// ---------- Settings ----------
static void screen_settings() {
    topbar("Settings");
    ImVec2 ds = ImGui::GetIO().DisplaySize; float w = std::min(ds.x - px(112), px(1240));
    ImGui::SetCursorPos(ImVec2((ds.x - w) / 2, px(124)));
    ImGui::BeginChild("set", ImVec2(w + px(20), ds.y - px(124) - px(100)), 0, ImGuiWindowFlags_NoBackground);
    w -= px(4);
    section("Your files");
    link_row("Games folder", C.get("games_dir"), w, [] { browse("Choose your games folder", C.get("games_dir").empty() ? home() : C.get("games_dir"), true, {}, [](const std::string &p) { C.set("games_dir", p); LIB.rescan(); }); });
    focus_here();
    link_row("Updates & DLC folder", C.get("updates_dir"), w, [] { browse("Choose a folder of updates and DLC", C.get("updates_dir").empty() ? C.get("games_dir") : C.get("updates_dir"), true, {}, [](const std::string &p) { C.set("updates_dir", p); LIB.rescan(); }); });
    link_row("Disc keys (keys.txt)", keys_ok() ? keys_path() : "", w, [] { pick_keys(); });
    link_row("Saves and Wii U files", P.data + "/mlc01", w, [] { message("Saves and Wii U files", "Saves, installed updates and DLC, and the Wii U's system files live in\n" + P.data + "/mlc01\n\nTo use saves from Cemu, copy Cemu's mlc01/usr/save folder there. Shader caches and the code cache are in\n" + P.cache); });
    section("Bottom screen");
    { std::string v = C.get("bottom_dim", "180");
      if (choice_row("Dim when not touched", "AMOLED care: the GamePad screen dims; a touch wakes it", {{"0", "Never"}, {"60", "After 1 minute"}, {"180", "After 3 minutes"}, {"300", "After 5 minutes"}, {"600", "After 10 minutes"}}, v, w)) C.set("bottom_dim", v); }
    { std::string v = C.get("bottom_video", "x11");
      if (choice_row("Bottom screen window", "In Game Mode: X11 claims the screen above ArmadaLive; Wayland is the other way", {{"x11", "X11 (default)"}, {"wayland", "Wayland"}}, v, w)) C.set("bottom_video", v); }
    if (toggle_row("Bottom screen on by default", "Games show the GamePad on the bottom screen (each game can turn it off)", C.on("bottom_screen", true), w)) C.set("bottom_screen", C.on("bottom_screen", true) ? "0" : "1");
    section("Controls");
    { std::string v = C.get("buttons", "position");
      if (choice_row("A / B / X / Y", "The default for every game", {{"position", "By position (as on a Wii U)"}, {"labels", "By the letters printed"}}, v, w)) C.set("buttons", v); }
    section("Speed");
    link_row(clocks_helper_installed() ? "Max clocks: set up" : "Set up max clocks", clocks_helper_installed() ? "CPU and GPU at their highest while a game runs" : "asks for your password once", w, [] { setup_clocks(); });
    if (toggle_row("Max clocks by default", "Each game can turn it off in its Game settings", C.on("max_clocks", true), w)) C.set("max_clocks", C.on("max_clocks", true) ? "0" : "1");
    section("Steam");
    link_row("Add all games to Steam", std::to_string(LIB.snapshot().size()) + " games, each started straight from Steam's Game Mode", w, [] { add_to_steam(LIB.snapshot()); });
    section("Updates");
    if (toggle_row("Check for updates when Wii U Native starts", nullptr, C.on("update_check", true), w)) C.set("update_check", C.on("update_check", true) ? "0" : "1");
    { std::string st = g_upd_state == 1 ? "checking…" : g_upd_state == 2 ? "version " + g_upd.version + " is available" : g_upd_state == 3 ? "you have the newest (" + P.version + ")" : g_upd_state == 4 ? g_upd_why : "you have " + P.version;
      link_row(g_upd_state == 2 ? "Update now" : "Check for updates", st, w, [] { if (g_upd_state == 2) update_offer(); else update_check_async(); }); }
    section("About");
    link_row(("Wii U Native for Linux " + P.version).c_str(), "Fractal (dfdx047/Fractal) " + P.fractal + ", the Wii U emulator core from Cemu (MPL-2.0), built for Linux arm64. github.com/" + update_repo(), w, [] {});
    if (toggle_row("Launcher in a window", "Instead of full screen (the next start)", C.on("launcher_windowed", false), w)) C.set("launcher_windowed", C.on("launcher_windowed", false) ? "0" : "1");
    if (toggle_row("Games in a window", "Instead of full screen (Desktop Mode)", C.on("game_windowed", false), w)) C.set("game_windowed", C.on("game_windowed", false) ? "0" : "1");
    ImGui::Dummy(ImVec2(0, px(30)));
    ImGui::EndChild();
    if (back_pressed()) back();
    hints({{"A", "Change"}, {"B", "Back"}});
}

// ---------- the message box ----------
static void draw_message() {
    if (!g_message_open) return;
    ImGui::OpenPopup("msg");
    ImVec2 ds = ImGui::GetIO().DisplaySize; float w = std::min(ds.x - px(160), px(1100));
    ImGui::SetNextWindowSize(ImVec2(w, 0)); ImGui::SetNextWindowPos(ImVec2(ds.x / 2, ds.y / 2), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("msg", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        ImGui::PushFont(F_DISP, px(36)); ImGui::TextWrapped("%s", g_message_title.c_str()); ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, px(6)));
        ImGui::PushFont(F_REG, px(23)); ImGui::PushStyleColor(ImGuiCol_Text, v4(C_DIM));
        ImGui::BeginChild("msgtext", ImVec2(0, std::min(px(520), text_size(F_REG, 23, g_message.c_str(), w - px(60)).y + px(20))), 0, ImGuiWindowFlags_NoBackground);
        ImGui::TextWrapped("%s", g_message.c_str()); ImGui::EndChild();
        ImGui::PopStyleColor(); ImGui::PopFont();
        ImGui::Dummy(ImVec2(0, px(10)));
        if (g_confirm) {
            if (big_button(g_confirm_label.c_str(), px(460), true)) { auto f = g_confirm; g_confirm = nullptr; g_message_open = false; ImGui::CloseCurrentPopup(); f(); }
            ImGui::SameLine();
            if (big_button("Cancel", px(220)) || back_pressed()) { g_confirm = nullptr; g_message_open = false; ImGui::CloseCurrentPopup(); }
        } else if (big_button("OK", px(220), true) || back_pressed()) { g_message_open = false; ImGui::CloseCurrentPopup(); }
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere(-1);
        ImGui::EndPopup();
    }
}


// ---------- --launch <title id>: straight into a game, no launcher window (what Steam shortcuts run) ----------
static volatile pid_t g_direct_pid = -1;
static void direct_forward(int sig) { if (g_direct_pid > 0) kill(-g_direct_pid, sig == SIGINT ? SIGTERM : sig); }
static int launch_direct(const std::string &tid) {
    auto box = [](const std::string &title, const std::string &text) { fprintf(stderr, "%s: %s\n", title.c_str(), text.c_str()); SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), text.c_str(), nullptr); };
    LIB.load_cached();
    Game g;
    if (!find_game(tid, g)) { g.tid = lower(tid); g.name = tid; }   // wiiu-run finds it by title ID in the games folders
    std::string log, err;
    struct sigaction sa = {}; sa.sa_handler = direct_forward; sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, nullptr); sigaction(SIGINT, &sa, nullptr); sigaction(SIGHUP, &sa, nullptr);
    int rc = 0;
    do {   // the in-game menu's Restart game ends with kExitRestart: start it again with the new settings
        C.load();
        pid_t pid = play_start(g, log, err);
        if (pid < 0) { box("The game could not start", err); return 1; }
        g_direct_pid = pid;
        while (!play_poll(pid, rc)) usleep(100000);
    } while (rc == kExitRestart);
    std::string why = play_error(rc);
    if (!why.empty()) {
        std::string tail = read_file(log, 8 << 20); auto lines = split(tail, '\n'); std::string last;
        for (size_t i = lines.size() > 12 ? lines.size() - 12 : 0; i < lines.size(); i++) last += lines[i] + "\n";
        box("Wii U Native", why + "\n\nThe end of its log:\n" + last + "\nFull log: " + log);
    }
    return rc;
}

// ---------- main ----------
int main(int argc, char **argv) {
    P.init(); C.load();
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--launch")) return launch_direct(argv[i + 1]);
    for (int i = 1; i + 1 < argc; i++) if (!strcmp(argv[i], "--add-to-steam")) {
        LIB.load_cached(); Game g; if (!find_game(argv[i + 1], g)) { printf("not in the library: %s\n", argv[i + 1]); return 1; }
        std::string msg; bool ok = steam_add(g, msg); printf("%s\n", msg.c_str()); return ok ? 0 : 1;
    }
    for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--check-update")) {
        UpdateInfo u; std::string why;
        if (!update_check(u, why)) { printf("could not check: %s\n", why.c_str()); return 1; }
        printf("newest: %s (you have %s)%s\n%s\n", u.version.c_str(), P.version.c_str(), version_newer(u.version, P.version) ? ": an update" : "", u.url.c_str());
        return 0;
    }
    bool windowed = C.on("launcher_windowed", false);
    for (int i = 1; i < argc; i++) { if (!strcmp(argv[i], "--windowed")) windowed = true; if (!strcmp(argv[i], "--fullscreen")) windowed = false; }
    SDL_SetHint(SDL_HINT_APP_NAME, "Wii U Native");
    SDL_SetHint(SDL_HINT_APP_ID, "io.github.wiiu_native.thor");
    SDL_SetHint(SDL_HINT_VIDEO_WAYLAND_SCALE_TO_DISPLAY, "1");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) { fprintf(stderr, "SDL: %s\n", SDL_GetError()); return 1; }
    int nd = 0; SDL_DisplayID *dsp = SDL_GetDisplays(&nd); SDL_Rect db = {0, 0, 1920, 1080}; if (dsp && nd) SDL_GetDisplayBounds(dsp[0], &db); SDL_free(dsp);
    W = SDL_CreateWindow("Wii U Native", windowed ? 1600 : db.w, windowed ? 900 : db.h, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (windowed ? 0 : SDL_WINDOW_FULLSCREEN));
    if (!W) { fprintf(stderr, "window: %s\n", SDL_GetError()); return 1; }
    R = SDL_CreateRenderer(W, nullptr);
    if (!R) { fprintf(stderr, "renderer: %s\n", SDL_GetError()); return 1; }
    SDL_SetRenderVSync(R, 1);
    if (std::string icon = P.share + "/wiiu-native.png"; is_file(icon)) { int w, h, n; unsigned char *p = stbi_load(icon.c_str(), &w, &h, &n, 4); if (p) { SDL_Surface *s = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_ABGR8888, p, w * 4); SDL_SetWindowIcon(W, s); SDL_DestroySurface(s); stbi_image_free(p); } }
    IMGUI_CHECKVERSION(); ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO(); io.IniFilename = nullptr; io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    io.ConfigNavCursorVisibleAuto = true;
    std::string fd = P.share + "/fonts/";
    F_REG = io.Fonts->AddFontFromFileTTF((fd + "Inter-Regular.ttf").c_str(), 26.f);
    F_SEMI = io.Fonts->AddFontFromFileTTF((fd + "Inter-SemiBold.ttf").c_str(), 26.f);
    F_DISP = io.Fonts->AddFontFromFileTTF((fd + "InterDisplay-Bold.ttf").c_str(), 40.f);
    if (!F_REG) F_REG = io.Fonts->AddFontDefault(); if (!F_SEMI) F_SEMI = F_REG; if (!F_DISP) F_DISP = F_SEMI;
    ImGui_ImplSDL3_InitForSDLRenderer(W, R); ImGui_ImplSDLRenderer3_Init(R);
    ImGui_ImplSDL3_SetGamepadMode(ImGui_ImplSDL3_GamepadMode_AutoAll, nullptr, 0);
    LIB.load_cached();
    if (!is_dir(C.get("games_dir"))) go(Screen::Setup);
    else { go(Screen::Library); LIB.rescan(); }
    if (C.on("update_check", true) && !getenv("WN_DEMO_SCREEN")) update_check_async();
    if (!is_file(P.bin + "/wiiu-run")) message("Wii U Native is incomplete", "wiiu-run is missing from " + P.bin + ". Download the AppImage again.");
    const char *shot = getenv("WN_SHOT"); int shot_frames = getenv("WN_SHOT_FRAMES") ? atoi(getenv("WN_SHOT_FRAMES")) : 30, frame = 0;
    if (const char *sc = getenv("WN_DEMO_SCREEN")) {   // screenshots on the build machine
        std::lock_guard<std::mutex> l(LIB.mu); LIB.games.clear();
        const char *names[] = {"Mario Kart 8", "The Legend of Zelda: Breath of the Wild", "Super Mario 3D World", "Splatoon", "Xenoblade Chronicles X", "Pikmin 3", "Bayonetta 2", "Kirby and the Rainbow Curse"};
        for (int i = 0; i < 8; i++) { Game g; g.tid = "00050000101c9" + std::to_string(400 + i); g.name = names[i]; g.path = "/games/" + std::string(names[i]) + ".wua"; g.version = 64 * i; LIB.games.push_back(g); }
        g_stack.clear(); go(Screen::Library);
        if (!strcmp(sc, "game")) { g_sel_tid = LIB.games[1].tid; go(Screen::Game); }
        if (!strcmp(sc, "settings")) go(Screen::Settings);
        if (!strcmp(sc, "gsettings")) { g_sel_tid = LIB.games[0].tid; go(Screen::GameSettings); }
        if (!strcmp(sc, "patches")) { g_sel_tid = LIB.games[0].tid; go(Screen::GameSettings); Game g = LIB.games[0]; load_packs(g); go(Screen::Patches); }
        if (!strcmp(sc, "setup")) { g_stack.clear(); go(Screen::Setup); }
    }
    bool quit = false; int last_h = 0;
    while (!quit) {
        SDL_Event e;
        if (g_play_pid > 0) {   // the game has the screen: wait for it quietly
            int rc;
            if (play_poll(g_play_pid, rc)) {
                double secs = ImGui::GetTime() - g_play_start; g_play_pid = -1;
                C.load();   // the in-game menu may have changed the game's settings
                if (rc == kExitRestart) { Game g; if (find_game(g_sel_tid, g)) { start_play(g); continue; } }
                SDL_ShowWindow(W); SDL_RaiseWindow(W); g_focus_first = true;
                std::string why = play_error(rc);
                if (!why.empty()) {
                    std::string tail = read_file(g_play_log, 8 << 20); auto lines = split(tail, '\n'); std::string last;
                    for (size_t i = lines.size() > 14 ? lines.size() - 14 : 0; i < lines.size(); i++) last += lines[i] + "\n";
                    message(secs < 15 ? "The game did not start" : "The game stopped", why + "\n\nThe end of its log:\n\n" + last + "\nFull log: " + g_play_log);
                }
                LIB.rescan();   // its code cache, a new update installed in the game, …
            }
            while (SDL_PollEvent(&e)) if (e.type == SDL_EVENT_QUIT) quit = true;
            if (g_play_pid > 0) { SDL_Delay(100); continue; }
        }
        while (SDL_PollEvent(&e)) {
            ImGui_ImplSDL3_ProcessEvent(&e);
            if (e.type == SDL_EVENT_QUIT) quit = true;
            if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(W)) quit = true;
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_F11) SDL_SetWindowFullscreen(W, !(SDL_GetWindowFlags(W) & SDL_WINDOW_FULLSCREEN));
        }
        if (SDL_GetWindowFlags(W) & SDL_WINDOW_MINIMIZED) { SDL_Delay(50); continue; }
        int ww, wh; SDL_GetRenderOutputSize(R, &ww, &wh);
        if (wh != last_h && wh > 0) { last_h = wh; S = std::max(0.6f, wh / 1080.f); apply_style(); }
        ImGui_ImplSDLRenderer3_NewFrame(); ImGui_ImplSDL3_NewFrame(); ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0, 0)); ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("main", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);
        ImGui::PushFont(F_REG, px(26));
        static Screen last = Screen::Setup; if (cur() != last) { last = cur(); g_focus_first = true; }
        switch (cur()) {
        case Screen::Setup: screen_setup(); break;
        case Screen::Library: screen_library(); break;
        case Screen::Game: screen_game(); break;
        case Screen::GameSettings: screen_game_settings(); break;
        case Screen::Patches: screen_patches(); break;
        case Screen::Settings: screen_settings(); break;
        case Screen::Browser: screen_browser(); break;
        case Screen::Job: screen_job(); break;
        case Screen::Log: screen_log(); break;
        }
        draw_message();
        ImGui::PopFont();
        ImGui::End();
        ImGui::Render();
        SDL_SetRenderScale(R, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
        SDL_SetRenderDrawColor(R, 13, 15, 20, 255); SDL_RenderClear(R);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), R);
        if (shot && ++frame == shot_frames) { SDL_Surface *sf = SDL_RenderReadPixels(R, nullptr); if (sf) { SDL_SaveBMP(sf, shot); SDL_DestroySurface(sf); } quit = true; }
        SDL_RenderPresent(R);
    }
    if (g_job && g_job->running) g_job->cancel();
    ImGui_ImplSDLRenderer3_Shutdown(); ImGui_ImplSDL3_Shutdown(); ImGui::DestroyContext();
    SDL_DestroyRenderer(R); SDL_DestroyWindow(W); SDL_Quit();
    return 0;
}
