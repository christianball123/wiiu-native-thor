#pragma once
// Wii U Native for Linux: the parts of the window system that need the frontend (SDL) are hooks it sets at start.
#include "../interface/WindowSystem.h"

namespace LinuxWindowSystem
{
	struct Hooks
	{
		std::vector<const char*> (*surfaceExtensions)() = nullptr;
		bool (*createSurface)(void* vkInstance, WindowSystem::WindowHandleInfo& window, uint64* vkSurfaceOut) = nullptr;
		void (*publishPadFrame)(const void* pixels, uint32 width, uint32 height, uint32 rowPitch, bool bgra) = nullptr;
		void (*errorDialog)(std::string_view message, std::string_view title) = nullptr;
		void (*gameExited)() = nullptr;
		void (*drawOverlay)(bool padView) = nullptr;
	};
	void SetHooks(const Hooks& hooks);
}
