// QuasarOS - Reminders: public helpers for Spotlight, widgets, StandBy and the cloud sync.
#pragma once
#include "common.h"

namespace q::reminders {

struct Item {
    std::wstring id, title, list;
    double due = 0;          // 0 = no date
    bool hasTime = false, flag = false;
    uint32_t color = 0x0A84FF;
};
std::vector<Item> Today(int max = 8);          // due today or overdue, not done
std::vector<Item> Search(const std::wstring& query, int max = 5);
int OpenCount();
int DueCount();                                 // open ones due today or overdue (the Dock badge)
std::vector<Item> OpenList(int max = 6);       // not done: dated ones first (widget)
void Add(const std::wstring& title, double due = 0, bool hasTime = false);   // quick add (widget, Spotlight)
void Complete(const std::wstring& id);          // ticks it off (widgets)
void Open(const std::wstring& arg);             // arg: reminder id or empty
void Tick();                                    // shell clock: due notifications
void Reload();

} // namespace q::reminders
