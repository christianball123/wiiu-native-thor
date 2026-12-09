// Wii U Native for Linux — the launcher's model (core.hpp). The helpers, processes, jobs and updates come from the
// Peanuts Native for Linux port's launcher (christianball123/peanuts-native-linux).
#include "core.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fcntl.h>
#include <set>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace wn {
Paths P; Config C; Library LIB;

static double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// ---------- helpers ----------
std::string home() { const char *h = getenv("HOME"); return h && *h ? h : "/tmp"; }
bool is_file(const std::string &p) { struct stat st; return !p.empty() && stat(p.c_str(), &st) == 0 && S_ISREG(st.st_mode); }
bool is_dir(const std::string &p) { struct stat st; return !p.empty() && stat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode); }
uint64_t file_size(const std::string &p) { struct stat st; return stat(p.c_str(), &st) == 0 ? (uint64_t)st.st_size : 0; }
bool mkdirs(const std::string &p) {
    if (p.empty() || is_dir(p)) return true;
    std::string parent = dirname_of(p);
    if (parent != p && !mkdirs(parent)) return false;
    return mkdir(p.c_str(), 0755) == 0 || errno == EEXIST;
}
std::string read_file(const std::string &p, size_t max) {
    FILE *f = fopen(p.c_str(), "rb"); if (!f) return "";
    std::string s; char b[65536]; size_t n;
    while (s.size() < max && (n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    fclose(f); return s;
}
bool write_file(const std::string &p, const std::string &s) {
    mkdirs(dirname_of(p));
    std::string tmp = p + ".tmp"; FILE *f = fopen(tmp.c_str(), "wb"); if (!f) return false;
    bool ok = fwrite(s.data(), 1, s.size(), f) == s.size(); ok = fclose(f) == 0 && ok;
    return ok && rename(tmp.c_str(), p.c_str()) == 0;
}
std::string basename_of(const std::string &p) { size_t k = p.find_last_of('/'); return k == std::string::npos ? p : p.substr(k + 1); }
std::string dirname_of(const std::string &p) { size_t k = p.find_last_of('/'); return k == std::string::npos ? "." : k == 0 ? "/" : p.substr(0, k); }
std::string lower(std::string s) { for (auto &c : s) c = (char)tolower((unsigned char)c); return s; }
std::string trim(const std::string &s) { size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n"); return a == std::string::npos ? "" : s.substr(a, b - a + 1); }
std::vector<std::string> split(const std::string &s, char c) { std::vector<std::string> v; size_t a = 0, b; while ((b = s.find(c, a)) != std::string::npos) { v.push_back(s.substr(a, b - a)); a = b + 1; } v.push_back(s.substr(a)); return v; }
std::string human_size(uint64_t b) { char t[32]; if (b >= (1ull << 30)) snprintf(t, sizeof t, "%.1f GB", b / 1073741824.0); else snprintf(t, sizeof t, "%.0f MB", b / 1048576.0); return t; }
std::string now_stamp() { time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm); char b[32]; strftime(b, sizeof b, "%Y%m%d-%H%M%S", &tm); return b; }

// ---------- paths ----------
void Paths::init() {
    char exe[4096]; ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1); exe[n > 0 ? n : 0] = 0;
    const char *ad = getenv("APPDIR");
    std::string usr = ad && *ad ? std::string(ad) + "/usr" : dirname_of(dirname_of(exe));
    appdir = ad && *ad ? ad : dirname_of(usr);
    bin = usr + "/bin"; share = usr + "/share/wiiu-native";
    const char *x = getenv("XDG_DATA_HOME"); data = (x && *x ? std::string(x) : home() + "/.local/share") + "/wiiu-native";
    x = getenv("XDG_CONFIG_HOME"); config = (x && *x ? std::string(x) : home() + "/.config") + "/wiiu-native";
    x = getenv("XDG_CACHE_HOME"); cache = (x && *x ? std::string(x) : home() + "/.cache") + "/wiiu-native";
    logs = data + "/logs";
    version = trim(read_file(share + "/VERSION")); if (version.empty()) version = "dev";
    fractal = trim(read_file(share + "/FRACTAL_COMMIT"));
    mkdirs(data); mkdirs(config); mkdirs(cache); mkdirs(logs);
}

// ---------- settings ----------
void Config::load() {
    kv.clear();
    for (auto &l : split(read_file(P.config + "/launcher.ini"), '\n')) {
        if (l.empty() || l[0] == '#') continue;
        size_t e = l.find('='); if (e == std::string::npos) continue;
        kv[trim(l.substr(0, e))] = l.substr(e + 1);
    }
}
void Config::save() const {
    std::string s = "# Wii U Native launcher settings\n";
    for (auto &p : kv) s += p.first + "=" + p.second + "\n";
    write_file(P.config + "/launcher.ini", s);
}
std::string Config::get(const std::string &k, const std::string &def) const { auto i = kv.find(k); return i == kv.end() ? def : i->second; }
bool Config::on(const std::string &k, bool def) const { auto i = kv.find(k); return i == kv.end() ? def : i->second == "1" || i->second == "true"; }
void Config::set(const std::string &k, const std::string &v) { kv[k] = v; save(); }
std::string Config::game(const std::string &tid, const std::string &k, const std::string &def) const { auto i = kv.find(tid + "." + k); return i != kv.end() ? i->second : get(k, def); }

// ---------- processes ----------
static std::vector<std::string> merged_env(const std::vector<std::string> &extra) {
    std::map<std::string, std::string> m; std::vector<std::string> order;
    for (char **e = environ; *e; e++) { std::string s = *e; size_t k = s.find('='); if (k == std::string::npos) continue; std::string key = s.substr(0, k); if (!m.count(key)) order.push_back(key); m[key] = s; }
    for (auto &s : extra) { size_t k = s.find('='); if (k == std::string::npos) continue; std::string key = s.substr(0, k); if (!m.count(key)) order.push_back(key); m[key] = s; }
    std::vector<std::string> out; for (auto &k : order) out.push_back(m[k]); return out;
}
pid_t spawn(const std::vector<std::string> &argv, const std::vector<std::string> &env, int out_fd, bool own_group) {
    std::vector<std::string> envs = merged_env(env);
    std::vector<char *> a, e; for (auto &s : argv) a.push_back((char *)s.c_str()); a.push_back(nullptr);
    for (auto &s : envs) e.push_back((char *)s.c_str()); e.push_back(nullptr);
    std::string path; for (auto &s : envs) if (s.rfind("PATH=", 0) == 0) path = s.substr(5);
    pid_t pid = fork();
    if (pid == 0) {
        if (own_group) setpgid(0, 0);
        int dn = open("/dev/null", O_RDWR); dup2(dn, 0);
        int o = out_fd >= 0 ? out_fd : dn; dup2(o, 1); dup2(o, 2);
        for (int fd = 3; fd < 1024; fd++) close(fd);
        signal(SIGPIPE, SIG_DFL); signal(SIGCHLD, SIG_DFL);
        if (argv[0].find('/') != std::string::npos) execve(a[0], a.data(), e.data());
        else for (auto &d : split(path, ':')) { std::string p = (d.empty() ? "." : d) + "/" + argv[0]; execve(p.c_str(), a.data(), e.data()); }
        _exit(127);
    }
    return pid;
}
int run_capture(const std::vector<std::string> &argv, const std::vector<std::string> &env, std::string &out) {
    int p[2]; if (pipe2(p, O_CLOEXEC)) return -1;
    pid_t pid = spawn(argv, env, p[1], false); close(p[1]);
    out.clear(); char b[8192]; ssize_t n; while ((n = read(p[0], b, sizeof b)) > 0) out.append(b, (size_t)n); close(p[0]);
    if (pid < 0) return -1;
    int st = 0; while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}
void Job::add_line(const std::string &l0) {
    std::string l = l0; while (!l.empty() && (l.back() == '\r' || l.back() == '\n')) l.pop_back();
    std::lock_guard<std::mutex> g(mu);
    lines.push_back(l); while (lines.size() > 400) lines.pop_front();
    if (!log_path.empty()) if (FILE *f = fopen(log_path.c_str(), "ab")) { fprintf(f, "%s\n", l.c_str()); fclose(f); }
}
void Job::cancel() {
    cancelled = true; pid_t p = pid;
    if (p > 0) { kill(-p, SIGTERM); kill(p, SIGTERM); }
}
std::shared_ptr<Job> start_job(const std::string &title, const std::string &log_path, std::vector<Step> steps) {
    auto j = std::make_shared<Job>(); j->title = title; j->log_path = log_path; j->running = true; j->started = now_s();
    std::thread([j, steps] {
        int rc = 0;
        for (auto &s : steps) { if (j->cancelled) { rc = 130; break; } rc = s(*j); if (rc) break; }
        if (j->cancelled && !rc) rc = 130;
        j->rc = rc; j->ended = now_s(); j->running = false; j->done = true;
    }).detach();
    return j;
}

// ---------- the library ----------
std::vector<std::string> games_dirs() {
    std::vector<std::string> d;
    for (auto k : {"games_dir", "updates_dir"}) { std::string p = C.get(k); if (is_dir(p) && std::find(d.begin(), d.end(), p) == d.end()) d.push_back(p); }
    return d;
}
// the list wiiu-run writes (a small, flat JSON array of objects)
static std::string jstr(const std::string &o, const std::string &key) {
    size_t k = o.find("\"" + key + "\""); if (k == std::string::npos) return "";
    size_t c = o.find(':', k); if (c == std::string::npos) return "";
    size_t i = c + 1; while (i < o.size() && isspace((unsigned char)o[i])) i++;
    std::string out;
    if (i < o.size() && o[i] != '"') { while (i < o.size() && o[i] != ',' && o[i] != '}' && !isspace((unsigned char)o[i])) out += o[i++]; return out; }
    for (i++; i < o.size() && o[i] != '"'; i++) {
        if (o[i] == '\\' && i + 1 < o.size()) {
            char e = o[++i];
            if (e == 'u' && i + 4 < o.size()) { unsigned v = (unsigned)strtoul(o.substr(i + 1, 4).c_str(), nullptr, 16); i += 4; if (v < 0x80) out += (char)v; else if (v < 0x800) { out += (char)(0xC0 | (v >> 6)); out += (char)(0x80 | (v & 63)); } else { out += (char)(0xE0 | (v >> 12)); out += (char)(0x80 | ((v >> 6) & 63)); out += (char)(0x80 | (v & 63)); } }
            else out += e;
        } else out += o[i];
    }
    return out;
}
static std::vector<Game> parse_list(const std::string &json) {
    std::vector<Game> v;
    size_t a = 0;
    while ((a = json.find('{', a)) != std::string::npos) {
        size_t b = json.find('}', a); if (b == std::string::npos) break;
        std::string o = json.substr(a, b - a + 1); a = b + 1;
        Game g; g.tid = lower(jstr(o, "title_id")); g.name = jstr(o, "name"); g.path = jstr(o, "path");
        g.version = atoi(jstr(o, "version").c_str()); g.dlc = atoi(jstr(o, "dlc").c_str()); g.region = atoi(jstr(o, "region").c_str());
        std::string icon = P.cache + "/icons/" + g.tid + ".tga"; if (is_file(icon)) g.icon_path = icon;
        if (!g.tid.empty()) v.push_back(g);
    }
    std::sort(v.begin(), v.end(), [](const Game &x, const Game &y) { return lower(x.name) < lower(y.name); });
    return v;
}
void Library::load_cached() {
    auto v = parse_list(read_file(P.cache + "/games.json", 4 << 20));
    std::lock_guard<std::mutex> g(mu); games = v;
}
void Library::rescan() {
    if (scanning.exchange(true)) return;
    std::thread([this] {
        std::vector<std::string> argv = {P.bin + "/wiiu-run", "--list", P.cache + "/games.json.new", "--icons", P.cache + "/icons"};
        auto dirs = games_dirs();
        for (auto &d : dirs) { argv.push_back("--games-dir"); argv.push_back(d); }
        std::string err;
        if (dirs.empty()) err = "No games folder is set.";
        else {
            std::string out; int rc = run_capture(argv, {}, out);
            write_file(P.logs + "/scan.log", out);
            if (rc != 0) err = "The games folder could not be read (wiiu-run --list ended with " + std::to_string(rc) + "). Log: " + P.logs + "/scan.log";
            else rename((P.cache + "/games.json.new").c_str(), (P.cache + "/games.json").c_str());
        }
        auto v = parse_list(read_file(P.cache + "/games.json", 4 << 20));
        { std::lock_guard<std::mutex> g(mu); if (err.empty() || games.empty()) games = v; scan_error = err; }
        scanning = false;
    }).detach();
}
std::vector<Game> Library::snapshot() { std::lock_guard<std::mutex> g(mu); return games; }
bool find_game(const std::string &tid, Game &out) { for (auto &g : LIB.snapshot()) if (g.tid == lower(tid)) { out = g; return true; } return false; }

// ---------- setup ----------
std::string keys_path() { return P.data + "/keys.txt"; }
bool keys_ok() { return is_file(keys_path()) && file_size(keys_path()) > 0; }
bool keys_install(const std::string &src, std::string &msg) {
    std::string s = read_file(src, 1 << 20);
    int n = 0; for (auto &l : split(s, '\n')) { std::string t = trim(l); if (t.size() >= 32 && isxdigit((unsigned char)t[0])) n++; }
    if (!n) { msg = "That file has no keys in it. keys.txt has one disc key per line (32 hexadecimal digits, then a # and the game's name)."; return false; }
    std::string old = read_file(keys_path(), 1 << 20);
    std::string merged = old;   // the keys you had stay; new ones are added
    for (auto &l : split(s, '\n')) { std::string t = trim(l); if (!t.empty() && old.find(t.substr(0, 32)) == std::string::npos) merged += (merged.empty() || merged.back() == '\n' ? "" : "\n") + t + "\n"; }
    if (!write_file(keys_path(), merged)) { msg = "Could not write " + keys_path(); return false; }
    msg = std::to_string(n) + " key" + (n == 1 ? "" : "s") + " read.";
    return true;
}
static const char *CLOCKS_HELPER = "/etc/wiiu-native/wn-clocks";
bool clocks_helper_installed() { return is_file(CLOCKS_HELPER) && is_file("/etc/sudoers.d/wiiu-native-clocks"); }
std::string clocks_installer_path() {
    std::string dst = P.data + "/install-max-clocks.sh";
    write_file(dst, read_file(P.share + "/install-max-clocks.sh")); chmod(dst.c_str(), 0755); return dst;
}
void clocks(bool on) {
    if (!clocks_helper_installed()) return;
    std::string out; run_capture({"sudo", "-n", CLOCKS_HELPER, on ? "on" : "off"}, {}, out);
}

// ---------- play ----------
static std::string code_cache_file(const Game &g) { return P.cache + "/codecache/" + g.tid + ".bin"; }
std::string code_cache_info(const Game &g) {
    uint64_t s = file_size(code_cache_file(g));
    if (s <= 8) return "";
    char t[64]; uint64_t n = (s - 8) / 8; snprintf(t, sizeof t, "%llu functions", (unsigned long long)n);
    std::string r = t; for (int i = (int)r.find(' ') - 3; i > 0; i -= 3) r.insert((size_t)i, ",");
    return r;
}
bool code_cache_clear(const Game &g) { return unlink(code_cache_file(g).c_str()) == 0; }
bool shader_cache_clear(const Game &g) {
    int n = 0;
    std::function<void(const std::string &)> walk = [&](const std::string &d) {
        DIR *dir = opendir(d.c_str()); if (!dir) return;
        while (auto *e = readdir(dir)) {
            std::string nm = e->d_name; if (nm == "." || nm == "..") continue;
            std::string p = d + "/" + nm;
            if (is_dir(p)) walk(p); else if (lower(nm).rfind(g.tid, 0) == 0 && unlink(p.c_str()) == 0) n++;
        }
        closedir(dir);
    };
    walk(P.cache + "/shaderCache");
    return n > 0;
}
// Graphics: Accurate (Fractal's GPU shortcuts off) for the games they are known to make flicker, Fast for the rest; each game can change it
static bool accurate_by_default(const std::string &tid) {
    static const char *ids[] = {"00050000101b0400", "00050000101b0500", "00050000101b0300"};   // Star Fox Zero
    for (auto id : ids) if (tid == id) return true;
    return false;
}
std::string graphics_mode(const std::string &tid) { return C.game(tid, "graphics", accurate_by_default(tid) ? "accurate" : "fast"); }
pid_t play_start(const Game &g, std::string &log_path, std::string &error) {
    std::vector<std::string> argv = {P.bin + "/wiiu-run"};
    for (auto &d : games_dirs()) { argv.push_back("--games-dir"); argv.push_back(d); }
    if (C.game(g.tid, "bottom_screen", "1") != "1") argv.push_back("--no-bottom");
    if (C.game(g.tid, "pad_audio", "0") == "1") argv.push_back("--pad-audio");
    if (C.game(g.tid, "buttons", "position") == "labels") argv.push_back("--labels-ab");
    if (C.game(g.tid, "code_cache", "1") != "1") argv.push_back("--no-code-cache");
    if (C.on("game_windowed", false)) argv.push_back("--windowed");
    argv.push_back("--graphics"); argv.push_back(graphics_mode(g.tid));
    argv.push_back(g.path.empty() ? g.tid : g.path);
    mkdirs(P.logs);
    log_path = P.logs + "/" + g.tid + "-" + now_stamp() + ".log";
    std::vector<std::string> env = {"WIIU_BOTTOM_LOG=" + P.logs + "/" + g.tid + "-bottom.log", "WIIU_NATIVE_LOG_STDERR=1",
                                    "WNB_BOTTOM_DIM_SECONDS=" + C.get("bottom_dim", "180"), "WNB_BOTTOM_VIDEO=" + C.get("bottom_video", "x11"),
                                    "LD_LIBRARY_PATH=" + dirname_of(P.bin) + "/lib" + (getenv("LD_LIBRARY_PATH") ? std::string(":") + getenv("LD_LIBRARY_PATH") : "")};
    for (auto &l : split(C.get(g.tid + ".env"), ';')) { std::string t = trim(l); if (t.find('=') != std::string::npos) env.push_back(t); }
    int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) { error = "Cannot write the log " + log_path; return -1; }
    std::string head = "Wii U Native " + P.version + " (Fractal " + P.fractal + ") - " + g.name + " [" + g.tid + "] v" + std::to_string(g.version) + "\n+";
    for (auto &a : argv) head += " " + a;
    head += "\n";
    if (write(fd, head.data(), head.size()) < 0) {}
    if (C.game(g.tid, "max_clocks", "1") == "1") clocks(true);
    pid_t pid = spawn(argv, env, fd, true);
    close(fd);
    if (pid < 0) { error = "wiiu-run did not start."; clocks(false); return -1; }
    return pid;
}
bool play_poll(pid_t pid, int &rc) {
    int st = 0; pid_t r = waitpid(pid, &st, WNOHANG);
    if (r == 0) return false;
    rc = r < 0 ? -1 : WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
    clocks(false);
    return true;
}
std::string play_error(int rc) {
    switch (rc) {
    case 0: case 75: case 130: case 143: return "";
    case 2: return "The game's files were not found. Is it still in your games folder? Rescan the library.";
    case 3: return "This disc image (.wud / .wux) needs its disc key. Put a keys.txt with the key in Settings → Keys.";
    case 4: return "This game has no title.tik (its ticket), so it cannot be decrypted. Dump it again with its ticket, or as a .wua.";
    case 5: return "This is not a Wii U game Wii U Native can start.";
    case 6: return "The game window or Vulkan could not be set up.";
    default: return "The game stopped (exit code " + std::to_string(rc) + ").";
    }
}

// ---------- updates ----------
#ifndef WN_UPDATE_REPO
#define WN_UPDATE_REPO "christianball123/wiiu-native-thor"
#endif
std::string update_repo() { const char *r = getenv("WN_UPDATE_REPO"); return r && *r ? r : WN_UPDATE_REPO; }
bool version_newer(const std::string &a, const std::string &b) {
    auto parts = [](const std::string &v) { std::vector<long> o; std::string t = v; if (!t.empty() && (t[0] == 'v' || t[0] == 'V')) t = t.substr(1);
                                            for (auto &x : split(t, '.')) o.push_back(strtol(x.c_str(), nullptr, 10)); return o; };
    auto x = parts(a), y = parts(b); size_t n = std::max(x.size(), y.size()); x.resize(n, 0); y.resize(n, 0);
    for (size_t i = 0; i < n; i++) if (x[i] != y[i]) return x[i] > y[i];
    return false;
}
static std::string json_value(const std::string &j, const std::string &key, size_t &pos) {
    size_t k = j.find("\"" + key + "\"", pos); if (k == std::string::npos) return "";
    size_t c = j.find(':', k); if (c == std::string::npos) return "";
    size_t i = c + 1; while (i < j.size() && isspace((unsigned char)j[i])) i++;
    if (i >= j.size()) return "";
    std::string out;
    if (j[i] != '"') { while (i < j.size() && j[i] != ',' && j[i] != '}' && !isspace((unsigned char)j[i])) out += j[i++]; pos = i; return out; }
    for (i++; i < j.size() && j[i] != '"'; i++) {
        if (j[i] == '\\' && i + 1 < j.size()) { char e = j[++i]; if (e == 'n') out += '\n'; else if (e == 't') out += ' '; else if (e == 'r') continue; else if (e == 'u' && i + 4 < j.size()) { out += '?'; i += 4; } else out += e; }
        else out += j[i];
    }
    pos = i; return out;
}
static const char *APPIMAGE_NAME = "WiiUNative-aarch64.AppImage";
bool update_check(UpdateInfo &out, std::string &why) {
    std::string body;
    int rc = run_capture({"curl", "-fsSL", "--max-time", "12", "-H", "Accept: application/vnd.github+json", "-H", "User-Agent: wiiu-native-thor/" + P.version,
                          "https://api.github.com/repos/" + update_repo() + "/releases/latest"}, {}, body);
    if (rc != 0) { why = rc == 127 || rc == -1 ? "curl is not installed" : "GitHub could not be reached (offline, or no release yet)"; return false; }
    size_t p = 0; out.version = json_value(body, "tag_name", p);
    if (out.version.empty()) { why = "GitHub's answer had no release in it"; return false; }
    if (out.version[0] == 'v' || out.version[0] == 'V') out.version = out.version.substr(1);
    p = 0; out.notes = json_value(body, "body", p);
    size_t a = body.find("\"assets\""); if (a == std::string::npos) { why = "the release has no files"; return false; }
    for (size_t q = a;;) {
        size_t before = q; std::string name = json_value(body, "name", q); if (name.empty() || q <= before) break;
        size_t q2 = q; std::string url = json_value(body, "browser_download_url", q2);
        size_t q3 = q; std::string size = json_value(body, "size", q3);
        if (name == APPIMAGE_NAME) { out.url = url; if (q3 < q2 + 2000) out.size = strtoull(size.c_str(), nullptr, 10); }
        else if (name == std::string(APPIMAGE_NAME) + ".sha256") out.sha_url = url;
        q = std::max(q, q2);
    }
    if (out.url.empty()) { why = "the newest release (" + out.version + ") has no " + APPIMAGE_NAME; return false; }
    return true;
}
bool update_possible(std::string &why) {
    const char *ai = getenv("APPIMAGE");
    if (!ai || !*ai || !is_file(ai)) { why = "this copy is not running from an AppImage file"; return false; }
    if (access(dirname_of(ai).c_str(), W_OK) != 0) { why = "the folder of " + std::string(ai) + " is read-only for you"; return false; }
    return true;
}
std::shared_ptr<Job> update_job(const UpdateInfo &u) {
    return start_job("Updating Wii U Native to " + u.version, P.logs + "/update-" + now_stamp() + ".log", {[u](Job &j) {
        std::string why; if (!update_possible(why)) { j.add_line("[RED] " + why); return 1; }
        std::string ai = getenv("APPIMAGE"), tmp = ai + ".download";
        unlink(tmp.c_str());
        j.set_phase("Downloading " + u.version);
        int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
        pid_t pid = spawn({"curl", "-fsSL", "--retry", "3", "--connect-timeout", "20", "-o", tmp, u.url}, {}, devnull, true);
        if (devnull >= 0) close(devnull);
        if (pid < 0) { j.add_line("[RED] curl could not start"); return 1; }
        int st = 0;
        for (;;) {
            pid_t r = waitpid(pid, &st, WNOHANG);
            if (r == pid) break;
            if (j.cancelled) { kill(-pid, SIGTERM); waitpid(pid, &st, 0); unlink(tmp.c_str()); j.add_line("cancelled"); return 1; }
            struct stat sb; if (u.size && stat(tmp.c_str(), &sb) == 0) j.progress = std::min(0.95f, (float)sb.st_size / (float)u.size * 0.95f);
            usleep(200000);
        }
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) { unlink(tmp.c_str()); j.add_line("[RED] the download failed (curl " + std::to_string(WIFEXITED(st) ? WEXITSTATUS(st) : -1) + ")"); return 1; }
        j.set_phase("Checking the download");
        if (!u.sha_url.empty()) {
            std::string want, got;
            if (run_capture({"curl", "-fsSL", "--max-time", "30", u.sha_url}, {}, want) != 0) { unlink(tmp.c_str()); j.add_line("[RED] the checksum file could not be downloaded"); return 1; }
            run_capture({"sha256sum", tmp}, {}, got);
            want = trim(want).substr(0, 64); got = trim(got).substr(0, 64);
            if (want.size() != 64 || want != got) { unlink(tmp.c_str()); j.add_line("[RED] the download is damaged (SHA-256 " + got + ", expected " + want + "): nothing was changed"); return 1; }
            j.add_line("SHA-256 " + got + ": correct");
        }
        struct stat sb; if (stat(tmp.c_str(), &sb) != 0 || sb.st_size < (1 << 20)) { unlink(tmp.c_str()); j.add_line("[RED] the download is too small to be the AppImage"); return 1; }
        chmod(tmp.c_str(), 0755);
        std::string old = ai + ".old"; unlink(old.c_str());
        if (link(ai.c_str(), old.c_str()) != 0) j.add_line("(could not keep the old version as " + old + ")");
        if (rename(tmp.c_str(), ai.c_str()) != 0) { j.add_line("[RED] could not replace " + ai + ": " + strerror(errno)); return 1; }
        j.add_line("Wii U Native " + u.version + " is in place: " + ai + " (the previous version: " + old + ")");
        j.set_phase("Updated to " + u.version); j.progress = 1.f;
        return 0;
    }});
}

}  // namespace wn
