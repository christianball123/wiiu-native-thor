#pragma once
// Wii U Native for Linux: audio stretching for Cubeb output.
//
// A Wii U game makes its sound at its own speed: a game built for 60 fps that runs at 40 makes two thirds of the sound the
// sound card plays, and plain playback then runs dry every few milliseconds (crackling). The stretcher plays the queued
// sound slower (or, when too much has queued, a little faster) without changing its pitch: overlapping 16 ms pieces of it,
// each placed where it best continues the previous one (WSOLA), at a speed that follows how full the queue is.
//
// SPDX-License-Identifier: MPL-2.0
#include <cstdint>
#include <vector>

class AudioStretch
{
  public:
	void Reset(uint32_t channels);
	// Fills out (frames * channels samples) from the queue of 16-bit samples; consumes from the front of it.
	// targetFrames: how many frames the queue should hold. Returns the frames that had to be filled with silence.
	uint32_t Process(std::vector<uint8_t>& queue, int16_t* out, uint32_t frames, uint32_t targetFrames);
	float Tempo() const { return m_tempo; }

	static void SetEnabled(bool on);
	static bool IsEnabled();

  private:
	static constexpr uint32_t kGrain = 768;   // frames per piece (16 ms at 48 kHz)
	static constexpr uint32_t kOverlap = 192; // frames crossfaded between pieces
	static constexpr uint32_t kSearch = 256;  // frames searched for the best continuation
	uint32_t m_channels = 2;
	std::vector<float> m_pending;  // stretched frames not played yet (interleaved)
	size_t m_pendingPos = 0;
	std::vector<float> m_tail;     // the last kOverlap frames of the previous piece
	std::vector<float> m_mono;     // scratch
	float m_tempo = 1.0f;
	bool MakePiece(std::vector<uint8_t>& queue, uint32_t targetFrames);
};
