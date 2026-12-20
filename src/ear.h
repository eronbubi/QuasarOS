// QuasarOS - speech input for the Quasar assistant: the microphone records while the user
// speaks (a pause ends it), then whisper.cpp turns it into text on this PC (no internet).
//
// Files (set up by Quasar Intelligence, setup-ai.ps1 -Part whisper): dataDir\whisper\
// whisper-cli.exe with its DLLs and ggml-small-q5_1.bin (setting whisperDir overrides the folder).
// The microphone is only open while listening.
#pragma once
#include "common.h"

namespace q::ear {

bool Available();
bool Listening();      // recording
bool Busy();           // recording or turning speech into text
float Level();         // microphone level 0..1 (for the light)
// Starts recording. done runs on the UI thread with the text ("" if nothing was understood);
// status texts are not needed: Listening()/Busy() tell the state.
void Start(std::function<void(const std::wstring& text)> done);
// Ends the recording now (push-to-talk released, mic clicked again) and transcribes it.
void Finish();
void Cancel();
// Tests: transcribes a 16 kHz mono WAV file.
bool TranscribeFile(const std::wstring& wav, std::wstring& text, double& seconds);
// Offscreen tests without the files or a microphone: 0 real, 1 available, 2 listening (level 0.6).
void TestFake(int state);

} // namespace q::ear
