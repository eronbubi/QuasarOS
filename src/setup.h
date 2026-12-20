// QuasarOS - Setup Assistant (setup.cpp).
#pragma once
#include "common.h"

namespace q::setup {

void Show(bool full);                    // full: every step; else only "New in 3.0"
bool IsOpen();
void NoteFirstRun();                     // main: before anything writes settings.ini
void MaybeShowAtStart();                 // shell start: new users get every step, others the news once
void TestCmd(const std::wstring& cmd);   // headless: "setup <step>"

} // namespace q::setup
