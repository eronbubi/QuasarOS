// QuasarOS - Quasar Intelligence: local AI through Ollama (http://127.0.0.1:11434).
// Writing Tools (Ctrl+Alt+W), the assistant (press Ctrl twice), "Ask Quasar" in Spotlight and
// the rainbow edge glow while the model works. Everything runs on this computer.
#pragma once
#include "layer.h"
#include <atomic>

namespace q {

// ---- Settings ---------------------------------------------------------------------
constexpr const wchar_t* kAiDefaultModel = L"hf.co/Convergent-ch/Quasar-1.0";
bool AiEnabled();                     // settings.ini aiEnabled (default 1)
std::wstring AiModel();               // settings.ini aiModel (default kAiDefaultModel)
void AiSetModel(const std::wstring& m);

// ---- Ollama client ----------------------------------------------------------------
struct AiMessage { std::wstring role, content; };   // role: system | user | assistant

struct AiRequest {                    // handle of a running request
    std::atomic<bool> cancelled{false};
    void* http = nullptr;             // WinHTTP request handle (closed to cancel)
    CRITICAL_SECTION lock;
    AiRequest() { InitializeCriticalSection(&lock); }
    ~AiRequest() { DeleteCriticalSection(&lock); }
};
using AiRequestPtr = std::shared_ptr<AiRequest>;

struct AiChatOptions {
    float temperature = 0.4f;
    int maxTokens = 700;
    int numCtx = 8192;                // same for every request: another size makes Ollama reload the model
};

// Streams a chat answer. Callbacks run on the UI thread. onText gets the whole answer so far
// (think blocks removed). onDone gets the final text and an error text ("" = ok).
AiRequestPtr AiChat(std::vector<AiMessage> messages, AiChatOptions opt,
                    std::function<void(const std::wstring& soFar)> onText,
                    std::function<void(const std::wstring& text, const std::wstring& error)> onDone);
void AiCancel(const AiRequestPtr& r);
// Loads the model into memory in the background (hides the first-use delay).
void AiWarmUp();

// Short summary for other parts (notification summaries). done runs on the UI thread with
// the summary, or "" if Ollama or the model is not available.
void AiSummarize(const std::wstring& text, std::function<void(std::wstring)> done);

// ---- Status and model download ------------------------------------------------------
struct AiStatus {
    bool checked = false;             // a check has finished at least once
    bool running = false;             // Ollama answers
    bool hasModel = false;            // the configured model is installed
    std::wstring version;             // Ollama version
    std::vector<std::wstring> models; // installed models
};
AiStatus AiGetStatus();               // last known status (UI thread)
void AiRefreshStatus(std::function<void()> done = nullptr);
// Pulls the configured model. progress: 0..1 (or -1 unknown) and a status text, UI thread.
bool AiPulling();
float AiPullProgress();
std::wstring AiPullText();
void AiPullModel(std::function<void()> changed);
// Friendly text for the user when something fails (Ollama missing, model missing, ...).
std::wstring AiFriendlyError(const std::wstring& error);

// ---- Text helpers -----------------------------------------------------------------
// English name of the language the text is written in ("German", "English", ...).
std::wstring AiDetectLanguage(const std::wstring& text);
// Removes <think>...</think> blocks; an unfinished block at the end is dropped too.
std::wstring AiStripThink(const std::wstring& s);
std::wstring AiTrim(const std::wstring& s);

// ---- Edge glow ----------------------------------------------------------------------
// Each owner switches the glow on or off; it shows while at least one owner wants it.
void GlowSet(const void* owner, bool on);

// ---- Entry points -------------------------------------------------------------------
void AiWritingTools();                // Ctrl+Alt+W
void AiToggleAssistant();             // Ctrl, Ctrl
void AiCloseAll();
void AiOnGlobalClick(POINT p);        // closes AI panels on a click elsewhere

// Timer action of the assistant. The shell wires this to the Dynamic Island
// (IslandStartTimer); until then a small built-in fallback timer is used.
extern std::function<void(int seconds, const std::wstring& label)> AiTimerHook;

// Developer mode: no actions are executed, they are only written to the log.
extern bool g_aiDryRun;
// Developer mode: AI layers are drawn in memory only (no window on screen, no focus change).
extern bool g_aiHeadless;

// Base of the AI panels: shows itself on screen, or only in memory in headless mode.
class AiLayer : public Layer {
public:
    void aiShow(bool on, bool activate) {
        if (!g_aiHeadless) { show(on, activate); return; }
        visible_ = on;
        dirty_ = true;
    }
};
bool AiHeadlessSnapshot(const std::wstring& pngPath);

// ---- Spotlight answer view ------------------------------------------------------------
bool AiLooksLikeQuestion(const std::wstring& q);
class AiAnswerView {
public:
    void start(const std::wstring& question, std::function<void()> changed);
    void cancel();
    bool active() const { return active_; }
    bool busy() const { return busy_; }
    const std::wstring& text() const { return text_; }
    const std::wstring& question() const { return question_; }
    float height(float width) const;              // content height for this width
    void draw(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float alpha);
private:
    std::wstring question_, text_, error_;
    bool active_ = false, busy_ = false;
    AiRequestPtr req_;
    double started_ = 0;
    int gen_ = 0;
};

// ---- Small drawing helpers shared by the AI panels ------------------------------------
IDWriteTextFormat* AiWrapFont(float sizePx, bool mono = false, Weight w = Weight::Regular);
float AiTextHeight(const std::wstring& s, IDWriteTextFormat* f, float width);
void AiDrawWrapped(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r,
                   const D2D1_COLOR_F& c);
void AiDrawSparkle(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
// Animated "thinking" dots.
void AiDrawDots(ID2D1DeviceContext* dc, float x, float cy, float size, const D2D1_COLOR_F& c);

// ---- Ctrl double-tap detection (used by the keyboard hook) --------------------------
struct CtrlTapDetector {
    DWORD firstDown = 0;              // time of the first tap's key down
    bool down = false;                // Ctrl is held
    bool clean = false;               // current press had no other key
    bool armed = false;               // one clean tap done, waiting for the second
    DWORD pressStart = 0;
    DWORD window = 400;               // max ms between the two presses
    // Returns true when this event completes a double tap.
    bool onCtrl(bool isDown, DWORD t) {
        if (isDown) {
            if (down) return false;   // auto-repeat
            down = true;
            if (armed && t - firstDown <= window) { armed = false; clean = false; return true; }
            armed = false;
            clean = true;
            pressStart = t;
            return false;
        }
        if (!down) return false;
        down = false;
        if (clean && t - pressStart < 300) { armed = true; firstDown = pressStart; }
        clean = false;
        return false;
    }
    void onOther() { clean = false; armed = false; }
};

// Developer hooks for Writing Tools (--ai-demo).
struct AiWtDemo {
    std::wstring autoAction;          // run this action right after the panel opens
    bool autoReplace = false;         // press Replace when the answer is done
    std::function<void(bool ok)> afterReplace;
};
extern AiWtDemo g_wtDemo;

// Developer scenarios (--ai-demo ...). Returns false if the scenario is unknown.
bool AiDemoStart(const std::wstring& scenario, const std::wstring& text, const std::wstring& option);
int AiTestpadMain(const std::wstring& text);   // --ai-testpad: plain text window for tests

} // namespace q
