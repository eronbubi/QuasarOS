// QuasarOS - first-run setup of Quasar Intelligence (Ollama, the Quasar-1.0 model, the voice).
#pragma once
#include "common.h"

namespace q {

struct AiSetupPlan {
    int ramMB = 0, vramMB = 0;
    bool nvidia = false;
    bool bigVoice = false;          // Qwen3-TTS 1.7B (NVIDIA, 6 GB graphics memory, 16 GB RAM), else 0.6B
    bool voiceOk = true;            // Qwen3-TTS fits (NVIDIA with 4 GB and 12 GB RAM); otherwise only Piper
    std::wstring ttsModel;
    bool needOllama = false, needModel = false, needVoice = false;   // needVoice: Qwen3-TTS
    bool needPiper = false;         // the fast voice, on every PC (small, runs on the processor)
    bool needWhisper = false;       // speech input: whisper.cpp + Whisper small (about 190 MB)
    int downloadMB = 0;             // rough size of everything that is missing
};
AiSetupPlan AiSetupMakePlan();
std::wstring AiSetupPlanText(const AiSetupPlan& p);   // one line for the log

void AiSetupMaybeOffer();   // first start of a new version: asks once with a card at the top right
void AiSetupStart();        // Settings: set up now (shows the card with the progress)
bool AiSetupRunning();
void HeadlessAiSetupCard(); // headless "aisetup": the card as it asks, nothing is installed

} // namespace q
