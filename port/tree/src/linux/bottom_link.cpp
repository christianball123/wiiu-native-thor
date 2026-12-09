// Wii U Native for Linux: the game's side of the bottom-screen link.
// SPDX-License-Identifier: MPL-2.0
#include "bottom_link.h"
#include "wnb_bottom.h"

#include <SDL3/SDL_timer.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
#include <algorithm>

extern char** environ;
namespace fs = std::filesystem;

static std::string exe_dir()
{
	std::error_code ec;
	return fs::read_symlink("/proc/self/exe", ec).parent_path().string();
}

static bool on_path(const char* name, std::string& out)
{
	const char* p = getenv("PATH");
	std::string paths = p ? p : "/usr/bin:/bin";
	size_t s = 0;
	while (s <= paths.size())
	{
		size_t e = paths.find(':', s);
		if (e == std::string::npos)
			e = paths.size();
		std::string cand = paths.substr(s, e - s) + "/" + name;
		if (access(cand.c_str(), X_OK) == 0)
		{
			out = cand;
			return true;
		}
		s = e + 1;
	}
	return false;
}

void BottomLink::Start()
{
	const char* rt = getenv("XDG_RUNTIME_DIR");
	std::string dir = (rt && *rt) ? rt : "/dev/shm";
	m_path = dir + "/wiiu-native-bottom-" + std::to_string(getpid());
	int fd = open(m_path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0 || ftruncate(fd, (off_t)WNB_MAP_BYTES) != 0)
	{
		fprintf(stderr, "wiiu-run: bottom screen: cannot make %s\n", m_path.c_str());
		if (fd >= 0)
			close(fd);
		m_exited = true;
		return;
	}
	m_map = mmap(nullptr, WNB_MAP_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (m_map == MAP_FAILED)
	{
		m_map = nullptr;
		m_exited = true;
		return;
	}
	auto* h = (wnb_header*)m_map;
	memset(h, 0, sizeof *h);
	h->magic = WNB_MAGIC;
	h->version = WNB_VERSION;
	h->host_pid = (uint32_t)getpid();

	std::string helper = exe_dir() + "/wiiu-bottom";
	if (const char* o = getenv("WIIU_BOTTOM_HELPER"); o && *o)
		helper = o;
	std::vector<std::string> args;
	std::string runBottom;
	const std::string envFile = dir + "/armada-bottom-env";
	// ArmadaOS with its bottom screen running (Game Mode, or Desktop Mode with the bottom-screen session): armada-run-bottom
	if (on_path("armada-run-bottom", runBottom) && access(envFile.c_str(), R_OK) == 0 && !getenv("WIIU_BOTTOM_NO_ARMADA"))
		args = {runBottom, "--", helper, m_path};
	else
		args = {helper, m_path};
	std::vector<char*> argv;
	for (auto& a : args)
		argv.push_back(a.data());
	argv.push_back(nullptr);
	setenv("WNB_ARMADA", args.size() > 2 ? "1" : "0", 1);
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	if (const char* logPath = getenv("WIIU_BOTTOM_LOG"); logPath && *logPath)
		posix_spawn_file_actions_addopen(&fa, 2, logPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	int r = posix_spawn(&m_pid, argv[0], &fa, nullptr, argv.data(), environ);
	posix_spawn_file_actions_destroy(&fa);
	if (r != 0)
	{
		fprintf(stderr, "wiiu-run: bottom screen: cannot start %s: %s\n", argv[0], strerror(r));
		m_pid = -1;
		m_exited = true;
		return;
	}
	m_startTicks = SDL_GetTicks();
	fprintf(stderr, "wiiu-run: bottom screen: started %s\n", args.size() > 2 ? "through armada-run-bottom" : "directly");
}

void BottomLink::Reap()
{
	if (m_pid <= 0 || m_exited)
		return;
	int st = 0;
	if (waitpid(m_pid, &st, WNOHANG) == m_pid)
	{
		m_exited = true;
		m_exitStatus = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
	}
}

bool BottomLink::Ready(int& frameW, int& frameH)
{
	if (!m_map)
		return false;
	Reap();
	auto* h = (wnb_header*)m_map;
	if (m_exited || WNB_LOAD32(&h->helper_ready) == 0)
		return false;
	int pw = (int)WNB_LOAD32(&h->panel_w), ph = (int)WNB_LOAD32(&h->panel_h);
	if (pw <= 0 || ph <= 0)
		return false;
	// the GamePad's 16:9 picture, as big as the bottom screen allows (the helper centres it)
	int fw = std::min(pw, WNB_MAX_W), fh = fw * 9 / 16;
	if (fh > ph)
	{
		fh = std::min(ph, WNB_MAX_H);
		fw = fh * 16 / 9;
	}
	m_frameW = frameW = fw & ~1;
	m_frameH = frameH = fh & ~1;
	m_wasReady = true;
	return true;
}

bool BottomLink::Failed()
{
	if (!m_map)
		return true;
	Reap();
	if (m_exited && !m_wasReady)
		return true;
	return !m_wasReady && SDL_GetTicks() - m_startTicks > 15000;
}

bool BottomLink::Gone()
{
	Reap();
	return m_wasReady && m_exited;
}

bool BottomLink::NextTouch(Touch& t)
{
	if (!m_map)
		return false;
	auto* h = (wnb_header*)m_map;
	uint32_t head = WNB_LOAD32(&h->touch_head);
	if (m_touchTail == head)
		return false;
	if (head - m_touchTail > WNB_TOUCH_RING)
		m_touchTail = head - WNB_TOUCH_RING;
	const wnb_touch& w = h->touch[m_touchTail % WNB_TOUCH_RING];
	t.x = (int)w.x;
	t.y = (int)w.y;
	t.down = w.down != 0;
	m_touchTail++;
	return true;
}

void BottomLink::PublishFrame(const void* pixels, unsigned w, unsigned h, unsigned pitch, bool bgra)
{
	if (!m_map || w == 0 || h == 0 || w > WNB_MAX_W || h > WNB_MAX_H)
		return;
	auto* hd = (wnb_header*)m_map;
	uint64_t seq = WNB_LOAD64(&hd->frame_seq) + 1;
	uint8_t* dst = wnb_pixels(m_map, seq);
	const uint8_t* src = (const uint8_t*)pixels;
	for (unsigned y = 0; y < h; y++)
	{
		uint8_t* d = dst + (size_t)y * w * 4;
		const uint8_t* s = src + (size_t)y * pitch;
		if (!bgra)
			memcpy(d, s, (size_t)w * 4);
		else
			for (unsigned x = 0; x < w; x++)
			{
				d[x * 4 + 0] = s[x * 4 + 2];
				d[x * 4 + 1] = s[x * 4 + 1];
				d[x * 4 + 2] = s[x * 4 + 0];
				d[x * 4 + 3] = 255;
			}
	}
	WNB_STORE32(&hd->frame_w, w);
	WNB_STORE32(&hd->frame_h, h);
	WNB_STORE64(&hd->frame_seq, seq);
}

std::string BottomLink::Where() const
{
	if (!m_map)
		return "-";
	auto* h = (wnb_header*)m_map;
	return std::string(h->where, strnlen(h->where, sizeof h->where));
}

void BottomLink::Stop()
{
	if (m_map)
		WNB_STORE32(&((wnb_header*)m_map)->quit, 1u);
	if (m_pid > 0 && !m_exited)
	{
		for (int i = 0; i < 50 && !m_exited; i++)
		{
			Reap();
			usleep(20000);
		}
		if (!m_exited)
		{
			kill(m_pid, SIGTERM);
			usleep(100000);
			Reap();
		}
	}
	if (m_map)
		munmap(m_map, WNB_MAP_BYTES);
	m_map = nullptr;
	if (!m_path.empty())
		unlink(m_path.c_str());
}
