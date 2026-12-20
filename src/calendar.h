// QuasarOS - Calendar: public helpers for widgets, StandBy, the Notification Center, Spotlight and
// the cloud sync (calendar.cpp).
#pragma once
#include "common.h"

namespace q::calendar {

struct Occ {
    std::wstring key;          // event id (local) or uid (subscription) + start
    std::wstring eventId;      // local event id, empty for subscribed events
    std::wstring title, location, notes, calName;
    double start = 0, end = 0; // seconds since 1970 (UTC)
    bool allDay = false, readOnly = false;
    uint32_t color = 0x0A84FF;
    int alert = -1;            // minutes before, -1 none
};

// Events between from and to (UTC seconds), sorted by start; hidden calendars are left out.
std::vector<Occ> Between(double from, double to);
std::vector<Occ> Upcoming(int max, double days = 7);   // from now on (running ones included)
std::vector<Occ> Search(const std::wstring& query, int max = 5);
void Open(const std::wstring& arg);   // arg: "" or a day "2026-12-24" or an event id
void Tick();                          // shell clock: alerts and subscription refresh
void Reload();

} // namespace q::calendar
