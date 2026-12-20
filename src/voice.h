// QuasarOS - the voice of the Quasar assistant (Qwen3-TTS, fully local).
// A small Python worker (voice\quasar_tts.py next to QuasarOS.exe) loads Qwen3-TTS once and
// turns sentences into WAV files; QuasarOS plays them one after the other. The worker talks over
// stdin/stdout only (no network port), starts on the first answer that is spoken and ends after a
// few idle minutes so the graphics memory is free again (games).
#pragma once
#include "common.h"

namespace q {

bool VoiceWanted();                    // settings.ini aiVoice (default 1)
std::wstring VoicePython();            // python.exe with qwen-tts ("" if none was found)
bool VoiceAvailable();                 // Python and the worker script are there
std::wstring VoiceStatusText();        // for the settings page
// Speaks text (split into sentences, queued). language: English name from AiDetectLanguage.
// Languages Qwen3-TTS does not know (Hindi, Arabic, ...) are skipped.
void VoiceSpeak(const std::wstring& text, const std::wstring& language);
void VoiceStop();                      // stops at once and drops everything queued
void VoicePrepare();                   // loads the voice model in the background (assistant opened)
bool VoiceSpeaking();                  // playing, or waiting for queued audio
float VoiceLevel();                    // loudness of what plays now, 0..1 (assistant orb)
void VoiceShutdown();                  // ends the worker (QuasarOS exits)
// Developer/headless: writes one sentence to a WAV file without playing it. done(ok) on the UI thread.
void VoiceRenderToFile(const std::wstring& text, const std::wstring& language, const std::wstring& wav,
                       std::function<void(bool ok, double seconds)> done);

} // namespace q
