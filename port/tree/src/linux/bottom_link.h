#pragma once
// Wii U Native for Linux: the game's side of the bottom-screen link (wnb_bottom.h)
#include <atomic>
#include <string>
#include <sys/types.h>

class BottomLink
{
  public:
	struct Touch
	{
		int x, y;
		bool down;
	};
	void Start();                 // starts wiiu-bottom (through armada-run-bottom in Game Mode)
	bool Ready(int& frameW, int& frameH); // its window is up: the size the GamePad frames should have
	bool Failed();                // it ended (or never came up) before its window was ready
	bool Gone();                  // it ended after it was ready
	bool NextTouch(Touch& t);
	void PublishFrame(const void* pixels, unsigned w, unsigned h, unsigned pitch, bool bgra); // GPU thread
	std::string Where() const;
	void Stop();
	void SetFill(bool on) { m_fill = on; } // stretch the picture over the whole bottom screen

  private:
	void* m_map = nullptr;
	std::string m_path;
	pid_t m_pid = -1;
	int m_exitStatus = -1;
	bool m_exited = false;
	bool m_wasReady = false;
	std::atomic_bool m_fill{false};
	unsigned long long m_startTicks = 0;
	uint32_t m_touchTail = 0;
	int m_frameW = 0, m_frameH = 0;
	void Reap();
};
