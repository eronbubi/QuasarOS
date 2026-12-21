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
// Spotlight (3.1): "morgen 10:00 Zahnarzt", "Freitag 14 Uhr Team", "24.12. Weihnachten", "today 3pm Call".
// False unless a day or a time was found and a title is left. Without a time the event lasts all day;
// with one it lasts an hour. now: the moment to count from (tests).
bool ParseQuick(const std::wstring& text, std::wstring& title, double& start, double& end, bool& allDay, double now = 0);
std::wstring AddEvent(const std::wstring& title, double start, double end, bool allDay);   // the new event's id
// "Tue 22 December, 10:00–11:00" in the UI language; end <= start: no end ("Tomorrow, 09:00", "Tomorrow")
std::wstring WhenText(double start, double end, bool allDay);

} // namespace q::calendar
