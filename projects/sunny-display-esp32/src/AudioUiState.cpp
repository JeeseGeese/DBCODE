#include "AudioUiState.h"

#include <stdio.h>
#include <string.h>

namespace {
AudioFileEntry songs[AUDIO_LIBRARY_CAPACITY];
AudioFileEntry recordings[AUDIO_LIBRARY_CAPACITY];
int songCount = 0;
int recordingCount = 0;

AudioLibraryProvider libraryProvider = nullptr;  // set by main.cpp's SD scanner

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
// Set once the Body starts reporting real recorder state; from then on the
// elapsed figure comes from the Body's actual sample count, not a local clock.
bool bodyBacked = false;
uint32_t bodySeconds = 0;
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

void setAudioLibraryProvider(AudioLibraryProvider provider) { libraryProvider = provider; }

bool audioLibraryAdd(AudioCategory category, const char *name, uint16_t durationSec) {
  if (*countFor(category) >= AUDIO_LIBRARY_CAPACITY) return false;
  addEntry(category, name, durationSec);
  return true;
}

void refreshLibrary() {
  songCount = 0;
  recordingCount = 0;
  // The microSD backend now fills SONGS through the registered provider.
  // Everything below still holds: no mock rows, ever.
  //
  // This previously installed mock rows (Deep_Cut_001.wav and friends). They
  // were removed because they were dishonest on real hardware: they looked
  // exactly like playable files, but selecting one and pressing PLAY could
  // never play it -- no such file exists anywhere in the system. A row that
  // cannot do what it appears to do is worse than an empty list.
  //
  // The category scaffolding stays because it is about to be real. When SD
  // enumeration lands, ONLY this function changes -- it is the single seam
  // between the UI and where files actually come from.
  //
  // Note the current PSRAM recording deliberately gets no row either: the Body
  // does not name it, and inventing a filename here would be the same lie in
  // smaller form. It is reachable through the real RECORD/STOP/PLAY transport.
  if (libraryProvider) libraryProvider();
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

void applyBodyTransport(AudioTransport state, uint32_t seconds) {
  transport = state;
  bodySeconds = seconds;
  bodyBacked = true;
  // The Body reporting a non-zero capture is the only thing that makes a
  // recording playable here -- we never assume one exists.
  if (state == AudioTransport::STOPPED || state == AudioTransport::PLAYING) haveRecording = seconds > 0;
  if (state == AudioTransport::READY) haveRecording = false;
}

bool audioTransportKnown() { return bodyBacked; }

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
  // Prefer the Body's real captured length over any locally derived timing --
  // it is measured from actual samples, so it cannot drift from what was
  // recorded.
  if (bodyBacked) return bodySeconds;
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
