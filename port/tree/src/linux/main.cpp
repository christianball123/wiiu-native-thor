// Wii U Native for Linux - wiiu-run: plays one Wii U game.
//
//   wiiu-run [options] <game>          <game>: a .wua/.wud/.wux/.wuhb/.rpx/.elf file, a game folder, or a title ID (16 hex digits)
//     --games-dir <dir>                where updates and DLC (and, for a title ID, the game) are looked for; may be repeated
//     --no-bottom                      the GamePad screen is not put on a second screen (Select + R still swaps it onto the top)
//     --pad-audio                      also play the GamePad speaker's sound
//     --labels-ab                      Wii U A/B/X/Y on the buttons labelled A/B/X/Y (default: by position, as on a Wii U)
//     --windowed                       a window instead of full screen
//     --no-code-cache                  do not translate ahead what the game used last time
//   wiiu-run --list <out.json> [--games-dir <dir>]... [--icons <dir>]
//                                      writes the games found (and their icons as .tga) for the launcher
//   wiiu-run --packs <title id> <out.txt>
//                                      writes the game's graphic packs and patches, with their options, for the launcher
//
// The emulator core is Fractal (dfdx047/Fractal, the Android Wii U emulator forked from Cemu) built for Linux arm64; this file
// is the frontend that the Android app's Kotlin and JNI code are on the phone.
//
// SPDX-License-Identifier: MPL-2.0
#include "Cafe/CafeSystem.h"
#include "Cafe/HW/Espresso/Recompiler/PPCRecompilerWarm.h"
#include "Cafe/HW/Latte/Core/LatteOverlay.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h"
#include "Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h"
#include "Cafe/OS/libs/snd_core/ax.h"
#include "Cafe/TitleList/TitleId.h"
#include "Cafe/TitleList/TitleList.h"
#include "Cemu/ncrypto/ncrypto.h"
#include "config/ActiveSettings.h"
#include "config/CemuConfig.h"
#include "config/NetworkSettings.h"
#include "input/InputManager.h"
#include "input/ControllerFactory.h"
#include "input/api/Android/ControllerManager.h"
#include "input/emulated/VPADController.h"
#include "input/emulated/ProController.h"
#include "audio/IAudioAPI.h"
#include "audio/CubebAPI.h"
#include "audio/AudioStretch.h"
#include "Cafe/GraphicPack/GraphicPack2.h"
#include "Cafe/SaveState/SaveState.h"
#include "gui/linuxgui/LinuxWindowSystem.h"
#include "Cafe/Filesystem/fsc.h"

#include "bottom_link.h"
#include "imgui.h"
#include "imgui/imgui_extension.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <csignal>
#include <condition_variable>
#include <thread>
#include <unistd.h>

void CemuCommonInit(); // main.cpp

namespace
{
	struct Options
	{
		std::string game;
		std::vector<std::string> gameDirs;
		bool bottom = true;
		bool padAudio = false;
		bool labelsAB = false;
		bool windowed = false;
		bool codeCache = true;
		std::string graphics = "fast"; // fast: Fractal's GPU shortcuts on; accurate: off (less flicker, a little slower)
		std::string listOut, iconsDir;
		std::string packsTid, packsOut;
	} g_opt;

	std::atomic_bool g_quit = false;

	// once the emulator is initialised its threads are running: leaving through main's return would destroy them while joinable
	[[noreturn]] void quit_now(int rc)
	{
		cemuLog_waitForFlush(std::chrono::milliseconds(500));
		fflush(stdout);
		fflush(stderr);
		_exit(rc);
	}
	SDL_Window* g_window = nullptr;
	BottomLink g_bottom;

	void log(const std::string& s)
	{
		fprintf(stderr, "wiiu-run: %s\n", s.c_str());
		fflush(stderr);
		cemuLog_log(LogType::Force, "wiiu-run: {}", s);
	}

	fs::path env_dir(const char* var, const char* fallbackUnderHome)
	{
		const char* v = getenv(var);
		if (v && *v)
			return fs::path(v);
		const char* home = getenv("HOME");
		return fs::path(home ? home : "/tmp") / fallbackUnderHome;
	}

	// ---- paths: ~/.local/share/wiiu-native (saves, mlc01, keys.txt, graphic packs), ~/.config/wiiu-native, ~/.cache/wiiu-native ----
	void set_paths(const char* argv0)
	{
		fs::path exe = fs::weakly_canonical(fs::path("/proc/self/exe"));
		std::error_code ec;
		exe = fs::read_symlink("/proc/self/exe", ec);
		fs::path data;
		if (const char* d = getenv("WIIU_NATIVE_DATA"); d && *d)
			data = d;
		else
			data = exe.parent_path().parent_path() / "share" / "wiiu-native";
		fs::path user = env_dir("XDG_DATA_HOME", ".local/share") / "wiiu-native";
		fs::path config = env_dir("XDG_CONFIG_HOME", ".config") / "wiiu-native";
		fs::path cache = env_dir("XDG_CACHE_HOME", ".cache") / "wiiu-native";
		for (auto& p : {user, config, cache})
			fs::create_directories(p, ec);
		std::set<fs::path> failed;
		ActiveSettings::SetPaths(false, exe, user, config, cache, data, failed);
		ActiveSettings::SetInternalDir(cache / "internal");
		ActiveSettings::SetNativeLibPath(exe.parent_path());
		fs::create_directories(cache / "internal", ec);
		for (auto& f : failed)
			log("cannot write to " + _pathToUtf8(f));
		// the graphic packs that come with the AppImage, copied to where Cemu reads them (once per release)
		fs::path packsSrc = data / "graphicPacks";
		fs::path packsDst = user / "graphicPacks" / "downloadedGraphicPacks";
		fs::path stamp = packsDst / ".wiiu-native-version";
		std::string have, want;
		if (std::ifstream f{stamp}; f)
			std::getline(f, have);
		if (std::ifstream f{packsSrc / "version.txt"}; f)
			std::getline(f, want);
		if (fs::exists(packsSrc, ec) && (want.empty() || have != want))
		{
			fs::remove_all(packsDst, ec);
			fs::create_directories(packsDst, ec);
			fs::copy(packsSrc, packsDst, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
			std::ofstream{stamp} << want << "\n";
			log("graphic packs " + want + " set up");
		}
	}

	void create_cemu_directories()
	{
		const auto mlc = ActiveSettings::GetMlcPath();
		auto createDir = [](const fs::path& path) {
			std::error_code ec;
			fs::create_directories(path, ec);
		};
		createDir(mlc / "sys");
		createDir(mlc / "usr/title/00050000");
		createDir(mlc / "usr/title/0005000c");
		createDir(mlc / "usr/title/0005000e");
		createDir(mlc / "usr/save/00050010/1004a100/user/common/db");
		createDir(mlc / "usr/save/00050010/1004a000/user/common/db");
		createDir(mlc / "usr/save/00050010/1004a200/user/common/db");
		auto langDir = mlc / "sys/title/0005001b/1005c000/content";
		createDir(langDir);
		if (auto langFile = langDir / "language.txt"; !fs::exists(langFile))
		{
			if (std::ofstream file{langFile})
				for (const char* lang : {"ja", "en", "fr", "de", "it", "es", "ko", "nl", "pt", "ru", "zh"})
					fmt::println(file, R"("{}",)", lang);
		}
		if (auto countryFile = langDir / "country.txt"; !fs::exists(countryFile))
		{
			if (std::ofstream file{countryFile})
				for (sint32 i = 0; i < 201; i++)
				{
					const char* countryCode = NCrypto::GetCountryAsString(i);
					if (boost::iequals(countryCode, "NN"))
						fmt::println(file, "NULL,");
					else
						fmt::println(file, R"("{}",)", countryCode);
				}
		}
		createDir(ActiveSettings::GetConfigPath("controllerProfiles"));
		createDir(ActiveSettings::GetUserDataPath("memorySearcher"));
	}

	class LinuxSystemImplementation : public CafeSystem::SystemImplementation
	{
	  public:
		void CafeRecreateCanvas() override
		{
			if (g_renderer)
				return;
			log("title relaunch: creating the renderer again");
			try
			{
				g_renderer = std::make_unique<VulkanRenderer>();
				int w, h;
				WindowSystem::GetWindowPhysSize(w, h);
				VulkanRenderer::GetInstance()->InitializeSurface({w, h}, true);
				if (WindowSystem::GetWindowInfo().pad_open)
				{
					WindowSystem::GetPadWindowPhysSize(w, h);
					VulkanRenderer::GetInstance()->InitializeSurface({w, h}, false);
				}
			}
			catch (const std::exception& ex)
			{
				log(std::string("renderer creation failed: ") + ex.what());
			}
		}
		void CafePPCProcessExit() override
		{
			log("the game exited");
			g_quit = true;
		}
	};

	void init_emulator()
	{
		GetConfigHandle().SetFilename(ActiveSettings::GetConfigPath("settings.xml").generic_wstring());
		create_cemu_directories();
		NetworkConfig::LoadOnce();
		ActiveSettings::Init();
		LatteOverlay_init();
		CemuCommonInit();
		static LinuxSystemImplementation s_impl;
		CafeSystem::SetImplementation(&s_impl);
		if (!g_opt.gameDirs.empty())
		{
			CafeTitleList::ClearScanPaths();
			for (auto& d : g_opt.gameDirs)
				CafeTitleList::AddScanPath(_utf8ToPath(d));
			CafeTitleList::Refresh();
		}
	}

	// ---- Vulkan surfaces from SDL windows (the core asks through the window system hooks) ----
	std::vector<const char*> sdl_surface_extensions()
	{
		std::vector<const char*> out;
		Uint32 n = 0;
		const char* const* names = SDL_Vulkan_GetInstanceExtensions(&n);
		for (Uint32 i = 0; names && i < n; i++)
			if (strcmp(names[i], VK_KHR_SURFACE_EXTENSION_NAME) != 0)
				out.push_back(names[i]);
		return out;
	}

	bool sdl_create_surface(void* instance, WindowSystem::WindowHandleInfo& window, uint64* out)
	{
		auto* win = static_cast<SDL_Window*>(window.surface.load());
		if (!win)
			return false;
		VkSurfaceKHR surface = VK_NULL_HANDLE;
		if (!SDL_Vulkan_CreateSurface(win, (VkInstance)instance, nullptr, &surface))
		{
			log(std::string("SDL_Vulkan_CreateSurface: ") + SDL_GetError());
			return false;
		}
		*out = (uint64)surface;
		return true;
	}

	// the GamePad picture goes to the bottom screen from a thread of its own: copying the 4 MB frame on the GPU thread
	// cost it a millisecond or two every frame. The newest frame wins; pixels == nullptr (the buffers are about to be
	// freed) waits for a copy in progress and drops a queued one
	struct PadCopier
	{
		std::mutex m;              // the queued frame
		std::condition_variable cv;
		std::mutex copying;        // held while a frame is copied
		bool has = false;
		bool started = false;
		const void* px = nullptr;
		uint32 w = 0, h = 0, pitch = 0;
		bool bgra = false;
	} g_padCopy;

	void pad_copy_thread()
	{
		SetThreadName("PadCopy");
		for (;;)
		{
			std::unique_lock lk(g_padCopy.m);
			g_padCopy.cv.wait(lk, [] { return g_padCopy.has; });
			const void* px = g_padCopy.px;
			const uint32 w = g_padCopy.w, h = g_padCopy.h, pitch = g_padCopy.pitch;
			const bool bgra = g_padCopy.bgra;
			g_padCopy.has = false;
			std::lock_guard copyLock(g_padCopy.copying);
			lk.unlock();
			g_bottom.PublishFrame(px, w, h, pitch, bgra);
		}
	}

	void publish_pad_frame(const void* pixels, uint32 w, uint32 h, uint32 pitch, bool bgra)
	{
		if (!pixels)
		{
			{
				std::lock_guard lk(g_padCopy.m);
				g_padCopy.has = false;
			}
			std::lock_guard copyLock(g_padCopy.copying);
			return;
		}
		{
			std::lock_guard lk(g_padCopy.m);
			if (!g_padCopy.started)
			{
				g_padCopy.started = true;
				std::thread(pad_copy_thread).detach();
			}
			g_padCopy.px = pixels;
			g_padCopy.w = w;
			g_padCopy.h = h;
			g_padCopy.pitch = pitch;
			g_padCopy.bgra = bgra;
			g_padCopy.has = true;
		}
		g_padCopy.cv.notify_one();
	}

	// ---- the launcher's settings file (~/.config/wiiu-native/launcher.ini): the in-game menu reads and writes the game's own keys ----
	fs::path ini_path()
	{
		return env_dir("XDG_CONFIG_HOME", ".config") / "wiiu-native" / "launcher.ini";
	}
	std::map<std::string, std::string> ini_load()
	{
		std::map<std::string, std::string> kv;
		std::ifstream f(ini_path());
		std::string l;
		while (std::getline(f, l))
		{
			if (l.empty() || l[0] == '#')
				continue;
			size_t e = l.find('=');
			if (e != std::string::npos)
				kv[l.substr(0, e)] = l.substr(e + 1);
		}
		return kv;
	}
	void ini_set(const std::string& key, const std::string& value)
	{
		auto kv = ini_load();
		kv[key] = value;
		std::error_code ec;
		fs::create_directories(ini_path().parent_path(), ec);
		fs::path tmp = ini_path();
		tmp += ".tmp";
		{
			std::ofstream o(tmp, std::ios::trunc);
			o << "# Wii U Native launcher settings\n";
			for (auto& [k, v] : kv)
				o << k << "=" << v << "\n";
		}
		fs::rename(tmp, ini_path(), ec);
	}
	std::string g_tid; // the running game's title ID, as the launcher writes it (16 lowercase hex digits)
	std::string game_setting(const std::string& key, const std::string& def)
	{
		auto kv = ini_load();
		if (auto it = kv.find(g_tid + "." + key); it != kv.end())
			return it->second;
		if (auto it = kv.find(key); it != kv.end())
			return it->second;
		return def;
	}

	// ---- the in-game menu: Select + Start (press) opens and closes it; holding them 1.5 s quits ----
	constexpr int kExitRestart = 75; // the launcher starts the game again
	struct GameSettings
	{
		int volume = 100;
		int audioBuffer = 4; // blocks of 12 ms queued for the sound card
		bool padAudio = false;
		bool fpsCounter = false;
		std::string graphics = "fast";
		bool stretch = true;
		bool bottomFill = true;      // the GamePad picture stretched over the whole bottom screen         // stretch the sound while the game runs slow (instead of crackling)
		std::string tvRes = "720";   // 720 / 540 / 360: the game's TV picture size (graphic pack preset); after a restart
		std::string gpuMode = "auto"; // auto / tiled / direct: Turnip's rendering mode; after a restart
		std::string vsync = "smooth"; // smooth (Mailbox/Immediate) / fifo; after a restart
		std::string tvResStart, gpuModeStart, vsyncStart; // what this run started with
	} g_set;
	struct MenuView
	{
		bool open = false;
		int sel = 0;
		std::vector<std::pair<std::string, std::string>> rows;
		std::string note;
	};
	std::mutex g_menuMutex;
	MenuView g_menuView;

	// ---- save states (Fractal's 5 slots): done on a thread of their own, as they wait for the GPU thread ----
	int g_stateSlot = 0;
	std::atomic_bool g_stateBusy{false};
	std::mutex g_stateMsgMutex;
	std::string g_stateMsg; // the result of the last save or load, shown on the menu
	void menu_publish();
	std::string state_result(SaveState::Result r)
	{
		switch (r)
		{
		case SaveState::Result::Ok: return "done";
		case SaveState::Result::FileNotFound: return "this slot is empty";
		case SaveState::Result::TitleMismatch: return "this state is from another game";
		case SaveState::Result::RpxMismatch: return "this state is from another version of the game";
		case SaveState::Result::CorruptHeader: return "this state file is damaged";
		case SaveState::Result::FreezeTimeout: return "the game was busy, try again";
		case SaveState::Result::Busy: return "busy, try again";
		case SaveState::Result::IoError: return "could not write the file";
		default: return fmt::format("failed ({})", (int)r);
		}
	}
	void state_run(bool save, int slot)
	{
		if (g_stateBusy.exchange(true))
			return;
		{
			std::lock_guard l(g_stateMsgMutex);
			g_stateMsg = save ? "Saving..." : "Loading...";
		}
		std::thread([save, slot] {
			const auto r = save ? SaveState::SaveToSlot(slot, {}) : SaveState::LoadFromSlot(slot);
			const std::string what = save ? fmt::format("Save to slot {}", slot + 1) : slot < 0 ? std::string("Undo load") : fmt::format("Load slot {}", slot + 1);
			{
				std::lock_guard l(g_stateMsgMutex);
				g_stateMsg = what + ": " + state_result(r);
			}
			log(g_stateMsg);
			g_stateBusy = false;
			menu_publish();
		}).detach();
	}
	std::string state_slot_text(int slot)
	{
		const auto info = SaveState::GetSlotInfo(CafeSystem::GetForegroundTitleId(), slot);
		if (!info.exists)
			return fmt::format("{}  (empty)", slot + 1);
		char when[32] = "";
		const time_t t = (time_t)info.timestampUnix;
		struct tm tmv;
		if (localtime_r(&t, &tmv))
			strftime(when, sizeof(when), "%b %d  %H:%M", &tmv);
		return fmt::format("{}  (saved {})", slot + 1, when);
	}
	bool g_menuOpen = false;
	int g_menuSel = 0;
	int g_exitCode = 0;
	void create_audio(bool tv, sint32 volume);
	void refresh_pads();
	extern bool g_gyroOn;
	extern SDL_Gamepad* g_gyroPad;

	enum MenuItem { MI_Resume, MI_StateSlot, MI_SaveState, MI_LoadState, MI_UndoLoad, MI_Screens, MI_BottomFill, MI_Volume, MI_AudioBuffer, MI_Stretch, MI_PadSpeaker, MI_Gyro, MI_Fps, MI_Graphics, MI_TvRes, MI_GpuMode, MI_Vsync, MI_Restart, MI_Quit, MI_Count };

	std::string tvres_name(const std::string& r) { return r == "540" ? "960x540 (faster)" : r == "360" ? "640x360 (fastest)" : "1280x720 (normal)"; }
	std::string gpumode_name(const std::string& m) { return m == "tiled" ? "Tiled" : m == "direct" ? "Direct" : "Auto"; }
	std::string buffer_name(int b) { return b <= 2 ? "Small (less delay)" : b >= 8 ? "Large (smoothest)" : "Normal"; }

	// the TV resolution: the game's resolution graphic pack (from the cemu_graphic_packs collection), preset "<w>x<h>"
	void apply_tv_resolution(const std::string& res)
	{
		if (res != "540" && res != "360")
			return;
		const std::string want = res == "540" ? "960x540" : "640x360";
		const uint64 tid = CafeSystem::GetForegroundTitleId();
		for (const auto& gp : GraphicPack2::GetGraphicPacks())
		{
			if (!gp->ContainsTitleId(tid))
				continue;
			for (const auto& preset : gp->GetPresets())
			{
				const auto pos = preset->name.find(want);
				if (pos == std::string::npos || (pos > 0 && isdigit((unsigned char)preset->name[pos - 1])))
					continue;
				gp->SetEnabled(true);
				if (gp->SetActivePreset(preset->category, preset->name))
				{
					log(fmt::format("TV resolution {}: {} [{}]", want, gp->GetVirtualPath(), preset->name));
					return;
				}
			}
		}
		log(fmt::format("TV resolution {}: this game has no graphic pack preset for it", want));
	}

	void menu_publish()
	{
		MenuView v;
		v.open = g_menuOpen;
		v.sel = g_menuSel;
		const bool swapped = WindowSystem::GetWindowInfo().swap_screens;
		for (int i = 0; i < MI_Count; i++)
		{
			switch (i)
			{
			case MI_Resume: v.rows.push_back({"Resume", ""}); break;
			case MI_StateSlot: v.rows.push_back({"Save state slot", state_slot_text(g_stateSlot)}); break;
			case MI_SaveState: v.rows.push_back({"Save state", g_stateBusy ? "..." : ""}); break;
			case MI_LoadState: v.rows.push_back({"Load state", g_stateBusy ? "..." : ""}); break;
			case MI_UndoLoad: v.rows.push_back({"Undo load", SaveState::HasUndoSlot(CafeSystem::GetForegroundTitleId()) ? "" : "(nothing to undo)"}); break;
			case MI_Screens: v.rows.push_back({"Screens", swapped ? "GamePad on top" : "TV on top"}); break;
			case MI_Volume: v.rows.push_back({"Volume", std::to_string(g_set.volume) + "%"}); break;
			case MI_AudioBuffer: v.rows.push_back({"Audio buffer", buffer_name(g_set.audioBuffer)}); break;
			case MI_Stretch: v.rows.push_back({"Slow-down sound", g_set.stretch ? "Smooth" : "Off"}); break;
			case MI_TvRes: v.rows.push_back({"TV resolution", tvres_name(g_set.tvRes) + (g_set.tvRes != g_set.tvResStart ? "  (after a restart)" : "")}); break;
			case MI_GpuMode: v.rows.push_back({"GPU mode", gpumode_name(g_set.gpuMode) + (g_set.gpuMode != g_set.gpuModeStart ? "  (after a restart)" : "")}); break;
			case MI_Vsync: v.rows.push_back({"Frame pacing", std::string(g_set.vsync == "fifo" ? "Vsync" : "Smooth") + (g_set.vsync != g_set.vsyncStart ? "  (after a restart)" : "")}); break;
			case MI_PadSpeaker: v.rows.push_back({"GamePad speaker", g_set.padAudio ? "On" : "Off"}); break;
			case MI_BottomFill: v.rows.push_back({"GamePad picture", g_set.bottomFill ? "Fill the screen" : "Fit (black bars)"}); break;
			case MI_Gyro: v.rows.push_back({"Gyro", g_gyroOn ? (g_gyroPad ? "On" : "On (no sensor found)") : "Off"}); break;
			case MI_Fps: v.rows.push_back({"Frame rate counter", g_set.fpsCounter ? "On" : "Off"}); break;
			case MI_Graphics: v.rows.push_back({"Graphics", std::string(g_set.graphics == "accurate" ? "Accurate" : "Fast") + (g_set.graphics != g_opt.graphics ? "  (after a restart)" : "")}); break;
			case MI_Restart: v.rows.push_back({"Restart game", ""}); break;
			case MI_Quit: v.rows.push_back({"Quit game", ""}); break;
			}
		}
		if (g_menuSel >= MI_StateSlot && g_menuSel <= MI_UndoLoad)
		{
			std::lock_guard l(g_stateMsgMutex);
			v.note = g_stateMsg.empty() ? "Save states: left/right picks the slot. Undo load goes back to before the last load." : g_stateMsg;
		}
		else if (g_menuSel == MI_Graphics)
			v.note = "Accurate turns off GPU shortcuts that can make textures flicker. It is a little slower.";
		else if (g_menuSel == MI_AudioBuffer)
			v.note = "Crackling sound: make it larger. A smaller buffer means less delay.";
		else if (g_menuSel == MI_Stretch)
			v.note = "When the game runs below full speed its sound is stretched smoothly instead of crackling.";
		else if (g_menuSel == MI_TvRes)
			v.note = "A smaller picture is faster when the GPU is the slow part. Choose Restart game to use it.";
		else if (g_menuSel == MI_GpuMode)
			v.note = "Try the other one if the game is slow or the picture flickers. Choose Restart game to use it.";
		else if (g_menuSel == MI_Vsync)
			v.note = "Smooth never makes the game wait for the screen (fastest). Vsync waits for every refresh (no tearing).";
		else if (g_menuSel == MI_BottomFill)
			v.note = "Fill stretches the GamePad picture over the whole bottom screen, with no black bars.";
		else if (g_menuSel == MI_Gyro)
			v.note = "Tilting the Thor moves the GamePad's motion controls (aiming, steering).";
		else if (g_menuSel == MI_Screens)
			v.note = "Swaps the TV and GamePad pictures between the screens (also Select + R).";
		std::lock_guard lock(g_menuMutex);
		g_menuView = std::move(v);
	}

	void apply_volume()
	{
		std::shared_lock lock(g_audioMutex);
		if (g_tvAudio)
			g_tvAudio->SetVolume(g_set.volume);
		if (g_padAudio)
			g_padAudio->SetVolume(g_set.volume);
	}
	void apply_fps()
	{
		GetConfig().overlay.position = g_set.fpsCounter ? ScreenPosition::kTopLeft : ScreenPosition::kDisabled;
		GetConfig().overlay.fps = true;
	}

	// a change of the selected item: dir -1 / +1 (left / right), 0 (A)
	void menu_change(int dir)
	{
		auto& wi = WindowSystem::GetWindowInfo();
		switch (g_menuSel)
		{
		case MI_Resume:
			if (dir == 0)
				g_menuOpen = false;
			break;
		case MI_Screens:
		{
			const bool swapped = !wi.swap_screens;
			wi.set_keystate(static_cast<uint32>(WindowSystem::PlatformKeyCodes::TAB), swapped);
			wi.swap_screens = swapped;
			break;
		}
		case MI_Volume:
			g_set.volume = std::clamp(g_set.volume + (dir == 0 ? 10 : dir * 10), 0, 100);
			if (dir == 0 && g_set.volume == 100)
				g_set.volume = 100;
			apply_volume();
			ini_set(g_tid + ".volume", std::to_string(g_set.volume));
			break;
		case MI_AudioBuffer:
		{
			static const int steps[] = {2, 4, 8};
			int i = g_set.audioBuffer <= 2 ? 0 : g_set.audioBuffer >= 8 ? 2 : 1;
			i = dir == 0 ? (i + 1) % 3 : std::clamp(i + dir, 0, 2);
			g_set.audioBuffer = steps[i];
			IAudioAPI::SetAudioDelay(g_set.audioBuffer);
			ini_set(g_tid + ".audio_buffer", std::to_string(g_set.audioBuffer));
			break;
		}
		case MI_Stretch:
			g_set.stretch = !g_set.stretch;
			AudioStretch::SetEnabled(g_set.stretch);
			ini_set(g_tid + ".audio_stretch", g_set.stretch ? "1" : "0");
			break;
		case MI_TvRes:
		{
			static const char* steps[] = {"720", "540", "360"};
			int i = g_set.tvRes == "540" ? 1 : g_set.tvRes == "360" ? 2 : 0;
			i = dir == 0 ? (i + 1) % 3 : std::clamp(i + dir, 0, 2);
			g_set.tvRes = steps[i];
			ini_set(g_tid + ".tv_res", g_set.tvRes);
			break;
		}
		case MI_GpuMode:
		{
			static const char* steps[] = {"auto", "tiled", "direct"};
			int i = g_set.gpuMode == "tiled" ? 1 : g_set.gpuMode == "direct" ? 2 : 0;
			i = dir == 0 ? (i + 1) % 3 : std::clamp(i + dir, 0, 2);
			g_set.gpuMode = steps[i];
			ini_set(g_tid + ".gpu_mode", g_set.gpuMode);
			break;
		}
		case MI_Vsync:
			g_set.vsync = g_set.vsync == "fifo" ? "smooth" : "fifo";
			ini_set(g_tid + ".vsync", g_set.vsync);
			break;
		case MI_PadSpeaker:
			g_set.padAudio = !g_set.padAudio;
			if (g_set.padAudio)
				create_audio(false, g_set.volume);
			else
			{
				std::unique_lock lock(g_audioMutex);
				g_padAudio.reset();
			}
			ini_set(g_tid + ".pad_audio", g_set.padAudio ? "1" : "0");
			break;
		case MI_BottomFill:
			g_set.bottomFill = !g_set.bottomFill;
			g_bottom.SetFill(g_set.bottomFill);
			ini_set(g_tid + ".bottom_fill", g_set.bottomFill ? "1" : "0");
			break;
		case MI_Gyro:
			g_gyroOn = !g_gyroOn;
			ini_set(g_tid + ".gyro", g_gyroOn ? "1" : "0");
			refresh_pads();
			break;
		case MI_Fps:
			g_set.fpsCounter = !g_set.fpsCounter;
			apply_fps();
			ini_set("fps_counter", g_set.fpsCounter ? "1" : "0");
			break;
		case MI_Graphics:
			g_set.graphics = g_set.graphics == "accurate" ? "fast" : "accurate";
			ini_set(g_tid + ".graphics", g_set.graphics);
			break;
		case MI_StateSlot:
			g_stateSlot = dir == 0 ? (g_stateSlot + 1) % SaveState::kNumSlots : std::clamp(g_stateSlot + dir, 0, SaveState::kNumSlots - 1);
			break;
		case MI_SaveState:
			if (dir == 0)
				state_run(true, g_stateSlot);
			break;
		case MI_LoadState:
			if (dir == 0)
				state_run(false, g_stateSlot);
			break;
		case MI_UndoLoad:
			if (dir == 0)
				state_run(false, SaveState::kUndoSlot);
			break;
		case MI_Restart:
			if (dir == 0)
			{
				g_exitCode = kExitRestart;
				g_quit = true;
			}
			break;
		case MI_Quit:
			if (dir == 0)
				g_quit = true;
			break;
		}
		menu_publish();
	}

	// drawn on the TV picture by the GPU thread (LatteOverlay_render)
	void draw_menu(bool padView)
	{
		if (padView)
			return;
		MenuView v;
		{
			std::lock_guard lock(g_menuMutex);
			if (!g_menuView.open)
				return;
			v = g_menuView;
		}
		int w = 0, h = 0;
		WindowSystem::GetWindowPhysSize(w, h);
		if (w <= 0 || h <= 0)
			return;
		const float s = std::max(0.6f, h / 720.0f);
		ImFont* fTitle = ImGui_GetFont(std::round(30 * s));
		ImFont* fRow = ImGui_GetFont(std::round(22 * s));
		ImFont* fSmall = ImGui_GetFont(std::round(17 * s));
		if (!fTitle || !fRow || !fSmall)
			return; // the fonts are made at the next frame
		ImDrawList* dl = ImGui::GetForegroundDrawList();
		dl->AddRectFilled(ImVec2(0, 0), ImVec2((float)w, (float)h), IM_COL32(0, 0, 0, 120));
		const float pw = std::min(w - 40 * s, 620 * s), rowH = 44 * s;
		const float ph = 70 * s + rowH * v.rows.size() + 86 * s;
		const ImVec2 a((w - pw) / 2, (h - ph) / 2), b(a.x + pw, a.y + ph);
		dl->AddRectFilled(a, b, IM_COL32(19, 22, 30, 240), 18 * s);
		dl->AddRect(a, b, IM_COL32(47, 179, 240, 90), 18 * s, 0, 2 * s);
		dl->AddText(fTitle, 30 * s, ImVec2(a.x + 28 * s, a.y + 20 * s), IM_COL32(236, 239, 244, 255), "Wii U Native");
		float y = a.y + 70 * s;
		for (size_t i = 0; i < v.rows.size(); i++)
		{
			const bool sel = (int)i == v.sel;
			const ImVec2 ra(a.x + 16 * s, y), rb(b.x - 16 * s, y + rowH - 6 * s);
			if (sel)
			{
				dl->AddRectFilled(ra, rb, IM_COL32(37, 42, 54, 255), 10 * s);
				dl->AddRect(ra, rb, IM_COL32(47, 179, 240, 255), 10 * s, 0, 2 * s);
			}
			const ImU32 col = (i == MI_Quit) ? IM_COL32(242, 109, 109, 255) : IM_COL32(236, 239, 244, 255);
			dl->AddText(fRow, 22 * s, ImVec2(ra.x + 16 * s, y + 8 * s), col, v.rows[i].first.c_str());
			if (!v.rows[i].second.empty())
			{
				std::string val = sel ? "<  " + v.rows[i].second + "  >" : v.rows[i].second;
				ImVec2 ts = fRow->CalcTextSizeA(22 * s, FLT_MAX, 0, val.c_str());
				dl->AddText(fRow, 22 * s, ImVec2(rb.x - 16 * s - ts.x, y + 8 * s), IM_COL32(140, 214, 248, 255), val.c_str());
			}
			y += rowH;
		}
		const std::string hint = v.note.empty() ? "D-pad: choose and change    A: select    B: close    Hold Select + Start: quit" : v.note;
		dl->AddText(fSmall, 17 * s, ImVec2(a.x + 28 * s, y + 14 * s), IM_COL32(154, 163, 178, 255), hint.c_str(), nullptr, pw - 56 * s);
	}

	// ---- controllers: SDL gamepads -> the core's "Android" input API (ControllerManager) ----
	struct Pad
	{
		SDL_Gamepad* gp;
		std::string uuid;
	};
	std::vector<Pad> g_pads;

	// ---- gyro: the motion sensors of a controller (the Thor's, through ArmadaOS's Steam Deck emulation) for the GamePad ----
	// Steam hides the real controller behind its virtual one (SDL_GAMECONTROLLER_IGNORE_DEVICES), and the virtual one has no
	// sensors: the hidden ones are opened here too, but only for their sensors, never for buttons
	bool g_gyroOn = true;
	std::vector<std::pair<uint16, uint16>> g_steamHidden; // vendor/product pairs Steam asked games to ignore
	SDL_Gamepad* g_gyroPad = nullptr;   // where the sensor events come from
	bool g_gyroOwned = false;           // opened only for its sensors
	float g_accel[3] = {0, -9.81f, 0};

	void gyro_parse_hidden()
	{
		const char* list = getenv("SDL_GAMECONTROLLER_IGNORE_DEVICES");
		if (!list || !*list)
			return;
		std::string all = list;
		size_t a = 0;
		while (a < all.size())
		{
			size_t b = all.find(',', a);
			if (b == std::string::npos)
				b = all.size();
			std::string item = all.substr(a, b - a);
			a = b + 1;
			const size_t slash = item.find('/');
			if (slash == std::string::npos)
				continue;
			try
			{
				g_steamHidden.push_back({(uint16)std::stoul(item.substr(0, slash), nullptr, 0), (uint16)std::stoul(item.substr(slash + 1), nullptr, 0)});
			}
			catch (...)
			{
			}
		}
		// every device is listed; the hidden ones only for their sensors (refresh_pads)
		SDL_SetHintWithPriority(SDL_HINT_GAMECONTROLLER_IGNORE_DEVICES, "", SDL_HINT_OVERRIDE);
	}
	bool gyro_hidden(SDL_JoystickID id)
	{
		const uint16 v = SDL_GetGamepadVendorForID(id), p = SDL_GetGamepadProductForID(id);
		for (auto& [hv, hp] : g_steamHidden)
			if (hv == v && hp == p)
				return true;
		return false;
	}
	bool gyro_capable(SDL_Gamepad* gp) { return gp && SDL_GamepadHasSensor(gp, SDL_SENSOR_GYRO) && SDL_GamepadHasSensor(gp, SDL_SENSOR_ACCEL); }
	bool g_hotkeyMask = false; // the buttons of a hotkey are kept from the game until they are let go

	void apply_mappings()
	{
		auto& im = InputManager::instance();
		for (size_t i = 0; i < g_pads.size() && i < 4; i++)
		{
			auto ctrl = ControllerFactory::CreateController(InputAPI::Android, g_pads[i].uuid, SDL_GetGamepadName(g_pads[i].gp) ? SDL_GetGamepadName(g_pads[i].gp) : "Gamepad");
			ctrl->connect();
			const bool vpad = i == 0;
			auto emu = im.set_controller(i, vpad ? EmulatedController::Type::VPAD : EmulatedController::Type::Pro);
			if (!emu)
				continue;
			emu->clear_controllers();
			emu->add_controller(ctrl);
			emu->clear_mappings();
			// SDL button numbers (kButton0 = south ... kButton14 = d-pad right), as Cemu's SDL input does
			const uint64 a = g_opt.labelsAB ? kButton0 : kButton1, b = g_opt.labelsAB ? kButton1 : kButton0;
			const uint64 x = g_opt.labelsAB ? kButton2 : kButton3, y = g_opt.labelsAB ? kButton3 : kButton2;
			if (vpad)
			{
				using V = VPADController;
				const std::pair<uint64, uint64> m[] = {
					{V::kButtonId_A, a}, {V::kButtonId_B, b}, {V::kButtonId_X, x}, {V::kButtonId_Y, y},
					{V::kButtonId_L, kButton9}, {V::kButtonId_R, kButton10}, {V::kButtonId_ZL, kTriggerXP}, {V::kButtonId_ZR, kTriggerYP},
					{V::kButtonId_Plus, kButton6}, {V::kButtonId_Minus, kButton4}, {V::kButtonId_Home, kButton5},
					{V::kButtonId_Up, kButton11}, {V::kButtonId_Down, kButton12}, {V::kButtonId_Left, kButton13}, {V::kButtonId_Right, kButton14},
					{V::kButtonId_StickL, kButton7}, {V::kButtonId_StickR, kButton8},
					{V::kButtonId_StickL_Up, kAxisYN}, {V::kButtonId_StickL_Down, kAxisYP}, {V::kButtonId_StickL_Left, kAxisXN}, {V::kButtonId_StickL_Right, kAxisXP},
					{V::kButtonId_StickR_Up, kRotationYN}, {V::kButtonId_StickR_Down, kRotationYP}, {V::kButtonId_StickR_Left, kRotationXN}, {V::kButtonId_StickR_Right, kRotationXP},
				};
				for (auto& [k, v] : m)
					emu->set_mapping(k, ctrl, v);
			}
			else
			{
				using P = ProController;
				const std::pair<uint64, uint64> m[] = {
					{P::kButtonId_A, a}, {P::kButtonId_B, b}, {P::kButtonId_X, x}, {P::kButtonId_Y, y},
					{P::kButtonId_L, kButton9}, {P::kButtonId_R, kButton10}, {P::kButtonId_ZL, kTriggerXP}, {P::kButtonId_ZR, kTriggerYP},
					{P::kButtonId_Plus, kButton6}, {P::kButtonId_Minus, kButton4}, {P::kButtonId_Home, kButton5},
					{P::kButtonId_Up, kButton11}, {P::kButtonId_Down, kButton12}, {P::kButtonId_Left, kButton13}, {P::kButtonId_Right, kButton14},
					{P::kButtonId_StickL, kButton7}, {P::kButtonId_StickR, kButton8},
					{P::kButtonId_StickL_Up, kAxisYN}, {P::kButtonId_StickL_Down, kAxisYP}, {P::kButtonId_StickL_Left, kAxisXN}, {P::kButtonId_StickL_Right, kAxisXP},
					{P::kButtonId_StickR_Up, kRotationYN}, {P::kButtonId_StickR_Down, kRotationYP}, {P::kButtonId_StickR_Left, kRotationXN}, {P::kButtonId_StickR_Right, kRotationXP},
				};
				for (auto& [k, v] : m)
					emu->set_mapping(k, ctrl, v);
			}
		}
	}

	void refresh_pads()
	{
		for (auto& p : g_pads)
			SDL_CloseGamepad(p.gp);
		g_pads.clear();
		if (g_gyroPad && g_gyroOwned)
			SDL_CloseGamepad(g_gyroPad);
		g_gyroPad = nullptr;
		g_gyroOwned = false;
		int n = 0;
		SDL_JoystickID* ids = SDL_GetGamepads(&n);
		std::vector<ControllerManager::ControllerInfo> infos;
		SDL_Gamepad* hiddenGyro = nullptr;
		for (int i = 0; i < n; i++)
		{
			if (gyro_hidden(ids[i]))
			{
				// a controller Steam hides: its sensors only
				if (g_gyroOn && !hiddenGyro)
				{
					SDL_Gamepad* gp = SDL_OpenGamepad(ids[i]);
					if (gyro_capable(gp))
						hiddenGyro = gp;
					else if (gp)
						SDL_CloseGamepad(gp);
				}
				continue;
			}
			SDL_Gamepad* gp = SDL_OpenGamepad(ids[i]);
			if (!gp)
				continue;
			char guid[64];
			SDL_GUIDToString(SDL_GetGamepadGUIDForID(ids[i]), guid, sizeof guid);
			Pad p{gp, fmt::format("sdl_{}_{}", guid, (int)g_pads.size())};
			ControllerManager::ControllerInfo info;
			info.id = (sint32)g_pads.size();
			info.descriptor = p.uuid;
			info.name = SDL_GetGamepadName(gp) ? SDL_GetGamepadName(gp) : "Gamepad";
			info.hasRumble = SDL_GetBooleanProperty(SDL_GetGamepadProperties(gp), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);
			info.hasMotion = false;
			ControllerManager::instance().get_state(p.uuid);
			infos.push_back(info);
			log(fmt::format("controller {}: {}", g_pads.size() + 1, info.name));
			g_pads.push_back(p);
		}
		SDL_free(ids);
		// gyro: the first controller in use that has it, else a hidden one; its motion goes to the GamePad (controller 1)
		if (g_gyroOn && !g_pads.empty())
		{
			for (auto& p : g_pads)
				if (gyro_capable(p.gp))
				{
					g_gyroPad = p.gp;
					break;
				}
			if (!g_gyroPad && hiddenGyro)
			{
				g_gyroPad = hiddenGyro;
				g_gyroOwned = true;
				hiddenGyro = nullptr;
			}
		}
		if (hiddenGyro)
			SDL_CloseGamepad(hiddenGyro);
		if (g_gyroPad)
		{
			SDL_SetGamepadSensorEnabled(g_gyroPad, SDL_SENSOR_GYRO, true);
			SDL_SetGamepadSensorEnabled(g_gyroPad, SDL_SENSOR_ACCEL, true);
			infos[0].hasMotion = true;
			log(fmt::format("gyro: from {}{} ({:.0f} Hz)", SDL_GetGamepadName(g_gyroPad) ? SDL_GetGamepadName(g_gyroPad) : "a controller",
				g_gyroOwned ? " (the controller Steam hides)" : "", SDL_GetGamepadSensorDataRate(g_gyroPad, SDL_SENSOR_GYRO)));
		}
		else if (g_gyroOn)
			log("gyro: no controller with motion sensors was found");
		ControllerManager::instance().set_controllers(infos);
		apply_mappings();
	}

	// a sensor event: accelerometer kept, gyro sent with the newest accelerometer (units and axes as the Android app sends them)
	void gyro_event(const SDL_GamepadSensorEvent& ev)
	{
		if (!g_gyroOn || !g_gyroPad || g_pads.empty() || ev.which != SDL_GetGamepadID(g_gyroPad))
			return;
		if (ev.sensor == SDL_SENSOR_ACCEL)
		{
			g_accel[0] = ev.data[0];
			g_accel[1] = ev.data[1];
			g_accel[2] = ev.data[2];
			return;
		}
		if (ev.sensor != SDL_SENSOR_GYRO)
			return;
		constexpr float g = 9.80665f;
		const auto ts = ev.sensor_timestamp ? std::chrono::steady_clock::time_point{std::chrono::nanoseconds(ev.sensor_timestamp)} : std::chrono::steady_clock::now();
		ControllerManager::instance().process_motion(g_pads[0].uuid, ts, ev.data[0], -ev.data[1], -ev.data[2], -g_accel[0] / g, g_accel[1] / g, g_accel[2] / g);
	}

	class RumbleCallbacks : public ControllerManager::ControllerCallbacks
	{
	  public:
		void vibrate_controller(std::string_view uuid, sint64 ms, sint32 amplitude) override
		{
			for (auto& p : g_pads)
				if (p.uuid == uuid)
					SDL_RumbleGamepad(p.gp, (Uint16)std::clamp(amplitude * 257, 0, 0xFFFF), (Uint16)std::clamp(amplitude * 257, 0, 0xFFFF), (Uint32)ms);
		}
		void cancel_controller_vibration(std::string_view uuid) override
		{
			for (auto& p : g_pads)
				if (p.uuid == uuid)
					SDL_RumbleGamepad(p.gp, 0, 0, 0);
		}
	};

	// hotkeys: Select + Start held 1.5 s quits, Select + R swaps the TV and GamePad pictures between the screens
	// Select + Start: a press opens or closes the in-game menu, holding them 1.5 s quits. Select + R swaps the screens.
	// While the menu is open the game gets no input; the d-pad or left stick moves, A (south) selects, B (east) closes.
	void poll_pads()
	{
		static Uint64 comboSince = 0;
		static bool comboQuit = false;
		static bool swapLatch = false;
		static Uint64 navNext = 0;
		static int navLast = 0; // which direction is held: 1 up 2 down 3 left 4 right
		static bool aLatch = true, bLatch = true;
		auto& cm = ControllerManager::instance();
		for (size_t i = 0; i < g_pads.size(); i++)
		{
			SDL_Gamepad* gp = g_pads[i].gp;
			auto btn = [&](SDL_GamepadButton b) { return SDL_GetGamepadButton(gp, b); };
			const bool select = btn(SDL_GAMEPAD_BUTTON_BACK);
			const bool start = btn(SDL_GAMEPAD_BUTTON_START);
			if (i == 0)
			{
				if (select && start)
				{
					g_hotkeyMask = true;
					if (!comboSince)
						comboSince = SDL_GetTicks();
					else if (!comboQuit && SDL_GetTicks() - comboSince > 1500)
					{
						comboQuit = true;
						log("Select + Start held: quitting");
						g_quit = true;
					}
				}
				else if (comboSince)
				{
					// let go before 1.5 s: the menu
					if (!comboQuit)
					{
						g_menuOpen = !g_menuOpen;
						if (g_menuOpen)
							g_menuSel = MI_Resume;
						aLatch = bLatch = true; // the buttons still down from before do not count
						menu_publish();
					}
					comboSince = 0;
					comboQuit = false;
				}
				if (!g_menuOpen && select && btn(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER))
				{
					g_hotkeyMask = true;
					if (!swapLatch)
					{
						swapLatch = true;
						auto& wi = WindowSystem::GetWindowInfo();
						const bool swapped = !wi.swap_screens;
						wi.set_keystate(static_cast<uint32>(WindowSystem::PlatformKeyCodes::TAB), swapped);
						wi.swap_screens = swapped;
						LatteOverlay_pushNotification(swapped ? "GamePad screen on top" : "TV screen on top", 2500);
					}
				}
				else
					swapLatch = false;
				if (g_menuOpen && !(select && start))
				{
					const float ly = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY) / 32767.0f, lx = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX) / 32767.0f;
					int dir = btn(SDL_GAMEPAD_BUTTON_DPAD_UP) || ly < -0.6f ? 1 : btn(SDL_GAMEPAD_BUTTON_DPAD_DOWN) || ly > 0.6f ? 2
						: btn(SDL_GAMEPAD_BUTTON_DPAD_LEFT) || lx < -0.6f ? 3 : btn(SDL_GAMEPAD_BUTTON_DPAD_RIGHT) || lx > 0.6f ? 4 : 0;
					const Uint64 now = SDL_GetTicks();
					if (dir && (dir != navLast || now >= navNext))
					{
						navNext = now + (dir != navLast ? 380 : 110);
						if (dir == 1)
							g_menuSel = (g_menuSel + MI_Count - 1) % MI_Count;
						else if (dir == 2)
							g_menuSel = (g_menuSel + 1) % MI_Count;
						else if (g_menuSel != MI_Restart && g_menuSel != MI_Quit && g_menuSel != MI_Resume && g_menuSel != MI_SaveState && g_menuSel != MI_LoadState && g_menuSel != MI_UndoLoad)
							menu_change(dir == 3 ? -1 : 1);
						menu_publish();
					}
					navLast = dir;
					const bool a = btn(SDL_GAMEPAD_BUTTON_SOUTH), b = btn(SDL_GAMEPAD_BUTTON_EAST);
					if (a && !aLatch)
						menu_change(0);
					if (b && !bLatch)
					{
						g_menuOpen = false;
						menu_publish();
					}
					aLatch = a;
					bLatch = b;
				}
				bool anyDown = false;
				for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++)
					anyDown |= btn((SDL_GamepadButton)b);
				if (!anyDown)
					g_hotkeyMask = false;
			}
			const bool masked = g_menuOpen || (i == 0 && g_hotkeyMask);
			const std::string& uuid = g_pads[i].uuid;
			for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && b <= 14; b++)
				cm.process_key_event(uuid, b, masked ? false : btn((SDL_GamepadButton)b));
			auto axis = [&](SDL_GamepadAxis a) { return masked ? 0.0f : std::clamp(SDL_GetGamepadAxis(gp, a) / 32767.0f, -1.0f, 1.0f); };
			cm.process_axis_event(uuid, WNA_AXIS_LX, axis(SDL_GAMEPAD_AXIS_LEFTX));
			cm.process_axis_event(uuid, WNA_AXIS_LY, axis(SDL_GAMEPAD_AXIS_LEFTY));
			cm.process_axis_event(uuid, WNA_AXIS_RX, axis(SDL_GAMEPAD_AXIS_RIGHTX));
			cm.process_axis_event(uuid, WNA_AXIS_RY, axis(SDL_GAMEPAD_AXIS_RIGHTY));
			cm.process_axis_event(uuid, WNA_AXIS_LTRIGGER, axis(SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
			cm.process_axis_event(uuid, WNA_AXIS_RTRIGGER, axis(SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
		}
	}

	void set_touch(InputManager::MouseInfo& info, int x, int y, bool down)
	{
		std::scoped_lock lock(info.m_mutex);
		info.position = {x, y};
		if (down && !info.left_down)
			info.left_down_toggle = true;
		info.left_down = down;
	}

	void update_window_size()
	{
		int w = 0, h = 0, pw = 0, ph = 0;
		SDL_GetWindowSize(g_window, &w, &h);
		SDL_GetWindowSizeInPixels(g_window, &pw, &ph);
		auto& wi = WindowSystem::GetWindowInfo();
		wi.width = pw;
		wi.height = ph;
		wi.phys_width = pw;
		wi.phys_height = ph;
		wi.dpi_scale = w > 0 ? (double)pw / w : 1.0;
	}

	// ---- audio: Cubeb (PipeWire/PulseAudio) ----
	void create_audio(bool tv, sint32 volume)
	{
		constexpr int AX_FRAMES_PER_GROUP = 4;
		std::unique_lock lock(g_audioMutex);
		auto& dev = tv ? g_tvAudio : g_padAudio;
		dev.reset();
		try
		{
			auto desc = std::make_shared<CubebAPI::CubebDeviceDescription>(nullptr, std::string(), std::wstring());
			dev = IAudioAPI::CreateDevice(IAudioAPI::AudioAPI::Cubeb, desc, 48000, 2, snd_core::AX_SAMPLES_PER_3MS_48KHZ * AX_FRAMES_PER_GROUP, 16);
			if (dev)
				dev->SetVolume(volume);
		}
		catch (const std::exception& e)
		{
			log(std::string("audio: ") + e.what());
		}
	}


	// ---- the game ----
	int prepare_title(const std::string& game)
	{
		fs::path launchPath;
		// a title ID: the first copy the title list knows
		if (game.size() == 16 && std::all_of(game.begin(), game.end(), ::isxdigit))
		{
			CafeTitleList::WaitForMandatoryScan();
			TitleInfo ti;
			if (!CafeTitleList::GetFirstByTitleId(std::stoull(game, nullptr, 16), ti))
			{
				log("title " + game + " is not in the games folders");
				return 2;
			}
			launchPath = ti.GetPath();
		}
		else
			launchPath = _utf8ToPath(game);
		TitleInfo launchTitle{launchPath};
		if (launchTitle.IsValid())
		{
			CafeTitleList::WaitForMandatoryScan();
			CafeTitleList::AddTitleFromPath(launchPath);
			TitleId baseTitleId;
			if (!CafeTitleList::FindBaseTitleId(launchTitle.GetAppTitleId(), baseTitleId))
			{
				log("the game's base files were not found (only an update or DLC?)");
				return 2;
			}
			if (CafeSystem::PrepareForegroundTitle(baseTitleId) != CafeSystem::PREPARE_STATUS_CODE::SUCCESS)
			{
				log("the game could not be prepared");
				return 5;
			}
			return 0;
		}
		CafeTitleFileType fileType = DetermineCafeSystemFileType(launchPath);
		if (fileType == CafeTitleFileType::RPX || fileType == CafeTitleFileType::ELF)
			return CafeSystem::PrepareForegroundTitleFromStandaloneRPX(launchPath) == CafeSystem::PREPARE_STATUS_CODE::SUCCESS ? 0 : 5;
		if (launchTitle.GetInvalidReason() == TitleInfo::InvalidReason::NO_DISC_KEY)
		{
			log("no disc key for this game: put the game's key in keys.txt (Settings > Keys)");
			return 3;
		}
		if (launchTitle.GetInvalidReason() == TitleInfo::InvalidReason::NO_TITLE_TIK)
		{
			log("this game has no title.tik");
			return 4;
		}
		log("not a Wii U game this can start: " + game);
		return 5;
	}

	fs::path code_cache_path()
	{
		return ActiveSettings::GetCachePath("codecache/{:016x}.bin", CafeSystem::GetForegroundTitleId());
	}

	// ---- --list: the games for the launcher ----
	int list_games()
	{
		init_emulator();
		CafeTitleList::WaitForMandatoryScan();
		while (CafeTitleList::IsScanning())
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		std::error_code ec;
		if (!g_opt.iconsDir.empty())
			fs::create_directories(_utf8ToPath(g_opt.iconsDir), ec);
		std::set<TitleId> seen;
		std::string json = "[\n";
		bool first = true;
		for (TitleId id : CafeTitleList::GetAllTitleIds())
		{
			GameInfo2 gi = CafeTitleList::GetGameInfo(id);
			if (!gi.IsValid() || gi.IsSystemDataTitle())
				continue;
			TitleId base = gi.GetBaseTitleId();
			if (!seen.insert(base).second)
				continue;
			TitleInfo ti;
			if (!CafeTitleList::GetFirstByTitleId(base, ti))
				continue;
			std::string name;
			if (!GetConfig().GetGameListCustomName(base, name))
				name = ti.GetMetaTitleName();
			// the icon: meta/iconTex.tga, as is (the launcher reads TGA)
			if (!g_opt.iconsDir.empty())
			{
				fs::path iconPath = _utf8ToPath(g_opt.iconsDir) / fmt::format("{:016x}.tga", base);
				if (!fs::exists(iconPath, ec))
				{
					std::string mnt = TitleInfo::GetUniqueTempMountingPath();
					if (ti.Mount(mnt, "", FSC_PRIORITY_BASE))
					{
						if (auto tga = fsc_extractFile((mnt + "/meta/iconTex.tga").c_str()); tga && tga->size() > 16)
							std::ofstream(iconPath, std::ios::binary).write((const char*)tga->data(), tga->size());
						ti.Unmount(mnt);
					}
				}
			}
			auto esc = [](const std::string& s) {
				std::string o;
				for (char c : s)
				{
					if (c == '"' || c == '\\')
						o += '\\', o += c;
					else if ((unsigned char)c < 0x20)
						o += fmt::format("\\u{:04x}", (int)c);
					else
						o += c;
				}
				return o;
			};
			json += fmt::format("{}  {{\"title_id\": \"{:016x}\", \"name\": \"{}\", \"path\": \"{}\", \"version\": {}, \"dlc\": {}, \"region\": {}}}",
				first ? "" : ",\n", base, esc(name), esc(_pathToUtf8(ti.GetPath())), gi.GetVersion(), gi.GetAOCVersion(), (int)gi.GetRegion());
			first = false;
		}
		json += "\n]\n";
		std::ofstream out(_utf8ToPath(g_opt.listOut), std::ios::trunc);
		out << json;
		return out ? 0 : 1;
	}
}

namespace
{
	// ---- graphic packs and patches: the launcher's "Patches" page ----
	// launcher.ini: <tid>.pack:<pack path>=1|0 (on/off) and <tid>.packpreset:<pack path>|<category>=<preset name>
	std::string pack_field(std::string v)
	{
		for (char& c : v)
			if (c == '\t' || c == '\n' || c == '\r')
				c = ' ';
		return v;
	}

	int list_packs()
	{
		init_emulator();
		GraphicPack2::LoadAll();
		const uint64 tid = std::stoull(g_opt.packsTid, nullptr, 16);
		std::string out;
		for (const auto& gp : GraphicPack2::GetGraphicPacks())
		{
			if (!gp->ContainsTitleId(tid))
				continue;
			out += fmt::format("P\t{}\t{}\t{}\t{}\n", pack_field(gp->GetVirtualPath()), pack_field(gp->GetName()), gp->IsDefaultEnabled() ? 1 : 0,
				pack_field(gp->GetDescription()));
			std::vector<std::string> order;
			auto cats = gp->GetCategorizedPresets(order);
			for (const auto& cat : order)
			{
				auto it = cats.find(cat);
				if (it == cats.end() || it->second.empty())
					continue;
				out += fmt::format("C\t{}\t{}\n", pack_field(cat), pack_field(gp->GetActivePreset(cat)));
				for (const auto& preset : it->second)
					out += fmt::format("O\t{}\n", pack_field(preset->name));
			}
		}
		std::ofstream f(_utf8ToPath(g_opt.packsOut), std::ios::trunc);
		f << out;
		return f ? 0 : 1;
	}

	// the player's choices from the launcher, before the game's packs are activated
	void apply_user_packs()
	{
		const auto kv = ini_load();
		const std::string packPrefix = g_tid + ".pack:", presetPrefix = g_tid + ".packpreset:";
		const uint64 tid = CafeSystem::GetForegroundTitleId();
		for (const auto& gp : GraphicPack2::GetGraphicPacks())
		{
			if (!gp->ContainsTitleId(tid))
				continue;
			if (auto it = kv.find(packPrefix + gp->GetVirtualPath()); it != kv.end())
			{
				gp->SetEnabled(it->second == "1");
				log(fmt::format("pack {}: {}", gp->GetVirtualPath(), it->second == "1" ? "on" : "off"));
			}
			for (auto it = kv.lower_bound(presetPrefix + gp->GetVirtualPath() + "|"); it != kv.end(); ++it)
			{
				const std::string head = presetPrefix + gp->GetVirtualPath() + "|";
				if (it->first.compare(0, head.size(), head) != 0)
					break;
				const std::string cat = it->first.substr(head.size());
				if (gp->SetActivePreset(cat, it->second))
					log(fmt::format("pack {}: {} = {}", gp->GetVirtualPath(), cat.empty() ? "preset" : cat, it->second));
			}
		}
	}
}

int main(int argc, char** argv)
{
	for (int i = 1; i < argc; i++)
	{
		std::string a = argv[i];
		auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
		if (a == "--games-dir")
			g_opt.gameDirs.push_back(next());
		else if (a == "--no-bottom")
			g_opt.bottom = false;
		else if (a == "--pad-audio")
			g_opt.padAudio = true;
		else if (a == "--labels-ab")
			g_opt.labelsAB = true;
		else if (a == "--windowed")
			g_opt.windowed = true;
		else if (a == "--no-code-cache")
			g_opt.codeCache = false;
		else if (a == "--graphics")
			g_opt.graphics = next();
		else if (a == "--list")
			g_opt.listOut = next();
		else if (a == "--packs")
		{
			g_opt.packsTid = next();
			g_opt.packsOut = next();
		}
		else if (a == "--icons")
			g_opt.iconsDir = next();
		else if (!a.empty() && a[0] != '-')
			g_opt.game = a;
		else
		{
			fprintf(stderr, "wiiu-run: unknown option %s\n", a.c_str());
			return 64;
		}
	}
	// Graphics: Accurate turns off Fractal's GPU shortcuts that can leave stale textures, depth or barriers behind (flicker)
	if (g_opt.graphics == "accurate" && !getenv("WIIU_NATIVE_TUNABLES"))
		setenv("WIIU_NATIVE_TUNABLES", "accurate_barriers=1,depth_store_none=0,frag_only_barriers=0,tex_sync_skip_superseded=0,tex_sync_batch_slices=0,"
			"bufcache_mark_skip=0,vk_mark_ds_cache=0,vk_dedup_ds=0,selfdep_keep=0,selfdep_copy_max_per_frame=1000000,nan_bits=1,nan_clamp=1", 1);
	set_paths(argv[0]);
	LinuxWindowSystem::Hooks hooks;
	hooks.surfaceExtensions = sdl_surface_extensions;
	hooks.createSurface = sdl_create_surface;
	hooks.publishPadFrame = publish_pad_frame;
	hooks.drawOverlay = draw_menu;
	LinuxWindowSystem::SetHooks(hooks);

	if (!g_opt.listOut.empty())
		quit_now(list_games());
	if (!g_opt.packsOut.empty())
		quit_now(list_packs());
	if (g_opt.game.empty())
	{
		fprintf(stderr, "usage: wiiu-run [options] <game>\n");
		return 64;
	}

	signal(SIGTERM, [](int) { g_quit = true; });
	signal(SIGINT, [](int) { g_quit = true; });
	SDL_SetHint(SDL_HINT_APP_NAME, "Wii U Native");
	SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
	SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
	SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
	// Game Mode (gamescope): its Xwayland, like the other games
	if (getenv("GAMESCOPE_WAYLAND_DISPLAY") && getenv("DISPLAY") && !getenv("SDL_VIDEODRIVER"))
		SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "x11");
	// the controller Steam hides is left alone: SDL opening it (HIDAPI) stopped Steam's controller from working on the Thor.
	// WIIU_NATIVE_GYRO_HIDDEN=1 still tries it, for gyro from the hidden controller
	if (const char* gh = getenv("WIIU_NATIVE_GYRO_HIDDEN"); gh && *gh == '1')
		gyro_parse_hidden();
	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS | SDL_INIT_SENSOR))
	{
		log(std::string("SDL_Init: ") + SDL_GetError());
		return 6;
	}

	init_emulator();
	ControllerManager::instance().set_controller_callbacks(std::make_shared<RumbleCallbacks>());

	int rc = prepare_title(g_opt.game);
	if (rc != 0)
	{
		SDL_Quit();
		quit_now(rc);
	}
	log(fmt::format("{} ({:016x}, v{})", CafeSystem::GetForegroundTitleName(), CafeSystem::GetForegroundTitleId(), CafeSystem::GetForegroundTitleVersion()));
	if (g_opt.codeCache)
		PPCRecompilerWarm_Load(code_cache_path());
	g_tid = fmt::format("{:016x}", CafeSystem::GetForegroundTitleId());
	g_set.volume = std::clamp(atoi(game_setting("volume", "100").c_str()), 0, 100);
	g_set.audioBuffer = std::clamp(atoi(game_setting("audio_buffer", "4").c_str()), 1, 16);
	g_set.padAudio = g_opt.padAudio;
	g_set.fpsCounter = game_setting("fps_counter", "0") == "1";
	g_gyroOn = game_setting("gyro", "1") != "0";
	g_set.bottomFill = game_setting("bottom_fill", "1") != "0";
	g_bottom.SetFill(g_set.bottomFill);
	g_set.graphics = g_opt.graphics;
	g_set.stretch = game_setting("audio_stretch", "1") != "0";
	g_set.tvRes = game_setting("tv_res", "720");
	g_set.gpuMode = game_setting("gpu_mode", "auto");
	g_set.vsync = game_setting("vsync", "smooth");
	g_set.vsyncStart = g_set.vsync;
	// Smooth: Mailbox (falls back to Immediate): the GPU thread never waits for the display. Vsync: classic FIFO
	GetConfig().vsync = g_set.vsync == "fifo" ? 1 : 2;
	if (const char* vs = getenv("WIIU_NATIVE_VSYNC"); vs && *vs)
		GetConfig().vsync = atoi(vs);
	g_set.tvResStart = g_set.tvRes;
	g_set.gpuModeStart = g_set.gpuMode;
	AudioStretch::SetEnabled(g_set.stretch);
	IAudioAPI::SetAudioDelay(g_set.audioBuffer);
	// GPU mode, before the Vulkan driver reads its environment: tiled = Turnip's normal tiled rendering (GMEM),
	// direct = straight to memory (TU_DEBUG=sysmem), auto = the game profile's choice (Fractal: direct unless it says otherwise)
	if (g_set.gpuMode == "tiled")
		setenv("WIIU_NATIVE_NO_TU_SYSMEM", "1", 1);
	else if (g_set.gpuMode == "direct")
	{
		const char* prev = getenv("TU_DEBUG");
		if (!prev || !strstr(prev, "sysmem"))
			setenv("TU_DEBUG", (prev && *prev) ? (std::string(prev) + ",sysmem").c_str() : "sysmem", 1);
	}
	// the graphic packs (the ones on by default fix games; the TV resolution picks a preset of the game's resolution pack)
	GraphicPack2::LoadAll();
	apply_user_packs();
	apply_tv_resolution(g_set.tvRes);
	apply_fps();
	log(fmt::format("graphics {}, audio buffer {} blocks, volume {}%, sound stretching {}, TV {}, GPU mode {}, vsync setting {}", g_opt.graphics, g_set.audioBuffer, g_set.volume,
		g_set.stretch ? "on" : "off", g_set.tvRes, g_set.gpuMode, (int)GetConfig().vsync.GetValue()));

	// the TV window (the top screen)
	SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_RESIZABLE;
	if (!g_opt.windowed)
		flags |= SDL_WINDOW_FULLSCREEN;
	g_window = SDL_CreateWindow(fmt::format("{} - Wii U Native", CafeSystem::GetForegroundTitleName()).c_str(), 1280, 720, flags);
	if (!g_window)
	{
		log(std::string("window: ") + SDL_GetError());
		quit_now(6);
	}
	SDL_HideCursor();
	auto& wi = WindowSystem::GetWindowInfo();
	wi.is_fullscreen = !g_opt.windowed;
	wi.app_active = true;
	wi.window_main.surface = g_window;
	wi.canvas_main.surface = g_window;
	update_window_size();

	try
	{
		if (!InitializeGlobalVulkan())
			throw std::runtime_error("no Vulkan driver");
		g_renderer = std::make_unique<VulkanRenderer>();
		int w, h;
		WindowSystem::GetWindowPhysSize(w, h);
		VulkanRenderer::GetInstance()->InitializeSurface({w, h}, true);
	}
	catch (const std::exception& e)
	{
		log(std::string("Vulkan: ") + e.what());
		quit_now(6);
	}

	refresh_pads();
	wi.set_keystatesup();
	create_audio(true, g_set.volume);
	if (g_set.padAudio)
		create_audio(false, g_set.volume);
	menu_publish();

	// the GamePad screen: the bottom screen through the helper
	if (g_opt.bottom)
		g_bottom.Start();

	CafeSystem::LaunchForegroundTitle();
	log("running");

	Uint64 lastSave = SDL_GetTicks();
	bool padSurface = false;
	while (!g_quit)
	{
		SDL_Event e;
		while (SDL_PollEvent(&e))
		{
			switch (e.type)
			{
			case SDL_EVENT_QUIT:
				g_quit = true;
				break;
			case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
			case SDL_EVENT_WINDOW_RESIZED:
				update_window_size();
				break;
			case SDL_EVENT_WINDOW_FOCUS_GAINED:
				wi.app_active = true;
				break;
			case SDL_EVENT_WINDOW_FOCUS_LOST:
				wi.app_active = false;
				break;
			case SDL_EVENT_GAMEPAD_ADDED:
			case SDL_EVENT_GAMEPAD_REMOVED:
				refresh_pads();
				break;
			case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
				gyro_event(e.gsensor);
				break;
			case SDL_EVENT_KEY_DOWN:
				if (e.key.key == SDLK_F11)
				{
					wi.is_fullscreen = !wi.is_fullscreen;
					SDL_SetWindowFullscreen(g_window, wi.is_fullscreen);
				}
				else if (e.key.key == SDLK_ESCAPE && (e.key.mod & SDL_KMOD_SHIFT))
					g_quit = true;
				else if (e.key.key == SDLK_F1 || (e.key.key == SDLK_ESCAPE && g_menuOpen))
				{
					g_menuOpen = !g_menuOpen;
					menu_publish();
				}
				else if (g_menuOpen && (e.key.key == SDLK_UP || e.key.key == SDLK_DOWN))
				{
					g_menuSel = (g_menuSel + (e.key.key == SDLK_UP ? MI_Count - 1 : 1)) % MI_Count;
					menu_publish();
				}
				else if (g_menuOpen && (e.key.key == SDLK_LEFT || e.key.key == SDLK_RIGHT))
					menu_change(e.key.key == SDLK_LEFT ? -1 : 1);
				else if (g_menuOpen && e.key.key == SDLK_RETURN)
					menu_change(0);
				else if (e.key.key == SDLK_TAB)
					wi.set_keystate(static_cast<uint32>(WindowSystem::PlatformKeyCodes::TAB), true);
				break;
			case SDL_EVENT_KEY_UP:
				if (e.key.key == SDLK_TAB)
					wi.set_keystate(static_cast<uint32>(WindowSystem::PlatformKeyCodes::TAB), false);
				break;
			case SDL_EVENT_FINGER_DOWN:
			case SDL_EVENT_FINGER_MOTION:
			case SDL_EVENT_FINGER_UP:
			case SDL_EVENT_FINGER_CANCELED:
			{
				int pw = wi.phys_width, ph = wi.phys_height;
				const bool down = e.type == SDL_EVENT_FINGER_DOWN || e.type == SDL_EVENT_FINGER_MOTION;
				set_touch(InputManager::instance().m_main_touch, (int)(e.tfinger.x * pw), (int)(e.tfinger.y * ph), down);
				break;
			}
			case SDL_EVENT_MOUSE_BUTTON_DOWN:
			case SDL_EVENT_MOUSE_BUTTON_UP:
				if (e.button.button == SDL_BUTTON_LEFT && e.button.which != SDL_TOUCH_MOUSEID)
					set_touch(InputManager::instance().m_main_mouse, (int)(e.button.x * wi.dpi_scale), (int)(e.button.y * wi.dpi_scale), e.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
				break;
			case SDL_EVENT_MOUSE_MOTION:
				if ((e.motion.state & SDL_BUTTON_LMASK) && e.motion.which != SDL_TOUCH_MOUSEID)
					set_touch(InputManager::instance().m_main_mouse, (int)(e.motion.x * wi.dpi_scale), (int)(e.motion.y * wi.dpi_scale), true);
				break;
			default:
				break;
			}
		}
		poll_pads();

		// the bottom screen: once its window is up, the GamePad picture goes there; its touches are the GamePad's
		if (g_opt.bottom)
		{
			int fw, fh;
			if (!padSurface && g_bottom.Ready(fw, fh))
			{
				wi.pad_offscreen = true;
				wi.canvas_pad.surface = (void*)g_window; // not used for an off-screen GamePad, but must not be null
				wi.pad_width = wi.phys_pad_width = fw;
				wi.pad_height = wi.phys_pad_height = fh;
				wi.pad_dpi_scale = 1.0;
				wi.pad_open = true;
				try
				{
					VulkanRenderer::GetInstance()->InitializeSurface({fw, fh}, false);
					padSurface = true;
					log(fmt::format("GamePad screen on the bottom screen ({}x{}, {})", fw, fh, g_bottom.Where()));
				}
				catch (const std::exception& ex)
				{
					log(std::string("GamePad screen: ") + ex.what());
					wi.pad_open = false;
					g_opt.bottom = false;
				}
			}
			if (padSurface)
			{
				BottomLink::Touch t;
				while (g_bottom.NextTouch(t))
					set_touch(InputManager::instance().m_pad_touch, t.x, t.y, t.down);
				if (g_bottom.Gone())
				{
					log("the bottom screen window closed");
					VulkanRenderer::GetInstance()->StopUsingPadAndWait();
					wi.pad_open = false;
					padSurface = false;
					g_opt.bottom = false;
				}
			}
			else if (g_bottom.Failed())
			{
				log("no bottom screen: Select + R shows the GamePad picture on the top screen");
				g_opt.bottom = false;
			}
		}

		// the code cache is written now and then, so a crash does not lose it
		if (g_opt.codeCache && SDL_GetTicks() - lastSave > 60'000)
		{
			lastSave = SDL_GetTicks();
			PPCRecompilerWarm_Save(code_cache_path());
		}
		SDL_Delay(4);
	}

	log("quitting");
	if (g_opt.codeCache)
	{
		size_t known, ahead, waiting;
		PPCRecompilerWarm_Stats(known, ahead, waiting);
		if (PPCRecompilerWarm_Save(code_cache_path()))
			log(fmt::format("code cache: {} functions saved for the next start ({} were translated ahead this time)", known, ahead));
	}
	g_bottom.Stop();
	// the emulated system's shutdown writes the play time and closes the caches; if it hangs, the process ends anyway
	std::thread([] {
		std::this_thread::sleep_for(std::chrono::seconds(8));
		fprintf(stderr, "wiiu-run: shutdown took too long, leaving\n");
		_exit(g_exitCode);
	}).detach();
	CafeSystem::ShutdownTitle();
	quit_now(g_exitCode);
}
