#include "AudioUiState.h"

#include <stdio.h>
#include <string.h>

namespace {
AudioFileEntry songs[AUDIO_LIBRARY_CAPACITY];
AudioFileEntry recordings[AUDIO_LIBRARY_CAPACITY];
int songCount = 0;
int recordingCount = 0;

AudioCategory selectedCategory = AudioCategory::SONGS;
// One remembered selection PER CATEGORY, so switching SONGS <-> RECORDINGS and
// back does not silently lose what was highlighted -- the tab behaves the way
// a user expects rather than resetting.
int selectedIndex[2] = {0, 0};

AudioTransport transport = AudioTransport::READY;
uint32_t transportStartMs = 0;
uint32_t lastRecordedSeconds = 0;
bool haveRecording = false;
bool loopEnabled = false;
PlaybackFx currentFx = PlaybackFx::NORMAL;

int categoryIndex(AudioCategory c) { return c == AudioCategory::SONGS ? 0 : 1; }

AudioFileEntry *listFor(AudioCategory c) { return c == AudioCategory::SONGS ? songs : recordings; }
int *countFor(AudioCategory c) { return c == AudioCategory::SONGS ? &songCount : &recordingCount; }

void addEntry(AudioCategory c, const char *name, uint16_t durationSec) {
  int *count = countFor(c);
  if (*count >= AUDIO_LIBRARY_CAPACITY) return;
  AudioFileEntry *entry = &listFor(c)[*count];
  snprintf(entry->name, AUDIO_NAME_MAX, "%s", name);
  entry->durationSec = durationSec;
  (*count)++;
}

// Keeps a selection index inside its list after the list changes size.
void clampSelection(AudioCategory c) {
  int idx = categoryIndex(c);
  int count = *countFor(c);
  if (count == 0) selectedIndex[idx] = -1;
  else if (selectedIndex[idx] >= count) selectedIndex[idx] = count - 1;
  else if (selectedIndex[idx] < 0) selectedIndex[idx] = 0;
}
}  // namespace

void refreshLibrary() {
  songCount = 0;
  recordingCount = 0;
  // MOCK FIXTURES. These stand in for /sunny/audio/songs/ and
  // /sunny/audio/recordings/ on the microSD. When SD enumeration is wired up,
  // only this function changes.
  addEntry(AudioCategory::SONGS, "Deep_Cut_001.wav", 4 * 60 + 32);
  addEntry(AudioCategory::SONGS, "Sunny_OG.wav", 3 * 60 + 48);
  addEntry(AudioCategory::SONGS, "Wook_Remix.wav", 6 * 60 + 11);
  addEntry(AudioCategory::RECORDINGS, "REC_003.wav", 42);
  addEntry(AudioCategory::RECORDINGS, "REC_002.wav", 2 * 60 + 16);
  addEntry(AudioCategory::RECORDINGS, "REC_001.wav", 18);
  clampSelection(AudioCategory::SONGS);
  clampSelection(AudioCategory::RECORDINGS);
}

int audioLibraryCount(AudioCategory category) { return *countFor(category); }

const AudioFileEntry *audioLibraryItem(AudioCategory category, int index) {
  if (index < 0 || index >= *countFor(category)) return nullptr;
  return &listFor(category)[index];
}

void selectAudioFile(AudioCategory category, int index) {
  selectedCategory = category;
  if (index < -1 || index >= *countFor(category)) return;
  selectedIndex[categoryIndex(category)] = index;
}

void setAudioCategory(AudioCategory category) {
  selectedCategory = category;
  clampSelection(category);
}

AudioCategory audioSelectedCategory() { return selectedCategory; }
int audioSelectedIndex() { return selectedIndex[categoryIndex(selectedCategory)]; }

const AudioFileEntry *audioSelectedFile() {
  return audioLibraryItem(selectedCategory, audioSelectedIndex());
}

void recordStart(uint32_t nowMs) {
  transport = AudioTransport::RECORDING;
  transportStartMs = nowMs;
}

void recordStop(uint32_t nowMs) {
  if (transport != AudioTransport::RECORDING) return;
  lastRecordedSeconds = audioElapsedSeconds(nowMs);
  haveRecording = lastRecordedSeconds > 0;
  transport = AudioTransport::STOPPED;
}

void playSelected(uint32_t nowMs) {
  transport = AudioTransport::PLAYING;
  transportStartMs = nowMs;
}

void stopPlayback() {
  if (transport == AudioTransport::READY) return;
  transport = AudioTransport::STOPPED;
}

AudioTransport audioTransportState() { return transport; }

const char *audioTransportName() {
  switch (transport) {
    case AudioTransport::RECORDING: return "RECORDING";
    case AudioTransport::PLAYING: return "PLAYING";
    case AudioTransport::STOPPED: return "STOPPED";
    default: return "READY";
  }
}

uint32_t audioElapsedSeconds(uint32_t nowMs) {
  if (transport == AudioTransport::RECORDING) {
    uint32_t elapsed = (nowMs - transportStartMs) / 1000;
    // Clamped rather than free-running: the Body's validated recorder holds
    // 30s, so a UI counting past that would be showing something the hardware
    // could not actually have captured.
    return elapsed > AUDIO_RECORD_MAX_SECONDS ? AUDIO_RECORD_MAX_SECONDS : elapsed;
  }
  if (transport == AudioTransport::PLAYING) {
    const AudioFileEntry *file = audioSelectedFile();
    uint32_t elapsed = (nowMs - transportStartMs) / 1000;
    if (!file) return elapsed;
    if (loopEnabled && file->durationSec > 0) return elapsed % file->durationSec;
    return elapsed > file->durationSec ? file->durationSec : elapsed;
  }
  if (transport == AudioTransport::STOPPED) return lastRecordedSeconds;
  return 0;
}

bool audioHaveRecording() { return haveRecording; }

void setLoop(bool enabled) { loopEnabled = enabled; }
bool audioLoopEnabled() { return loopEnabled; }

void setPlaybackFx(PlaybackFx fx) { currentFx = fx; }
PlaybackFx audioPlaybackFx() { return currentFx; }

const char *audioFxName(PlaybackFx fx) {
  switch (fx) {
    case PlaybackFx::CHIPMUNK: return "CHIPMUNK";
    case PlaybackFx::DEEP: return "DEEP";
    case PlaybackFx::ROBOT: return "ROBOT";
    case PlaybackFx::RADIO: return "RADIO";
    case PlaybackFx::ECHO: return "ECHO";
    default: return "NORMAL";
  }
}

bool deleteSelectedFile() {
  int idx = audioSelectedIndex();
  int *count = countFor(selectedCategory);
  if (idx < 0 || idx >= *count) return false;
  AudioFileEntry *list = listFor(selectedCategory);
  for (int i = idx; i < *count - 1; i++) list[i] = list[i + 1];
  (*count)--;
  clampSelection(selectedCategory);
  return true;
}

bool renameSelectedFile(const char *newName) {
  int idx = audioSelectedIndex();
  if (idx < 0 || idx >= *countFor(selectedCategory) || !newName || !newName[0]) return false;
  snprintf(listFor(selectedCategory)[idx].name, AUDIO_NAME_MAX, "%s", newName);
  return true;
}

void audioFormatDuration(char *out, size_t outSize, uint32_t seconds) {
  if (!out || outSize == 0) return;
  snprintf(out, outSize, "%u:%02u", (unsigned)(seconds / 60), (unsigned)(seconds % 60));
}
