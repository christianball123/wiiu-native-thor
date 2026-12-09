#pragma once
// Wii U Native for Linux: the code cache (PPCRecompilerWarm.cpp)

void PPCRecompilerWarm_Record(uint32 address);
bool PPCRecompilerWarm_Next(uint32& address);
bool PPCRecompilerWarm_Load(const fs::path& path);
bool PPCRecompilerWarm_Save(const fs::path& path);
void PPCRecompilerWarm_Stats(size_t& known, size_t& translatedAhead, size_t& waiting);
