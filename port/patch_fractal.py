#!/usr/bin/env python3
"""Wii U Native for Linux: turns a checkout of Fractal (dfdx047/Fractal, the Android Wii U emulator forked from Cemu)
into a Linux aarch64 build.

    python3 port/patch_fractal.py <fractal checkout>

1. copies port/tree/ over the checkout (new files, and the few files that are replaced whole), and
2. makes the small edits below to Fractal's own files.

Every edit names the exact text it replaces. If Fractal changes that text, the script stops with the file and the edit's
name, so a build never goes out with an edit silently missing (CI then keeps the last good release).
"""
import os
import shutil
import sys

ROOT = sys.argv[1] if len(sys.argv) > 1 else "."
HERE = os.path.dirname(os.path.abspath(__file__))
failures = []


def edit(path, name, old, new, count=1):
    p = os.path.join(ROOT, path)
    with open(p, encoding="utf-8") as f:
        text = f.read()
    n = text.count(old)
    if n == 0 and new and new in text:
        return  # applied before
    if n != count:
        failures.append(f"{path}: '{name}' expected {count} match(es), found {n}")
        return
    with open(p, "w", encoding="utf-8") as f:
        f.write(text.replace(old, new))


def append(path, name, marker, text):
    p = os.path.join(ROOT, path)
    with open(p, encoding="utf-8") as f:
        cur = f.read()
    if marker in cur:
        return
    with open(p, "a", encoding="utf-8") as f:
        f.write(text)


# ---- 1. our files -----------------------------------------------------------------------------------------------
tree = os.path.join(HERE, "tree")
for base, _, files in os.walk(tree):
    for fn in files:
        src = os.path.join(base, fn)
        dst = os.path.join(ROOT, os.path.relpath(src, tree))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)

# ---- 2. build: vcpkg for linux arm64, no Android NDK, no adrenotools, our frontend instead of the APK ----------------
edit("CMakeLists.txt", "vcpkg toolchain",
     """	set(ENV{ANDROID_NDK_HOME} ${ANDROID_NDK})
	set(ENV{VCPKG_ROOT} "${CMAKE_CURRENT_SOURCE_DIR}/dependencies/vcpkg")
	set(VCPKG_TARGET_ANDROID ON)
	include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/vcpkg_android.cmake")""",
     """	# Wii U Native for Linux: vcpkg's own toolchain for the host (arm64-linux), no Android NDK
	set(ENV{VCPKG_ROOT} "${CMAKE_CURRENT_SOURCE_DIR}/dependencies/vcpkg")
	if(NOT VCPKG_TARGET_TRIPLET)
		set(VCPKG_TARGET_TRIPLET "arm64-linux" CACHE STRING "")
	endif()
	set(CMAKE_TOOLCHAIN_FILE "${CMAKE_CURRENT_SOURCE_DIR}/dependencies/vcpkg/scripts/buildsystems/vcpkg.cmake" CACHE STRING "")""")
edit("CMakeLists.txt", "no adrenotools",
     'add_subdirectory("dependencies/libadrenotools" EXCLUDE_FROM_ALL)',
     'if(ANDROID)\n\tadd_subdirectory("dependencies/libadrenotools" EXCLUDE_FROM_ALL)\nendif()')
edit("vcpkg.json", "boost-iostreams everywhere",
     '''    {
      "name": "boost-iostreams",
      "platform": "android"
    },''', '''    "boost-iostreams",''')
edit("vcpkg.json", "boost-stacktrace everywhere",
     '''    {
      "name": "boost-stacktrace",
      "platform": "android"
    },''', '''    "boost-stacktrace",''')
edit("vcpkg.json", "boost-context everywhere",
     '''    {
      "name": "boost-context",
      "platform": "android"
    },''', '''    "boost-context",''')
edit("src/CMakeLists.txt", "no android surface", "add_compile_definitions(VK_USE_PLATFORM_ANDROID_KHR)\n", "")
edit("src/CMakeLists.txt", "linux frontend", "add_subdirectory(android/app/src/main/cpp)", "add_subdirectory(linux)")
edit("src/gui/CMakeLists.txt", "linux window system",
     "add_subdirectory(androidgui)\ntarget_link_libraries(CemuGui INTERFACE CemuAndroidGui)",
     "add_subdirectory(linuxgui)\ntarget_link_libraries(CemuGui INTERFACE CemuLinuxGui)")
edit("src/Common/CMakeLists.txt", "no liblog", "target_link_libraries(CemuCommon PRIVATE Boost::iostreams log)",
     "target_link_libraries(CemuCommon PRIVATE Boost::iostreams)")
edit("src/Cafe/CMakeLists.txt", "no adrenotools link", "target_link_libraries(CemuCafe PRIVATE adrenotools xbyak_aarch64)",
     "target_link_libraries(CemuCafe PRIVATE xbyak_aarch64)\ntarget_sources(CemuCafe PRIVATE HW/Espresso/Recompiler/PPCRecompilerWarm.cpp)")

edit("src/Common/precompiled.h", "filesystem shim everywhere (fsc.h uses it)",
     """#if BOOST_PLAT_ANDROID
#include "Common/android/FilesystemAndroid.h"
#endif // BOOST_PLAT_ANDROID""", '#include "Common/android/FilesystemAndroid.h"')

# ---- 3. logging and platform info without Android's liblog ----------------------------------------------------------
edit("src/Cemu/Logging/CemuLogging.cpp", "log include", "#include <android/log.h>", "")
edit("src/Cemu/Logging/CemuLogging.cpp", "log to stderr",
     '	__android_log_write(ANDROID_LOG_INFO, "Cemu", std::string(text).c_str());',
     '	if (getenv("WIIU_NATIVE_LOG_STDERR")) { fwrite(text.data(), 1, text.size(), stderr); if (new_line) fputc(\'\\n\', stderr); }')
edit("src/Common/ExceptionHandler/ExceptionHandler.cpp", "crash log include", "#include <android/log.h>", "")
edit("src/Common/ExceptionHandler/ExceptionHandler.cpp", "crash log line 1",
     '            if (!line.empty())\n                __android_log_write(ANDROID_LOG_ERROR, "Cemu", line.c_str());',
     '            if (!line.empty())\n                fprintf(stderr, "%s\\n", line.c_str());')
edit("src/Common/ExceptionHandler/ExceptionHandler.cpp", "crash log line 2",
     '        __android_log_write(ANDROID_LOG_ERROR, "Cemu", line.c_str());',
     '        fprintf(stderr, "%s\\n", line.c_str());')
edit("src/Cafe/CafeSystem.cpp", "api level include", "#include <android/api-level.h>", "#include <sys/utsname.h>")
edit("src/Cafe/CafeSystem.cpp", "platform string",
     '        buffer = fmt::format("Android (API level {})", android_get_device_api_level());;',
     '        { struct utsname u{}; uname(&u); buffer = fmt::format("Linux {} {} (Wii U Native for Linux)", u.release, u.machine); }')

for f in ("src/Common/cpu_features.cpp", "src/Cafe/HW/Latte/Core/LattePerfLog.cpp"):
    edit(f, "no Android system properties", "#include <sys/system_properties.h>", '#include "Common/linux/system_properties_shim.h"')

# ---- 4. ARMv8 CRC32 page hashing on Linux too (Fractal enables it for Android aarch64 only) ---------------------------
edit("src/Cafe/HW/Latte/Core/LatteBufferCache.cpp", "crc32 on linux",
     "#if defined(__aarch64__) && defined(__ANDROID__)", "#if defined(__aarch64__) && (defined(__ANDROID__) || defined(__linux__))", count=4)

# ---- 5. Vulkan: the system loader (Mesa Turnip on ArmadaOS), surfaces from our windows, an off-screen GamePad --------
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.cpp", "adrenotools include",
     "#include <adrenotools/driver.h>", "#ifdef __ANDROID__\n#include <adrenotools/driver.h>\n#endif")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.cpp", "no custom driver on linux",
     """void* load_custom_driver()
{
	std::optional<std::string> driver_path = get_custom_driver_path();
""", """void* load_custom_driver()
{
#ifndef __ANDROID__
	// Linux: the system's Vulkan driver (Mesa Turnip on ArmadaOS). Fractal's Turnip setting still applies to it: TU_DEBUG=sysmem
	// unless the game profile says otherwise (Adreno: faster in most games, and Breath of the Wild no longer hangs the GPU at boot)
	if (!getenv("WIIU_NATIVE_NO_TU_SYSMEM") && g_current_game_profile->GetTurnipSysmem().value_or(true))
	{
		const char* prev = getenv("TU_DEBUG");
		if (!prev || !strstr(prev, "sysmem"))
		{
			std::string flags = (prev && *prev) ? std::string(prev) + ",sysmem" : std::string("sysmem");
			setenv("TU_DEBUG", flags.c_str(), 1);
			cemuLog_log(LogType::Force, "Vulkan: TU_DEBUG={} (game profile turnipSysmem)", flags);
		}
	}
	return nullptr;
#endif
	std::optional<std::string> driver_path = get_custom_driver_path();
""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.cpp", "guard adrenotools call",
     """	void* vulkan_so = adrenotools_open_libvulkan(""", """#ifndef __ANDROID__
	void* vulkan_so = nullptr;
#else
	void* vulkan_so = adrenotools_open_libvulkan(""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.cpp", "guard adrenotools call end",
     """		CUSTOM_DRIVER_LIB_NAME,
		nullptr,
		nullptr);""", """		CUSTOM_DRIVER_LIB_NAME,
		nullptr,
		nullptr);
#endif""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanAPI.h", "no android surface fn", "VKFUNC_INSTANCE(vkCreateAndroidSurfaceKHR);", "")

edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.cpp", "surface extensions (device list)",
     """	requiredExtensions.emplace_back(VK_KHR_SURFACE_EXTENSION_NAME);
	requiredExtensions.emplace_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);""",
     """	requiredExtensions.emplace_back(VK_KHR_SURFACE_EXTENSION_NAME);
	for (const char* ext : WindowSystem::GetVulkanSurfaceExtensions())
		requiredExtensions.emplace_back(ext);""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.cpp", "surface extensions (instance)",
     """	requiredInstanceExtensions.emplace_back(VK_KHR_SURFACE_EXTENSION_NAME);
	requiredInstanceExtensions.emplace_back(VK_KHR_ANDROID_SURFACE_EXTENSION_NAME);""",
     """	requiredInstanceExtensions.emplace_back(VK_KHR_SURFACE_EXTENSION_NAME);
	for (const char* ext : WindowSystem::GetVulkanSurfaceExtensions())
		requiredInstanceExtensions.emplace_back(ext);""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.cpp", "surface creation",
     """VkSurfaceKHR VulkanRenderer::CreateAndroidSurface(VkInstance instance, ANativeWindow* window)
{
    VkAndroidSurfaceCreateInfoKHR sci{};
    sci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
    sci.flags = 0;
    sci.window = window;

    VkSurfaceKHR result;
    VkResult err;
    if ((err = vkCreateAndroidSurfaceKHR(instance, &sci, nullptr, &result)) != VK_SUCCESS)
    {
		cemuLog_log(LogType::Force, "Cannot create an Android Vulkan surface: {}", (sint32)err);
        throw std::runtime_error(fmt::format("Cannot create an Android Vulkan surface: {}", err));
    }

    return result;
}

VkSurfaceKHR VulkanRenderer::CreateFramebufferSurface(VkInstance instance, struct WindowSystem::WindowHandleInfo& windowInfo, ANativeWindow** nativeWindow)
{
	auto window = static_cast<ANativeWindow*>(windowInfo.surface.load());
	VkSurfaceKHR surface = CreateAndroidSurface(instance, window);
""", """VkSurfaceKHR VulkanRenderer::CreateFramebufferSurface(VkInstance instance, struct WindowSystem::WindowHandleInfo& windowInfo, void** nativeWindow)
{
	// Linux: the frontend's window (X11 or Wayland, through SDL) makes the surface
	void* window = windowInfo.surface.load();
	uint64 surfaceHandle = 0;
	if (!WindowSystem::CreateVulkanSurface(instance, windowInfo, &surfaceHandle) || surfaceHandle == 0)
	{
		cemuLog_log(LogType::Force, "Cannot create a Vulkan surface for the window");
		throw std::runtime_error("Cannot create a Vulkan surface for the window");
	}
	VkSurfaceKHR surface = (VkSurfaceKHR)surfaceHandle;
""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h", "header: no android surface",
     "	static VkSurfaceKHR CreateAndroidSurface(VkInstance instance, ANativeWindow* window);\n", "")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h", "header: surface fn",
     "struct WindowSystem::WindowHandleInfo& windowInfo, ANativeWindow** nativeWindow = nullptr);",
     "struct WindowSystem::WindowHandleInfo& windowInfo, void** nativeWindow = nullptr);")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/SwapchainInfoVk.h", "header include", "#include <android/native_window.h>\n", "")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/SwapchainInfoVk.h", "window type", "	ANativeWindow* m_currentWindow = nullptr;",
     """	void* m_currentWindow = nullptr;

public:
	// Wii U Native for Linux: the GamePad picture goes to the bottom-screen helper (another process, on another display)
	// instead of a window of ours. The "swapchain" is then a ring of plain images; presenting one copies it to a buffer the
	// CPU reads, and the finished frames are handed to the frontend (WindowSystem::PublishPadFrame).
	bool m_offscreen = false;
	struct OffscreenSlot
	{
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory imageMemory = VK_NULL_HANDLE;
		VkBuffer buffer = VK_NULL_HANDLE;
		VkDeviceMemory bufferMemory = VK_NULL_HANDLE;
		void* mapped = nullptr;
		uint64 pendingCmdBufferId = 0; // command buffer that copies the image into the buffer (0: nothing pending)
		bool pending = false;
	};
	std::vector<OffscreenSlot> m_offscreenSlots;
	void CreateOffscreen();
	void CleanupOffscreen();
	void PublishFinishedOffscreenFrames(bool wait);""")

edit("src/Cafe/HW/Latte/Renderer/Vulkan/SwapchainInfoVk.cpp", "ctor: no surface for the off-screen pad",
     """	m_surface = renderer->CreateFramebufferSurface(m_instance, windowHandleInfo, &m_currentWindow);
}""", """	m_offscreen = !mainWindow && WindowSystem::GetWindowInfo().pad_offscreen;
	if (m_offscreen)
		return;
	m_surface = renderer->CreateFramebufferSurface(m_instance, windowHandleInfo, &m_currentWindow);
}""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/SwapchainInfoVk.cpp", "create: off-screen",
     """	if (surfaceWasLost)
		RecreateSurface();

	const auto details = QuerySwapchainSupport(m_surface, m_physicalDevice);""",
     """	if (m_offscreen)
	{
		CreateOffscreen();
		return;
	}
	if (surfaceWasLost)
		RecreateSurface();

	const auto details = QuerySwapchainSupport(m_surface, m_physicalDevice);""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/SwapchainInfoVk.cpp", "cleanup: off-screen",
     """void SwapchainInfoVk::Cleanup()
{
	m_swapchainImages.clear();
""", """void SwapchainInfoVk::Cleanup()
{
	if (m_offscreen)
		CleanupOffscreen();
	m_swapchainImages.clear();
""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/SwapchainInfoVk.cpp", "valid: off-screen",
     """	return m_swapchain && !m_acquireSemaphores.empty();""",
     """	if (m_offscreen)
		return !m_offscreenSlots.empty() && !m_swapchainImages.empty();
	return m_swapchain && !m_acquireSemaphores.empty();""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/SwapchainInfoVk.cpp", "acquire: off-screen",
     """bool SwapchainInfoVk::AcquireImage()
{
	ResetAvailableFence();
""", """bool SwapchainInfoVk::AcquireImage()
{
	if (m_offscreen)
	{
		// the next slot of the ring; its previous frame must have reached the CPU before it is drawn over
		PublishFinishedOffscreenFrames(false);
		OffscreenSlot& slot = m_offscreenSlots[m_acquireIndex];
		if (slot.pending)
			PublishFinishedOffscreenFrames(true);
		swapchainImageIndex = m_acquireIndex;
		m_acquireIndex = (m_acquireIndex + 1) % (uint32)m_offscreenSlots.size();
		m_currentSemaphore = VK_NULL_HANDLE;
		m_awaitableFence = VK_NULL_HANDLE;
		return true;
	}
	ResetAvailableFence();
""")

edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.cpp", "present: off-screen",
     """void VulkanRenderer::PresentSwapchainImage(SwapchainInfoVk& chainInfo, bool isGeneratedFrame)
{
	const size_t currentFrameCmdBufferID = GetCurrentCommandBufferId();
""", """void VulkanRenderer::PresentSwapchainImage(SwapchainInfoVk& chainInfo, bool isGeneratedFrame)
{
	if (chainInfo.m_offscreen)
	{
		PresentOffscreenImage(chainInfo);
		return;
	}
	const size_t currentFrameCmdBufferID = GetCurrentCommandBufferId();
""")
edit("src/Cafe/HW/Latte/Renderer/Vulkan/VulkanRenderer.h", "declare off-screen present",
     "	void HandleScreenshotRequest(LatteTextureView* texView, bool padView) override;",
     """	void HandleScreenshotRequest(LatteTextureView* texView, bool padView) override;
	void PresentOffscreenImage(SwapchainInfoVk& chainInfo); // Wii U Native for Linux (VulkanOffscreenPad.cpp)""")
edit("src/Cafe/CMakeLists.txt", "off-screen pad source",
     "  HW/Latte/Renderer/Vulkan/VulkanSurfaceCopy.cpp\n",
     "  HW/Latte/Renderer/Vulkan/VulkanSurfaceCopy.cpp\n  HW/Latte/Renderer/Vulkan/VulkanOffscreenPad.cpp\n")

# ---- 6. the window system: surfaces, the off-screen GamePad ---------------------------------------------------------
edit("src/gui/interface/WindowSystem.h", "surface comment", "std::atomic<void*> surface = nullptr; // ANativeWindow*",
     "std::atomic<void*> surface = nullptr; // Linux: the frontend's SDL_Window*")
edit("src/gui/interface/WindowSystem.h", "off-screen pad flag",
     "		std::atomic_bool swap_screens = false; // Android: the pad window shows the TV image (and the main one the GamePad)",
     """		std::atomic_bool swap_screens = false; // Android: the pad window shows the TV image (and the main one the GamePad)
		std::atomic_bool pad_offscreen = false; // Linux: the GamePad picture goes to the bottom-screen helper (see SwapchainInfoVk)""")
edit("src/gui/interface/WindowSystem.h", "surface functions",
     "	void CaptureInput(const ControllerState& currentState, const ControllerState& lastState);",
     """	void CaptureInput(const ControllerState& currentState, const ControllerState& lastState);

	// Wii U Native for Linux
	std::vector<const char*> GetVulkanSurfaceExtensions();
	bool CreateVulkanSurface(void* vkInstance, WindowHandleInfo& window, uint64* vkSurfaceOut);
	// a finished GamePad frame (RGBA8 or BGRA8 rows of width*4 bytes) for the bottom screen; called on the GPU thread
	void PublishPadFrame(const void* pixels, uint32 width, uint32 height, uint32 rowPitch, bool bgra);""")

# ---- 6b. audio: a buffer that rides out slow frames (PipeWire's smallest one crackled in heavy games such as Star Fox Zero) ----
edit("src/audio/CubebAPI.cpp", "cubeb latency floor",
     """	uint32 latency = 1;
	cubeb_get_min_latency(s_context, &output_params, &latency);
""", """	uint32 latency = 1;
	cubeb_get_min_latency(s_context, &output_params, &latency);
	// Wii U Native for Linux: at least WIIU_NATIVE_AUDIO_LATENCY frames (default 1024, about 21 ms at 48 kHz) per callback
	{
		const char* l = getenv("WIIU_NATIVE_AUDIO_LATENCY");
		const uint32 floor = (l && *l) ? (uint32)std::max(64, atoi(l)) : 1024u;
		latency = std::max(latency, floor);
	}
""")

# ---- 6b2. audio stretching: when the game runs slower than its 60 fps its sound comes too slowly; it is stretched (same pitch)
#            instead of running dry every few ms (crackling). WIIU_NATIVE_AUDIO_STRETCH=0 or the in-game menu turns it off ----
edit("src/audio/CMakeLists.txt", "audio stretch source",
     """		CubebAPI.cpp
		CubebAPI.h
""", """		CubebAPI.cpp
		CubebAPI.h
		AudioStretch.cpp
		AudioStretch.h
""")
edit("src/audio/CubebAPI.h", "audio stretch member",
     """	bool m_wasUnderrun = false;
	static long data_cb(""", """	bool m_wasUnderrun = false;
	class AudioStretch* m_stretch = nullptr; // Wii U Native for Linux
	std::vector<uint8> m_stretchQueue;       // the sound the stretcher has taken from the ring, not played yet
	static long data_cb(""")
edit("src/audio/CubebAPI.cpp", "audio stretch include",
     """#include "CubebAPI.h"
#include <atomic>
""", """#include "CubebAPI.h"
#include "AudioStretch.h"
#include <atomic>
""")
edit("src/audio/CubebAPI.cpp", "audio stretch in the callback",
     """	size_t copied = 0;
	bool recoverFadeIn = false;
	{
		std::unique_lock lock(thisptr->m_mutex);""", """	// Wii U Native for Linux: stretched playback (AudioStretch.h): the ring's sound goes to the stretcher's queue
	if (thisptr->m_stretch && thisptr->m_bitsPerSample == 16 && AudioStretch::IsEnabled())
	{
		std::unique_lock lock(thisptr->m_mutex);
		const size_t cap = thisptr->m_buffer.size();
		if (thisptr->m_bufferedBytes > 0 && cap > 0)
		{
			const size_t n = thisptr->m_bufferedBytes;
			const size_t firstPart = std::min(n, cap - thisptr->m_readPos);
			const uint8* base = thisptr->m_buffer.data();
			thisptr->m_stretchQueue.insert(thisptr->m_stretchQueue.end(), base + thisptr->m_readPos, base + thisptr->m_readPos + firstPart);
			if (n > firstPart)
				thisptr->m_stretchQueue.insert(thisptr->m_stretchQueue.end(), base, base + (n - firstPart));
			thisptr->m_readPos = (thisptr->m_readPos + n) % cap;
			thisptr->m_bufferedBytes = 0;
		}
		const uint32 target = std::max<uint32>(thisptr->GetAudioDelay(), 4) * thisptr->m_samplesPerBlock;
		const uint32 silent = thisptr->m_stretch->Process(thisptr->m_stretchQueue, (int16_t*)outputbuffer, (uint32)nframes, target);
		lock.unlock();
		if (silent)
		{
			s_underrunCallbacks.fetch_add(1, std::memory_order_relaxed);
			s_underrunBytes.fetch_add((size_t)silent * thisptr->m_channels * 2, std::memory_order_relaxed);
		}
		return nframes;
	}
	size_t copied = 0;
	bool recoverFadeIn = false;
	{
		std::unique_lock lock(thisptr->m_mutex);""")
edit("src/audio/CubebAPI.cpp", "audio stretch create",
     """	uint32 latency = 1;
	cubeb_get_min_latency(s_context, &output_params, &latency);
""", """	if (const char* st = getenv("WIIU_NATIVE_AUDIO_STRETCH"); !(st && *st == '0'))
	{
		m_stretch = new AudioStretch();
		m_stretch->Reset(channels);
	}
	uint32 latency = 1;
	cubeb_get_min_latency(s_context, &output_params, &latency);
""")
edit("src/audio/CubebAPI.cpp", "audio stretch free",
     """		cubeb_stream_destroy(m_stream);
	}
}""", """		cubeb_stream_destroy(m_stream);
	}
	delete m_stretch;
}""")

edit("src/audio/CubebAPI.cpp", "audio stretch queue target",
     """	return m_bufferedBytes < GetAudioDelay() * m_bytesPerBlock;""",
     """	if (m_stretch && AudioStretch::IsEnabled())
		return m_bufferedBytes + m_stretchQueue.size() < std::max<uint32>(GetAudioDelay(), 8) * m_bytesPerBlock;
	return m_bufferedBytes < GetAudioDelay() * m_bytesPerBlock;""")
edit("src/audio/CubebAPI.cpp", "audio stretch queue limit",
     """	if (cap < m_bufferedBytes + m_bytesPerBlock)
	{""", """	if (cap < m_bufferedBytes + m_stretchQueue.size() + m_bytesPerBlock)
	{""")
edit("src/audio/CubebAPI.cpp", "audio stretch flush",
     """	m_bufferedBytes = 0;
	m_wasUnderrun = false;
}""", """	m_bufferedBytes = 0;
	m_wasUnderrun = false;
	m_stretchQueue.clear();
}""")

# ---- 6b3. present mode on Linux: Mailbox (the GPU thread never waits for the display), else Immediate, else FIFO; logged ----
edit("src/Cafe/HW/Latte/Renderer/Vulkan/SwapchainInfoVk.cpp", "present mode fallbacks",
     """	const auto vsyncState = (VSync)GetConfig().vsync.GetValue();
	if (vsyncState == VSync::MAILBOX)
	{
		if (std::find(modes.cbegin(), modes.cend(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.cend())
			return VK_PRESENT_MODE_MAILBOX_KHR;
""", """	const auto vsyncState = (VSync)GetConfig().vsync.GetValue();
#ifndef __ANDROID__
	// Wii U Native for Linux: what the window system offers, in the log; Mailbox and Immediate stand in for each other
	{
		std::string list;
		for (auto m : modes)
			list += fmt::format(" {}", (int)m);
		const bool hasMailbox = std::find(modes.cbegin(), modes.cend(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.cend();
		const bool hasImmediate = std::find(modes.cbegin(), modes.cend(), VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.cend();
		cemuLog_log(LogType::Force, "Vulkan: present modes offered:{} (vsync setting {})", list, (int)vsyncState);
		if (vsyncState == VSync::MAILBOX || vsyncState == VSync::Immediate)
		{
			const bool preferMailbox = vsyncState == VSync::MAILBOX;
			if (preferMailbox ? hasMailbox : hasImmediate)
				return preferMailbox ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_IMMEDIATE_KHR;
			if (preferMailbox ? hasImmediate : hasMailbox)
				return preferMailbox ? VK_PRESENT_MODE_IMMEDIATE_KHR : VK_PRESENT_MODE_MAILBOX_KHR;
			cemuLog_log(LogType::Force, "Vulkan: only FIFO is offered");
		}
	}
#endif
	if (vsyncState == VSync::MAILBOX)
	{
		if (std::find(modes.cbegin(), modes.cend(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.cend())
			return VK_PRESENT_MODE_MAILBOX_KHR;
""")

# ---- 6b4. big cores: Fractal kept the CPUs within 75% of the fastest one's capacity. ArmadaOS's kernel reports the AYN Thor's
#            (Snapdragon 8 Gen 2) middle cores below that, so the three emulated cores, the GPU thread and the texture
#            decoders were all pinned to the one prime core (mask 0x80, Yoshi's Woolly World at 45 fps). Now: every CPU but
#            the little cluster, and no pinning at all if that leaves fewer than 4 ----
edit("src/util/helpers/helpers.cpp", "big cores: all but the little cluster",
     """		const uint64 largest = *std::max_element(capacity.begin(), capacity.end());
		uint64 mask = 0;
		for (size_t cpu = 0; cpu < capacity.size(); cpu++)
			if (capacity[cpu] * 4 >= largest * 3)
				mask |= 1ull << cpu;
		const uint64 all = capacity.size() >= 64 ? ~0ull : (1ull << capacity.size()) - 1;
		return mask == all ? 0 : mask;""",
     """		const uint64 largest = *std::max_element(capacity.begin(), capacity.end());
		const uint64 smallest = *std::min_element(capacity.begin(), capacity.end());
		if (smallest * 4 >= largest * 3)
			return 0; // no little cluster
		uint64 mask = 0;
		int count = 0;
		for (size_t cpu = 0; cpu < capacity.size(); cpu++)
			if (capacity[cpu] > smallest)
			{
				mask |= 1ull << cpu;
				count++;
			}
		const uint64 all = capacity.size() >= 64 ? ~0ull : (1ull << capacity.size()) - 1;
		return (mask == all || count < 4) ? 0 : mask;""")

# ---- 6c. tunables for one run: WIIU_NATIVE_TUNABLES="key=value,key=value" (the launcher's Graphics: Accurate) ----
edit("src/Cafe/HW/Latte/Core/LattePerfLog.cpp", "tunables from the environment",
     """			for (auto& [k, v] : s_values)
				cemuLog_log(LogType::Force, "PerfLog: tuning {}={}", k, v);""",
     """			if (const char* env = getenv("WIIU_NATIVE_TUNABLES"); env && *env)
			{
				std::string all = env;
				size_t a = 0;
				while (a <= all.size())
				{
					size_t b = all.find(',', a);
					if (b == std::string::npos)
						b = all.size();
					std::string item = all.substr(a, b - a);
					a = b + 1;
					const size_t eq = item.find('=');
					if (eq == std::string::npos || eq == 0)
						continue;
					try
					{
						s_values.try_emplace(item.substr(0, eq), std::stoll(item.substr(eq + 1))); // perf/tuning.txt still wins
					}
					catch (...)
					{
					}
				}
			}
			for (auto& [k, v] : s_values)
				cemuLog_log(LogType::Force, "PerfLog: tuning {}={}", k, v);""")

# ---- 6d. the frontend's in-game menu, drawn with the core's ImGui on the TV picture ----
edit("src/Cafe/HW/Latte/Core/LatteOverlay.cpp", "frontend overlay hook",
     """void LatteOverlay_render(bool pad_view)
{
	const auto& config = GetConfig();""", """void LatteOverlay_render(bool pad_view)
{
	WindowSystem::DrawOverlay(pad_view);
	const auto& config = GetConfig();""")
edit("src/gui/interface/WindowSystem.h", "overlay hook declaration",
     "	void PublishPadFrame(const void* pixels, uint32 width, uint32 height, uint32 rowPitch, bool bgra);",
     """	void PublishPadFrame(const void* pixels, uint32 width, uint32 height, uint32 rowPitch, bool bgra);
	// the frontend's own drawing on a frame (the in-game menu); called on the GPU thread between ImGui::NewFrame and Render
	void DrawOverlay(bool padView);""")

# ---- 7. code cache: the functions a game used are translated up front at its next start ------------------------------
edit("src/Cafe/HW/Espresso/Recompiler/PPCRecompiler.cpp", "warm: record translated functions",
     """	PPCRecompiler_makeRecompiledFunctionActive(address, range, func, functionEntryPoints);
}""", """	if (PPCRecompiler_makeRecompiledFunctionActive(address, range, func, functionEntryPoints))
		PPCRecompilerWarm_Record(address);
}""")
edit("src/Cafe/HW/Espresso/Recompiler/PPCRecompiler.cpp", "warm: work when idle",
     """			s_ppcRecompilerState.recompilerSpinlock.lock();
			if (s_ppcRecompilerState.targetQueue.empty())
			{
				s_ppcRecompilerState.recompilerSpinlock.unlock();
				break;
			}""", """			s_ppcRecompilerState.recompilerSpinlock.lock();
			if (s_ppcRecompilerState.targetQueue.empty())
			{
				s_ppcRecompilerState.recompilerSpinlock.unlock();
				// nothing the game is waiting for: translate ahead what it used last time
				uint32 warmAddress;
				while (!s_ppcRecompilerState.workerThreadStopSignal && PPCRecompilerWarm_Next(warmAddress))
				{
					bool claimed = false;
					s_ppcRecompilerState.recompilerSpinlock.lock();
					if (ppcRecompilerInstanceData->ppcRecompilerDirectJumpTable[warmAddress / 4] == PPCRecompiler_leaveRecompilerCode_unvisited)
					{
						ppcRecompilerInstanceData->ppcRecompilerDirectJumpTable[warmAddress / 4] = PPCRecompiler_leaveRecompilerCode_visited;
						claimed = true;
					}
					bool gameWaiting = !s_ppcRecompilerState.targetQueue.empty();
					s_ppcRecompilerState.recompilerSpinlock.unlock();
					if (claimed)
						PPCRecompiler_recompileAtAddress(warmAddress);
					if (gameWaiting)
						break;
				}
				break;
			}""")
edit("src/Cafe/HW/Espresso/Recompiler/PPCRecompiler.cpp", "warm: declarations",
     "void PPCRecompiler_recompileAtAddress(uint32 address);\n",
     "void PPCRecompiler_recompileAtAddress(uint32 address);\nvoid PPCRecompilerWarm_Record(uint32 address);\nbool PPCRecompilerWarm_Next(uint32& address);\n")

if failures:
    print("patch_fractal.py: Fractal changed where the port edits it:\n  " + "\n  ".join(failures))
    sys.exit(1)
print("patch_fractal.py: Fractal patched for Linux")
