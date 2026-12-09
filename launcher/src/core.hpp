// Wii U Native for Linux — the launcher's model: where things live, the settings, the game library, playing, updates, Steam.
#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <sys/types.h>

namespace wn {

struct Paths {
    std::string appdir;   // $APPDIR, or the folder above usr/
    std::string share;    // <usr>/share/wiiu-native: fonts, gameProfiles, resources, graphicPacks, VERSION
    std::string bin;      // <usr>/bin: wiiu-run, wiiu-bottom, wiiu-native
    std::string data;     // ~/.local/share/wiiu-native (the emulator's user data: mlc01, keys.txt, graphicPacks)
    std::string config;   // ~/.config/wiiu-native
    std::string cache;    // ~/.cache/wiiu-native (shader caches, the code cache, icons)
    std::string logs;     // <data>/logs
    std::string version;  // this release
    std::string fractal;  // the Fractal commit this release is built from
    void init();
};
extern Paths P;

// ~/.config/wiiu-native/launcher.ini, key=value; per-game keys are "<title id>.<key>"
struct Config {
    std::map<std::string, std::string> kv;
    void load(); void save() const;
    std::string get(const std::string &k, const std::string &def = "") const;
    bool on(const std::string &k, bool def) const;
    void set(const std::string &k, const std::string &v);
    std::string game(const std::string &tid, const std::string &k, const std::string &def) const;
};
extern Config C;

std::string home();
bool is_file(const std::string &p);
bool is_dir(const std::string &p);
bool mkdirs(const std::string &p);
std::string read_file(const std::string &p, size_t max = 1 << 20);
bool write_file(const std::string &p, const std::string &s);
std::string basename_of(const std::string &p);
std::string dirname_of(const std::string &p);
std::string lower(std::string s);
std::string trim(const std::string &s);
std::vector<std::string> split(const std::string &s, char c);
std::string human_size(uint64_t bytes);
std::string now_stamp();
uint64_t file_size(const std::string &p);

pid_t spawn(const std::vector<std::string> &argv, const std::vector<std::string> &env, int out_fd, bool own_group);
int run_capture(const std::vector<std::string> &argv, const std::vector<std::string> &env, std::string &out);

struct Job {
    std::string title;
    std::atomic<bool> running{false}, done{false}, cancelled{false};
    std::atomic<int> rc{0};
    std::atomic<float> progress{-1.f};
    std::atomic<pid_t> pid{-1};
    double started = 0, ended = 0;
    std::string log_path;
    std::mutex mu;
    std::deque<std::string> lines;
    std::string phase;
    void add_line(const std::string &l);
    void set_phase(const std::string &p) { std::lock_guard<std::mutex> g(mu); phase = p; }
    std::string get_phase() { std::lock_guard<std::mutex> g(mu); return phase; }
    void cancel();
};
using Step = std::function<int(Job &)>;
std::shared_ptr<Job> start_job(const std::string &title, const std::string &log_path, std::vector<Step> steps);

// ---------- the library: what wiiu-run --list finds in the games folders ----------
struct Game {
    std::string tid, name, path, icon_path;
    int version = 0, dlc = 0, region = 0;
};
struct Library {
    std::mutex mu;
    std::vector<Game> games;
    std::atomic<bool> scanning{false};
    std::string scan_error;
    void load_cached();   // the last scan's list, at once
    void rescan();        // in the background
    std::vector<Game> snapshot();
};
extern Library LIB;
std::vector<std::string> games_dirs();
bool find_game(const std::string &tid, Game &out);

// ---------- setup ----------
std::string keys_path();   // <data>/keys.txt
bool keys_ok();
bool keys_install(const std::string &src, std::string &msg);
bool clocks_helper_installed();
std::string clocks_installer_path();
void clocks(bool on);

// ---------- play ----------
std::string code_cache_info(const Game &g);   // "1,234 functions", or "" when none yet
bool code_cache_clear(const Game &g);
bool shader_cache_clear(const Game &g);
pid_t play_start(const Game &g, std::string &log_path, std::string &error);
std::string graphics_mode(const std::string &tid);   // "fast" or "accurate"
constexpr int kExitRestart = 75;   // wiiu-run asks to be started again (its menu's Restart game)
bool play_poll(pid_t pid, int &rc);
std::string play_error(int rc);   // what an exit code of wiiu-run means, "" when nothing went wrong

// ---------- updates (the port's GitHub releases) ----------
struct UpdateInfo { std::string version, url, sha_url, notes; uint64_t size = 0; };
bool version_newer(const std::string &a, const std::string &b);
bool update_check(UpdateInfo &out, std::string &why);
bool update_possible(std::string &why);
std::shared_ptr<Job> update_job(const UpdateInfo &u);
std::string update_repo();

// ---------- Steam shortcuts ----------
bool steam_running();
bool steam_game_mode();
std::vector<std::string> steam_users();
bool steam_add(const Game &g, std::string &msg);
bool steam_has(const Game &g);
std::string launch_command_exe();

}  // namespace wn
