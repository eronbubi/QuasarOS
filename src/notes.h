// QuasarOS - Notes: public helpers for Spotlight, widgets and the cloud sync (notes.cpp).
#pragma once
#include "common.h"

namespace q::notes {

struct Hit {
    std::wstring id, title, snippet;
    double modified = 0;
};
std::vector<Hit> Search(const std::wstring& query, int max = 5);
std::vector<Hit> Recent(int max = 4);
std::wstring TitleOf(const std::wstring& text);
void Open(const std::wstring& arg);   // arg: a note id, "*new" (Quick Note) or empty
std::wstring Add(const std::wstring& text);   // a new note with this text (Spotlight action); its id
void Reload();                        // after the sync replaced notes.txt
// tests (account sync test): open a note, type into it, the editor's text
void TestOpenNote(const std::wstring& id);
void TestType(const std::wstring& text);
std::wstring TestEditorText();
void TestCommit();

} // namespace q::notes
