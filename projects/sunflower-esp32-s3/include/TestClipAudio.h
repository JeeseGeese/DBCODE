#pragma once
#include <cstdint>
#include <cstddef>

// Short 16kHz/16-bit mono PCM test clip (spoken phrase + procedural arpeggio + noise tail),
// generated for Phase 2 WAV/PCM playback proof-of-concept. See docs/current/SPEAKER.md.
constexpr uint32_t TEST_CLIP_SAMPLE_RATE_HZ = 16000;
constexpr size_t TEST_CLIP_SAMPLE_COUNT = 53057;
extern const int16_t TEST_CLIP_PCM[TEST_CLIP_SAMPLE_COUNT];
