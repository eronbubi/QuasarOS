// QuasarOS - the app switcher in the macOS style (Alt+Tab; Alt sits where Cmd sits on a Mac
// keyboard). One icon per app in a glass panel, the name under the selected one. Releasing Alt
// switches; Esc cancels; Q quits the selected app; the key above Tab goes back. A quick
// Alt+Tab switches to the previous app without showing the panel.
// Alt+(key above Tab) without Tab cycles through the windows of the app in front.
#pragma once
#include "common.h"

namespace q::switcher {

void Next();          // Alt+Tab (opens the switcher on the first press)
void Prev();          // Alt+Shift+Tab, Alt+(key above Tab) while open, left arrow
void Commit();        // Alt released
void Cancel();        // Esc
void QuitSelected();  // Q
void ShowNow();       // the short delay before the panel appears is over
bool Open();
void CycleWindows();  // Alt+(key above Tab) without the switcher

} // namespace q::switcher
