// QuasarOS - start at sign-in.
// A per-user Task Scheduler task with a logon trigger starts QuasarOS right away. Entries under
// HKCU\...\Run are started by Windows only after a startup delay that can reach minutes when
// several apps start with Windows. The Run entry is the fallback if the task cannot be created.
#include "shell.h"
#include <taskschd.h>
#define SECURITY_WIN32
#include <security.h>
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "secur32.lib")

namespace q {

static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kTaskName = L"QuasarOS";

struct BStr {
    BSTR b;
    explicit BStr(const std::wstring& s) : b(SysAllocString(s.c_str())) {}
    ~BStr() { SysFreeString(b); }
    operator BSTR() const { return b; }
};

static std::wstring ExePath() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    return exe;
}

static std::wstring CurrentUser() {
    wchar_t buf[256];
    ULONG n = 256;
    if (GetUserNameExW(NameSamCompatible, buf, &n)) return buf;
    return L"";
}

static ComPtr<ITaskFolder> RootFolder() {
    ComPtr<ITaskService> svc;
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&svc)))) return nullptr;
    VARIANT e;
    VariantInit(&e);
    if (FAILED(svc->Connect(e, e, e, e))) return nullptr;
    ComPtr<ITaskFolder> root;
    if (FAILED(svc->GetFolder(BStr(L"\\"), &root))) return nullptr;
    return root;
}

// True only if the task exists AND is enabled (it can be switched off in Task Scheduler).
static bool TaskExists() {
    auto root = RootFolder();
    if (!root) return false;
    ComPtr<IRegisteredTask> t;
    if (FAILED(root->GetTask(BStr(kTaskName), &t)) || !t) return false;
    VARIANT_BOOL en = VARIANT_TRUE;
    if (SUCCEEDED(t->get_Enabled(&en)) && en == VARIANT_FALSE) return false;
    return true;
}

// Task Manager > Startup apps can disable the Run entry without removing it.
static bool RunEntryApproved() {
    BYTE data[12] = {};
    DWORD sz = sizeof(data);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run",
                     L"QuasarOS", RRF_RT_REG_BINARY, nullptr, data, &sz) != ERROR_SUCCESS)
        return true;   // no entry: enabled
    return (data[0] & 1) == 0;   // 02 = enabled, 03 = disabled
}

static bool CreateLogonTask() {
    ComPtr<ITaskService> svc;
    if (FAILED(CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&svc)))) return false;
    VARIANT e;
    VariantInit(&e);
    if (FAILED(svc->Connect(e, e, e, e))) return false;
    ComPtr<ITaskFolder> root;
    ComPtr<ITaskDefinition> def;
    if (FAILED(svc->GetFolder(BStr(L"\\"), &root)) || FAILED(svc->NewTask(0, &def))) return false;
    std::wstring user = CurrentUser();
    std::wstring exe = ExePath();
    std::wstring dir = exe.substr(0, exe.find_last_of(L'\\'));

    ComPtr<IRegistrationInfo> ri;
    if (SUCCEEDED(def->get_RegistrationInfo(&ri))) {
        ri->put_Author(BStr(L"QuasarOS"));
        ri->put_Description(BStr(L"Starts QuasarOS when you sign in."));
    }
    ComPtr<IPrincipal> pr;
    if (SUCCEEDED(def->get_Principal(&pr))) {
        pr->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
        pr->put_RunLevel(TASK_RUNLEVEL_LUA);
        if (!user.empty()) pr->put_UserId(BStr(user));
    }
    ComPtr<ITaskSettings> st;
    if (SUCCEEDED(def->get_Settings(&st))) {
        st->put_StartWhenAvailable(VARIANT_TRUE);
        st->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
        st->put_StopIfGoingOnBatteries(VARIANT_FALSE);
        st->put_ExecutionTimeLimit(BStr(L"PT0S"));   // runs as long as the session
        st->put_Priority(4);                         // normal priority (tasks default to below normal)
        st->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW);
    }
    ComPtr<ITriggerCollection> tc;
    ComPtr<ITrigger> trig;
    if (FAILED(def->get_Triggers(&tc)) || FAILED(tc->Create(TASK_TRIGGER_LOGON, &trig))) return false;
    ComPtr<ILogonTrigger> lt;
    if (SUCCEEDED(trig.As(&lt)) && !user.empty()) lt->put_UserId(BStr(user));
    ComPtr<IActionCollection> ac;
    ComPtr<IAction> act;
    ComPtr<IExecAction> ea;
    if (FAILED(def->get_Actions(&ac)) || FAILED(ac->Create(TASK_ACTION_EXEC, &act)) || FAILED(act.As(&ea))) return false;
    ea->put_Path(BStr(exe));
    ea->put_Arguments(BStr(L"--autostart"));
    ea->put_WorkingDirectory(BStr(dir));
    ComPtr<IRegisteredTask> reg;
    VARIANT sddl;
    VariantInit(&sddl);
    VARIANT vuser;
    VariantInit(&vuser);
    HRESULT hr = root->RegisterTaskDefinition(BStr(kTaskName), def.Get(), TASK_CREATE_OR_UPDATE, vuser, e,
                                              TASK_LOGON_INTERACTIVE_TOKEN, sddl, &reg);
    Log(L"autostart task: 0x%08X", hr);
    return SUCCEEDED(hr);
}

static void DeleteLogonTask() {
    if (auto root = RootFolder()) root->DeleteTask(BStr(kTaskName), 0);
}

static void SetRunKey(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        std::wstring v = L"\"" + ExePath() + L"\" --autostart";
        RegSetValueExW(k, L"QuasarOS", 0, REG_SZ, (const BYTE*)v.c_str(), (DWORD)((v.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(k, L"QuasarOS");
    }
    RegCloseKey(k);
}

bool AutostartEnabled() {
    DWORD sz = 0;
    bool run = RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"QuasarOS", RRF_RT_REG_SZ, nullptr, nullptr, &sz) == ERROR_SUCCESS &&
               RunEntryApproved();
    return run || TaskExists();
}

void SetAutostart(bool on) {
    if (on) {
        bool task = CreateLogonTask();
        SetRunKey(!task);   // the Run entry only as fallback, never both
    } else {
        DeleteLogonTask();
        SetRunKey(false);
    }
    g.autostart = on;
    Log(L"autostart %d", on);
}

} // namespace q
