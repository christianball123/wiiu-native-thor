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
#include "gui/linuxgui/LinuxWindowSystem.h"
#include "Cafe/Filesystem/fsc.h"

#include "bottom_link.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <csignal>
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
		std::string listOut, iconsDir;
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

	void publish_pad_frame(const void* pixels, uint32 w, uint32 h, uint32 pitch, bool bgra)
	{
		g_bottom.PublishFrame(pixels, w, h, pitch, bgra);
	}

	// ---- controllers: SDL gamepads -> the core's "Android" input API (ControllerManager) ----
	struct Pad
	{
		SDL_Gamepad* gp;
		std::string uuid;
	};
	std::vector<Pad> g_pads;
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
		int n = 0;
		SDL_JoystickID* ids = SDL_GetGamepads(&n);
		std::vector<ControllerManager::ControllerInfo> infos;
		for (int i = 0; i < n; i++)
		{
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
		ControllerManager::instance().set_controllers(infos);
		apply_mappings();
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
	void poll_pads()
	{
		static Uint64 quitHeldSince = 0;
		static bool swapLatch = false;
		auto& cm = ControllerManager::instance();
		for (size_t i = 0; i < g_pads.size(); i++)
		{
			SDL_Gamepad* gp = g_pads[i].gp;
			const bool select = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_BACK);
			const bool start = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_START);
			const bool r = SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
			if (i == 0)
			{
				if (select && start)
				{
					g_hotkeyMask = true;
					if (!quitHeldSince)
						quitHeldSince = SDL_GetTicks();
					else if (SDL_GetTicks() - quitHeldSince > 1500)
					{
						log("Select + Start held: quitting");
						g_quit = true;
					}
				}
				else
					quitHeldSince = 0;
				if (select && r)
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
				bool anyDown = false;
				for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++)
					anyDown |= SDL_GetGamepadButton(gp, (SDL_GamepadButton)b);
				if (!anyDown)
					g_hotkeyMask = false;
			}
			const bool masked = i == 0 && g_hotkeyMask;
			const std::string& uuid = g_pads[i].uuid;
			for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && b <= 14; b++)
			{
				bool down = SDL_GetGamepadButton(gp, (SDL_GamepadButton)b);
				if (masked)
					down = false;
				cm.process_key_event(uuid, b, down);
			}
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
		else if (a == "--list")
			g_opt.listOut = next();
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
	set_paths(argv[0]);
	LinuxWindowSystem::Hooks hooks;
	hooks.surfaceExtensions = sdl_surface_extensions;
	hooks.createSurface = sdl_create_surface;
	hooks.publishPadFrame = publish_pad_frame;
	LinuxWindowSystem::SetHooks(hooks);

	if (!g_opt.listOut.empty())
		quit_now(list_games());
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
	if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS))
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
	create_audio(true, 100);
	if (g_opt.padAudio)
		create_audio(false, 100);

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
			case SDL_EVENT_KEY_DOWN:
				if (e.key.key == SDLK_F11)
				{
					wi.is_fullscreen = !wi.is_fullscreen;
					SDL_SetWindowFullscreen(g_window, wi.is_fullscreen);
				}
				else if (e.key.key == SDLK_ESCAPE && (e.key.mod & SDL_KMOD_SHIFT))
					g_quit = true;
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
		_exit(0);
	}).detach();
	CafeSystem::ShutdownTitle();
	quit_now(0);
}
