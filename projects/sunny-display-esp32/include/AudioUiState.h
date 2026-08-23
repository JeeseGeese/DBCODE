#pragma once
#include <stddef.h>
#include <stdint.h>

// AUDIO UI STATE -- a deliberately hardware-free data model of what is
// currently true about the Audio / Recorder screen (DIAG -> AUDIO LAB).
//
// Pure logic only -- no LVGL types, no Serial, no UART, no I2S -- exactly the
// pattern UIState.h already establishes in this project, and for the same
// reason: the screen's behaviour can then be reasoned about (and host-tested)
// without a display or a Body attached.
//
// This is the seam the eventual hardware integration plugs into. The LVGL
// widgets call ONLY the functions below; none of them know that a recording
// is ultimately made by sending 'record start' over the Body link. When the
// transport layer is connected, these functions gain an implementation that
// talks to LinkManager -- the screen code does not change.
//
// NOTHING here touches the Body's audio firmware. The physically validated
// Record/Playback V1 baseline (sunny-audio-stable-v1) is out of scope for the
// UI work; every state below is currently LOCAL MOCK state, and is honest
// about that rather than implying a connection that does not exist yet.

enum class AudioTransport : uint8_t { READY, RECORDING, PLAYING, STOPPED };
enum class AudioCategory : uint8_t { SONGS, RECORDINGS };
enum class PlaybackFx : uint8_t { NORMAL, CHIPMUNK, DEEP, ROBOT, RADIO, ECHO };

constexpr int AUDIO_FX_COUNT = 6;
constexpr int AUDIO_LIBRARY_CAPACITY = 8;
constexpr size_t AUDIO_NAME_MAX = 24;

struct AudioFileEntry {
  char name[AUDIO_NAME_MAX];
  uint16_t durationSec;
};

// ---- Library ----
// Two categories, mapping eventually to /sunny/audio/songs/ and
// /sunny/audio/recordings/ on the touchscreen microSD. refreshLibrary() is
// the single entry point that will later re-read the card; today it just
// (re)installs the mock fixtures.
void refreshLibrary();

// ---- Library backend seam (V1: microSD songs) ----
// AudioUiState stays hardware-free -- no SD, no LVGL, no Serial -- exactly as
// this header promises. The real microSD scan therefore lives in main.cpp and
// REGISTERS itself here. refreshLibrary() clears both lists and calls the
// provider, which feeds rows back through audioLibraryAdd().
// With no provider registered the library is simply empty and the UI shows its
// honest empty state. Mock rows are never reintroduced.
typedef void (*AudioLibraryProvider)();
void setAudioLibraryProvider(AudioLibraryProvider provider);
// Returns false when the category is full (AUDIO_LIBRARY_CAPACITY).
bool audioLibraryAdd(AudioCategory category, const char *name, uint16_t durationSec);

int audioLibraryCount(AudioCategory category);
const AudioFileEntry *audioLibraryItem(AudioCategory category, int index);

// ---- Selection ----
void selectAudioFile(AudioCategory category, int index);
// Switches the visible category WITHOUT disturbing either category's remembered
// selection -- flipping SONGS <-> RECORDINGS and back returns to what was
// highlighted before, which selectAudioFile() alone cannot express.
void setAudioCategory(AudioCategory category);
AudioCategory audioSelectedCategory();
int audioSelectedIndex();  // -1 when nothing is selected in the active category
const AudioFileEntry *audioSelectedFile();

// ---- Authoritative state from the Body ----
// The recorder lives on the Body ESP32 (MicRecorder.h) and the BODY DECIDES.
// This module never infers that a recording started because a button was
// tapped; the screen sends a command and then waits to be TOLD. That is why
// recordStart()/recordStop()/playSelected() below no longer set the transport
// themselves once the link is driving it -- applyBodyTransport() does.
//
// Kept as a plain setter with no LinkManager dependency so this file stays
// pure logic and host-testable; main.cpp feeds it from the link.
void applyBodyTransport(AudioTransport state, uint32_t seconds);

// True once the Body has told us a real recorder state. Until then the UI
// must not present a transport state as fact.
bool audioTransportKnown();

// ---- Transport ----
// nowMs is passed in rather than read from millis() so this stays free of
// Arduino dependencies and the elapsed-time logic is testable.
void recordStart(uint32_t nowMs);
void recordStop(uint32_t nowMs);
void playSelected(uint32_t nowMs);
void stopPlayback();
AudioTransport audioTransportState();
const char *audioTransportName();

// Elapsed seconds of the current recording or playback, 0 when idle.
// Recording is clamped to AUDIO_RECORD_MAX_SECONDS to mirror the Body's real
// 30s buffer ceiling rather than counting past what the hardware could hold.
constexpr uint32_t AUDIO_RECORD_MAX_SECONDS = 30;
uint32_t audioElapsedSeconds(uint32_t nowMs);

// True once a recording exists that could be played back.
bool audioHaveRecording();

// ---- Loop ----
void setLoop(bool enabled);
bool audioLoopEnabled();

// ---- Playback FX (UI scaffolding only -- no DSP anywhere in this project) ----
void setPlaybackFx(PlaybackFx fx);
PlaybackFx audioPlaybackFx();
const char *audioFxName(PlaybackFx fx);

// ---- Destructive / editing actions (mock) ----
// Delete is deliberately two-step at the UI layer; this performs the actual
// removal only once confirmed. Returns false if nothing is selected.
bool deleteSelectedFile();
// Renames the selected entry in place, truncating to AUDIO_NAME_MAX.
bool renameSelectedFile(const char *newName);

// "M:SS" for a duration in seconds; "MM:SS" past ten minutes. Shared by the
// library rows and the elapsed timer so they always format identically.
void audioFormatDuration(char *out, size_t outSize, uint32_t seconds);
