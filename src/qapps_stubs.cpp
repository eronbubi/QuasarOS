// Temporary stubs while the 3.0 apps are being written.
#include "common.h"
#define STUB(ns) namespace q::ns { void Open(const std::wstring&) {} bool IsOpen() { return false; } void Close() {} HWND Window() { return nullptr; } void TestCmd(const std::wstring&) {} }





STUB(account)
