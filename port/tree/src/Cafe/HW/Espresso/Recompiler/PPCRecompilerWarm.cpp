// Wii U Native for Linux: the code cache.
//
// Every function the recompiler translates while a game runs is written down (its address and a fingerprint of its first
// instructions). At the game's next start the list is read back and, whenever the recompiler has nothing the game is waiting
// for, it translates those functions ahead of time, in the order the game first needed them. So the second start of a game
// runs translated code from the beginning instead of interpreting each new function while it waits for the translation.
// A function whose code is not in memory yet is tried again later; one whose code changed (another game version, a code mod)
// is skipped.
//
// SPDX-License-Identifier: MPL-2.0
#include "Cafe/HW/MMU/MMU.h"
#include "PPCRecompilerWarm.h"

#include <fstream>

namespace
{
	constexpr uint32 kMagic = 0x3143'4E57; // "WNC1"
	constexpr size_t kMaxEntries = 400'000;
	constexpr uint32 kFingerprintBytes = 16;

	struct Entry
	{
		uint32 address;
		uint32 fingerprint;
	};

	std::mutex s_mutex;
	std::vector<Entry> s_recorded;
	std::unordered_set<uint32> s_recordedSet;
	std::vector<Entry> s_pending;   // from the file, not translated yet
	size_t s_loaded = 0, s_done = 0;
	std::chrono::steady_clock::time_point s_firstTry{};
	bool s_triedOnce = false;

	uint32 fingerprint(uint32 address)
	{
		uint32 h = 2166136261u;
		for (uint32 i = 0; i < kFingerprintBytes; i += 4)
		{
			h ^= memory_readU32(address + i);
			h *= 16777619u;
		}
		return h;
	}

	bool readable(uint32 address)
	{
		return (address & 3) == 0 && address != 0 && memory_isAddressRangeAccessible(address, kFingerprintBytes);
	}
}

void PPCRecompilerWarm_Record(uint32 address)
{
	if (!readable(address))
		return;
	const uint32 fp = fingerprint(address);
	std::lock_guard lock(s_mutex);
	if (s_recorded.size() >= kMaxEntries || !s_recordedSet.insert(address).second)
		return;
	s_recorded.push_back({address, fp});
}

bool PPCRecompilerWarm_Next(uint32& address)
{
	std::lock_guard lock(s_mutex);
	if (s_pending.empty())
		return false;
	const auto now = std::chrono::steady_clock::now();
	if (!s_triedOnce)
	{
		s_triedOnce = true;
		s_firstTry = now;
	}
	// functions whose code never shows up (a part of the game not loaded this time) are given up after three minutes
	if (now - s_firstTry > std::chrono::minutes(3))
	{
		cemuLog_log(LogType::Force, "Code cache: {} of {} functions translated ahead, {} not loaded this time", s_done, s_loaded, s_pending.size());
		s_pending.clear();
		return false;
	}
	for (size_t i = 0; i < s_pending.size(); i++)
	{
		const Entry e = s_pending[i];
		if (!readable(e.address))
			continue;
		if (fingerprint(e.address) != e.fingerprint)
		{
			s_pending.erase(s_pending.begin() + i);
			i--;
			continue;
		}
		s_pending.erase(s_pending.begin() + i);
		s_done++;
		address = e.address;
		if (s_pending.empty())
			cemuLog_log(LogType::Force, "Code cache: all {} known functions are translated ({} were used)", s_loaded, s_done);
		return true;
	}
	return false;
}

bool PPCRecompilerWarm_Load(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	if (!in)
		return false;
	uint32 magic = 0, count = 0;
	in.read((char*)&magic, 4);
	in.read((char*)&count, 4);
	if (!in || magic != kMagic || count > kMaxEntries)
		return false;
	std::vector<Entry> entries(count);
	in.read((char*)entries.data(), (std::streamsize)count * sizeof(Entry));
	if (!in)
		return false;
	std::lock_guard lock(s_mutex);
	s_pending = std::move(entries);
	s_loaded = s_pending.size();
	s_done = 0;
	s_triedOnce = false;
	// the functions of the last run stay known, so a short session does not shrink the list
	for (const auto& e : s_pending)
		if (s_recordedSet.insert(e.address).second)
			s_recorded.push_back(e);
	cemuLog_log(LogType::Force, "Code cache: {} functions from earlier sessions will be translated ahead of time", s_loaded);
	return true;
}

bool PPCRecompilerWarm_Save(const fs::path& path)
{
	std::vector<Entry> copy;
	{
		std::lock_guard lock(s_mutex);
		copy = s_recorded;
	}
	if (copy.empty())
		return false;
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	fs::path tmp = path;
	tmp += ".tmp";
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out)
			return false;
		const uint32 count = (uint32)copy.size();
		out.write((const char*)&kMagic, 4);
		out.write((const char*)&count, 4);
		out.write((const char*)copy.data(), (std::streamsize)copy.size() * sizeof(Entry));
		if (!out)
			return false;
	}
	fs::rename(tmp, path, ec);
	return !ec;
}

void PPCRecompilerWarm_Stats(size_t& known, size_t& translatedAhead, size_t& waiting)
{
	std::lock_guard lock(s_mutex);
	known = s_recorded.size();
	translatedAhead = s_done;
	waiting = s_pending.size();
}
