# Wii U Native for Linux: the game runner (wiiu-run). The bottom-screen helper and the launcher are built on their own.
find_package(SDL3 REQUIRED CONFIG)

add_executable(wiiu-run
	main.cpp
	bottom_link.cpp
	bottom_link.h
	wnb_bottom.h
)

cemu_use_precompiled_header(wiiu-run)

target_link_libraries(wiiu-run PRIVATE
	CemuAudio
	CemuCafe
	CemuCommon
	CemuComponents
	CemuConfig
	CemuGui
	CemuInput
	CemuUtil
	CemuBin
	CemuLinuxGui
	CemuResource
	imguiImpl
	SDL3::SDL3
	ZArchive::zarchive
	stb
)
set_target_properties(wiiu-run PROPERTIES LINK_INTERFACE_MULTIPLICITY 4)
