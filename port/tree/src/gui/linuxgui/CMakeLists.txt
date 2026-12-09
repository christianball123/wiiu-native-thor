add_library(CemuLinuxGui
    LinuxWindowSystem.cpp
    LinuxWindowSystem.h
)

cemu_use_precompiled_header(CemuLinuxGui)

target_link_libraries(CemuLinuxGui PRIVATE
	CemuAudio
	CemuCafe
	CemuCommon
	CemuComponents
	CemuConfig
	CemuInput
	CemuResource
	CemuUtil
)
