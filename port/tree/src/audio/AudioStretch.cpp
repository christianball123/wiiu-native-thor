// Wii U Native for Linux: audio stretching (AudioStretch.h).
// SPDX-License-Identifier: MPL-2.0
#include "AudioStretch.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

static std::atomic_bool s_enabled{true};
void AudioStretch::SetEnabled(bool on) { s_enabled = on; }
bool AudioStretch::IsEnabled() { return s_enabled; }

void AudioStretch::Reset(uint32_t channels)
{
	m_channels = std::max<uint32_t>(1, channels);
	m_pending.clear();
	m_pendingPos = 0;
	m_tail.clear();
	m_tempo = 1.0f;
}

static inline float sample_at(const std::vector<uint8_t>& q, size_t index)
{
	int16_t v;
	memcpy(&v, q.data() + index * 2, 2);
	return (float)v;
}

// one piece: from the queue, crossfaded onto the previous one, into m_pending
bool AudioStretch::MakePiece(std::vector<uint8_t>& queue, uint32_t targetFrames)
{
	const uint32_t C = m_channels;
	const size_t queued = queue.size() / (2 * C);
	const bool haveTail = !m_tail.empty();
	const uint32_t search = haveTail ? kSearch : 0;
	if (queued < kGrain + search)
		return false;

	// the speed: 1 at the target fill, slower when the queue runs low, a little faster when it piles up (smoothed)
	// (what one piece needs is the floor: at it the sound plays at 0.25 speed, at the target at full speed)
	const float need = (float)(kGrain + kSearch);
	const float target = std::max<float>((float)targetFrames, 4.5f * need);
	float want = 0.25f + 0.75f * ((float)queued - need) / (target - need);
	want = std::clamp(want, 0.25f, 1.2f);
	if (want > 0.97f && want < 1.03f)
		want = 1.0f;
	m_tempo += (want - m_tempo) * 0.3f;

	// where the piece continues the previous one best: the offset whose start looks most like the previous piece's end
	uint32_t best = 0;
	if (haveTail)
	{
		m_mono.resize(kSearch + kOverlap);
		for (uint32_t i = 0; i < kSearch + kOverlap; i++)
		{
			float s = 0;
			for (uint32_t c = 0; c < C; c++)
				s += sample_at(queue, (size_t)i * C + c);
			m_mono[i] = s;
		}
		std::vector<float> tailMono(kOverlap);
		for (uint32_t i = 0; i < kOverlap; i++)
		{
			float s = 0;
			for (uint32_t c = 0; c < C; c++)
				s += m_tail[(size_t)i * C + c];
			tailMono[i] = s;
		}
		double bestScore = -1e300;
		for (uint32_t k = 0; k < kSearch; k += 2)
		{
			double dot = 0, energy = 1e-6;
			for (uint32_t i = 0; i < kOverlap; i += 2)
			{
				const float x = m_mono[k + i];
				dot += (double)x * tailMono[i];
				energy += (double)x * x;
			}
			const double score = dot / std::sqrt(energy);
			if (score > bestScore)
			{
				bestScore = score;
				best = k;
			}
		}
	}

	// out: the crossfade of the previous end with this start, then the middle; this piece's end is kept for the next one
	const size_t outStart = m_pending.size();
	m_pending.resize(outStart + (size_t)(kGrain - kOverlap) * C);
	float* out = m_pending.data() + outStart;
	for (uint32_t i = 0; i < kOverlap; i++)
	{
		const float w = (float)(i + 0.5f) / kOverlap; // with no previous piece: a fade-in from silence (no click)
		for (uint32_t c = 0; c < C; c++)
		{
			const float now = sample_at(queue, (size_t)(best + i) * C + c);
			out[(size_t)i * C + c] = (haveTail ? m_tail[(size_t)i * C + c] * (1.0f - w) : 0.0f) + now * w;
		}
	}
	for (uint32_t i = kOverlap; i < kGrain - kOverlap; i++)
		for (uint32_t c = 0; c < C; c++)
			out[(size_t)i * C + c] = sample_at(queue, (size_t)(best + i) * C + c);
	m_tail.resize((size_t)kOverlap * C);
	for (uint32_t i = 0; i < kOverlap; i++)
		for (uint32_t c = 0; c < C; c++)
			m_tail[(size_t)i * C + c] = sample_at(queue, (size_t)(best + kGrain - kOverlap + i) * C + c);

	// the next piece should start (kGrain - kOverlap) * tempo frames after this one; the queue is left kSearch / 2 frames
	// before that, so the search for the next piece looks around it on both sides
	const long nominal = (long)best + std::lround((kGrain - kOverlap) * m_tempo) - (long)(kSearch / 2);
	const size_t advance = (size_t)std::clamp<long>(nominal, 0, (long)queued);
	queue.erase(queue.begin(), queue.begin() + advance * 2 * C);
	return true;
}

uint32_t AudioStretch::Process(std::vector<uint8_t>& queue, int16_t* out, uint32_t frames, uint32_t targetFrames)
{
	const uint32_t C = m_channels;
	uint32_t done = 0, silent = 0;
	while (done < frames)
	{
		const size_t avail = (m_pending.size() - m_pendingPos) / C;
		if (avail == 0)
		{
			m_pending.clear();
			m_pendingPos = 0;
			if (!MakePiece(queue, targetFrames))
			{
				// nothing left at all: the rest is silence, and the next sound starts fresh (no crossfade from old sound)
				memset(out + (size_t)done * C, 0, (size_t)(frames - done) * C * 2);
				silent = frames - done;
				m_tail.clear();
				break;
			}
			continue;
		}
		const uint32_t n = (uint32_t)std::min<size_t>(avail, frames - done);
		const float* src = m_pending.data() + m_pendingPos;
		for (size_t i = 0; i < (size_t)n * C; i++)
			out[(size_t)done * C + i] = (int16_t)std::clamp(std::lround(src[i]), -32768L, 32767L);
		m_pendingPos += (size_t)n * C;
		done += n;
	}
	return silent;
}
