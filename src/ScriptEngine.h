#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class WidgetCanvas;

// The seam between the widget host (WidgetInstance: timers, canvas, settings, logs, the dock) and
// a script engine. The engine binds the host API (docs/widgets.md) to its language objects and
// calls back through ScriptHost; the host calls the widget's exported functions through
// ScriptEngine. QuickJsEngine.cpp is the implementation; another engine (Chakra) would implement
// the same two interfaces and nothing else would change.

// What the host tells the script about its dock and slot (the `dock` object).
struct ScriptDockInfo {
    std::string axis = "horizontal";  // "horizontal" | "vertical"
    std::string edge = "bottom";      // "bottom" | "top" | "left" | "right"
    std::string dockId;
    std::string widgetId;
    float width = 0, height = 0;  // the box, DIPs, upright (horizontal: main x cross)
    float main = 0, cross = 0;    // the same box along / across the dock
    float scale = 1.0f;           // physical px per DIP
    float iconSize = 48.0f;       // the dock's icon size, DIPs
    bool hovered = false;         // the pointer is over this widget
    bool magnified = false;       // the dock is magnifying (the pointer is on it)
    bool reduceMotion = false;
    bool locked = false;
    bool visible = true;          // the dock is on screen (not auto-hidden, not a hidden desktop dock)
    bool metric = true;           // config weather.units (system.units)
    bool clockDate = false;       // the dock's native clock shows its date (dock.clockDate)
    // Round 6 phase 6B: the widget is a standalone widget (a window of its own on the desktop,
    // WidgetWindow): its box is the window's client area (width / height), iconSize the shorter
    // side / 1.5, axis "horizontal", edge "bottom".
    bool standalone = false;
    // Round 6 phase 6C: the item's key (dock.itemKey): "<dockId>/<widgetId>#<n>" on a dock (the n-th
    // item of this widget on that dock), "<entry id>" for a standalone widget. Set by the instance.
    std::string itemKey;
    // Round 6 phase 6E: a preview instance (WidgetPreview: the settings window's widget drawer and
    // Widget library, dock.preview): drawn once on a virtual dock, every side effect is a no-op and
    // the providers answer with sample data (WidgetSamples).
    bool preview = false;
    // Theme colours, 0xAARRGGBB (dock.theme.*, as "#AARRGGBB").
    uint32_t text = 0, dateText = 0, accent = 0, background = 0, labelBackground = 0, labelText = 0,
             separator = 0, border = 0;
};

enum class ScriptLogLevel { Info, Warn, Error };

// What a script may ask of its host.
class ScriptHost {
public:
    virtual void Log(ScriptLogLevel level, const std::wstring& line) = 0;
    // A package file by its normalized path (Widgets::ResolvePath): modules and assets.
    virtual bool ReadFile(const std::string& path, std::string& bytes, std::wstring& error) = 0;
    // The canvas of the draw / measure in progress (null outside them).
    virtual WidgetCanvas* Canvas() = 0;
    virtual const ScriptDockInfo& Dock() const = 0;
    // The merged settings (Widgets::MergeSettings), a UTF-8 JSON object.
    virtual const std::string& SettingsJson() const = 0;
    // Timers: `id` is the engine's; the host calls ScriptEngine::FireTimer(id) when it is due.
    // False: refused (too many timers).
    virtual bool ScheduleTimer(int id, uint32_t ms, bool repeat) = 0;
    virtual void CancelTimer(int id) = 0;
    // Redraw the widget soon (coalesced; never inside the current call).
    virtual void RequestRedraw() = 0;
    // tick() every `ms` aligned to the time of day of `timeZone` ("" local; 0 ms: none), replacing
    // the manifest's refreshMs.
    virtual void SetRefresh(uint32_t ms, const std::wstring& timeZone) = 0;

    // --- permissions ---
    enum class Permission { Http, Shell, Audio, Media, Notifications, Calendar, Weather, Perf, Network, Input, Notify, Links };
    virtual bool Permitted(Permission p) const = 0;

    // --- storage: one JSON object per widget id, values as JSON text ---
    virtual bool StorageGet(const std::string& key, std::string& json) = 0;
    virtual bool StorageSet(const std::string& key, const std::string& json, std::wstring& error) = 0;
    virtual void StorageRemove(const std::string& key) = 0;
    virtual std::vector<std::string> StorageKeys() = 0;

    // --- http: starts a request (0 + `error` when refused: no permission, a host that is not
    // allowed, too many in flight). The result arrives later as ScriptEngine::Resolve(id, ...).
    virtual int HttpStart(const std::wstring& method, const std::wstring& url, const std::wstring& headers,
                          const std::string& body, uint32_t timeoutMs, std::wstring& error) = 0;

    // --- shell (permission "shell") ---
    virtual bool ShellOpen(const std::wstring& target, const std::wstring& args, std::wstring& error) = 0;
    // The folder's entries as a JSON array of { name, path, folder, size, modified }.
    virtual bool ShellList(const std::wstring& folder, std::string& json, std::wstring& error) = 0;
    // A key combination from a fixed allow-list ("win", "win+s" ...), sent with SendInput.
    virtual bool SendKeys(const std::wstring& name, std::wstring& error) = 0;

    // --- audio (permission "audio"): the default devices' volume / mute, the outputs ---
    // The endpoint state as a JSON object, or the app mixer as a JSON array.
    virtual bool AudioGet(bool apps, std::string& json, std::wstring& error) = 0;
    // "volume" / "appVolume" (0 - 1), "muted" / "micMuted" / "appMuted" (0 / 1), or "device".
    // Pass the device or app id in text for device and app operations.
    virtual bool AudioSet(const std::string& what, double number, const std::wstring& text, std::wstring& error) = 0;

    // --- media (permission "media"): the current media session ---
    virtual bool MediaGet(std::string& json, std::wstring& error) = 0;
    // "play", "pause", "toggle", "next", "previous".
    virtual bool MediaCommand(const std::string& command, std::wstring& error) = 0;
    // The current art as an image token for canvas.image ("" none).
    virtual bool MediaArt(std::string& token, std::wstring& error) = 0;
    // Round 23 phase 23A, media.seek: the current session to `seconds` from the track's start
    // (ignored when the session cannot seek).
    virtual bool MediaSeek(double seconds, std::wstring& error) = 0;

    // Round 23 phase 23A, widget.resize: a standalone widget asks for its window's client size in
    // DIPs (applied after the call returns, top-left kept, clamped to the window's limits). False:
    // not honoured (on a dock, a preview).
    virtual bool ResizeWindow(float w, float h) = 0;

    // --- notifications (permission "notifications", round 4 phase 9) ---
    // { state: "off" | "polling" | "denied", reason, unread, items: [ { id, app, appKey, title, body,
    // time, unread, balloon } ] } (newest first).
    virtual bool NotificationsGet(std::string& json, std::wstring& error) = 0;
    // "dismiss" / "activate" / "markRead" (`id`), "dismissAll", "openCentre".
    virtual bool NotificationsCommand(const std::string& command, double id, std::wstring& error) = 0;

    // --- calendar (permission "calendar", round 4 phase 13) ---
    // `what`: "feeds", "events" ({from, to}), "eventsOn" ({date}), "next" ({n}), "refresh",
    // "openPopup" ({date}); `args` a JSON object. The result as JSON (docs/widgets.md).
    virtual bool CalendarCall(const std::string& what, const std::string& args, std::string& json, std::wstring& error) = 0;

    // --- weather (permission "weather", round 4 phase 14): the dock's WeatherService ---
    // `what`: "get" (the forecast, docs/widgets.md), "refresh", "openSettings", "icon" ({code,
    // isDay, ink, water}: an image token for canvas.image); `args` a JSON object.
    virtual bool WeatherCall(const std::string& what, const std::string& args, std::string& json, std::wstring& error) = 0;

    // --- perf (permission "perf", round 6 phase 6D): the process's PerfService ---
    // `what`: "get" (`number`: the snapshot serial the script has; the JSON is "null" when it is
    // still the newest), "metrics" (`number`: the catalog serial it has; "null" when unchanged),
    // "hwinfo", "use" (start the service: onChange), "setInterval" (`number` ms; returns the
    // interval the service uses now). The result as JSON (docs/widgets.md "perf").
    virtual bool PerfCall(const std::string& what, double number, std::string& json, std::wstring& error) = 0;
    // perf.series(key, n): up to n newest values, oldest first (NaN: no value in that sample).
    virtual bool PerfSeries(const std::string& key, size_t n, std::vector<double>& out, std::wstring& error) = 0;

    // --- network (permission "network", round 27 phase 27B): the process's NetworkService ---
    // `what`: "get" (the state object, docs/widgets.md "network"). The result as JSON.
    virtual bool NetworkCall(const std::string& what, std::string& json, std::wstring& error) = 0;
    // --- input (permission "input", round 27 phase 27C): the process's InputService ---
    // `what`: "get" (the state object, docs/widgets.md "input"), "set" (`text`: a layout id or a
    // language tag), "next" (Windows + Space, as the user's own shortcut). The result as JSON.
    virtual bool InputCall(const std::string& what, const std::wstring& text, std::string& json, std::wstring& error) = 0;
    // --- notify (permission "notify", round 28 phase 28A): notify.banner ---
    // A banner on screen (the dock's reminder banner). False with `error` empty: refused by the
    // rate limit (the script gets false); false with `error`: thrown.
    virtual bool NotifyBanner(const std::wstring& title, const std::wstring& text, bool sound, std::wstring& error) = 0;
    // --- round 29 phase 29C ---
    // settings.set(key, value): `json` is the value as JSON. True: taken (written after the call,
    // onSettingsChanged follows); false with `error` empty: refused by the rate limit (the script
    // gets false); false with `error`: thrown (not a key of the manifest, a value the settings page
    // would not take).
    virtual bool SettingsSet(const std::wstring& key, const std::string& json, std::wstring& error) = 0;
    // links.open(url) (permission "links"): an http(s) URL in the browser, after the call, only
    // right after a click on the widget. False with `error` empty: no click just before (the script
    // gets false); false with `error`: thrown.
    virtual bool LinksOpen(const std::wstring& url, std::wstring& error) = 0;

    // --- popups (anchored on the widget's slot, beside the dock) ---
    // A popup the script draws (drawPopup) of w x h DIPs. `passive`: the passive kind (never takes
    // the focus, the mouse passes through it, not counted by PopupShown; e.g. a wheel's level bar).
    virtual bool PopupOpen(float w, float h, bool passive, bool fitHeight, std::wstring& error) = 0;
    virtual void PopupClose() = 0;
    virtual bool PopupShown() const = 0;
    virtual void PopupRedraw() = 0;
    // The dock's own folder popup for a folder / its window previews for an app (exe path or
    // AppUserModelID) that the dock shows.
    virtual bool PopupFolder(const std::wstring& path, const std::wstring& view, std::wstring& error) = 0;
    virtual bool PopupPreviews(const std::wstring& app, std::wstring& error) = 0;
    // The dock's own month calendar (the clock's CalendarPopup), anchored on the widget, showing
    // local day `day` (days since 1970; INT64_MIN: today).
    virtual bool PopupCalendar(int64_t day, std::wstring& error) = 0;
    // Round 6 phase 6C, popup.editText: a text editor window (TextEditorWindow) opened after the
    // current call returns. Returns the request's id (0 + `error` when refused: no editor here, one
    // is open already); the result arrives later as ScriptEngine::Settle(id, true, the text as a
    // JSON string or "null" when cancelled).
    struct EditTextRequest {
        std::wstring title = L"Edit";
        std::wstring text;
        std::wstring placeholder;
        bool multiline = true;
        uint32_t maxLength = 100000;
    };
    virtual int EditText(const EditTextRequest& request, std::wstring& error) = 0;

    // --- the widget's own package (no permission: modules and images come from it anyway) ---
    // Its files ("main.js", "faces/classic.json" ...), sorted.
    virtual std::vector<std::string> PackageFiles() = 0;

protected:
    ~ScriptHost() = default;
};

enum class ScriptStatus {
    Ok,
    Missing,      // the function is not exported (nothing ran)
    Threw,        // an uncaught exception (error: message and stack)
    TimedOut,     // the watchdog interrupted it (it ran longer than the time limit)
    OutOfMemory,  // the heap limit was reached
    // Round 25 phase 25A: a call into this script is on the stack already (a host call the script
    // made led back to it synchronously, or a message pumped inside it). No call into a script ever
    // starts inside another of its calls: the engine keeps this request and runs it once the host
    // calls RunDeferred (Deferred), or refuses one that cannot wait because its result is needed
    // now (Busy: draw, measure, drawPopup, onWheel, onPress). Neither ran anything.
    Deferred,
    Busy,
};

struct ScriptResult {
    ScriptStatus status = ScriptStatus::Ok;
    std::string json;    // the return value as JSON (undefined: empty)
    std::wstring error;  // Threw / TimedOut / OutOfMemory: what happened, with the stack
    double ms = 0.0;     // round 25 phase 25A: the wall time the call ran (0: nothing ran)
    bool Failed() const {
        return status == ScriptStatus::Threw || status == ScriptStatus::TimedOut || status == ScriptStatus::OutOfMemory;
    }
};

struct ScriptLimits {
    uint32_t timeLimitMs = 50;     // per call into the script (and the jobs it queued)
    size_t memoryLimit = 32u << 20;
    size_t stackLimit = 4u << 20;  // JS_SetMaxStackSize: well inside the exe's 8 MB stack
};

class ScriptEngine {
public:
    // The widget's exports the host calls (docs/widgets.md, "Exports").
    enum class Fn {
        Draw,
        Measure,
        Tick,
        OnClick,
        OnMiddleClick,
        OnWheel,
        OnHover,
        OnSettingsChanged,
        OnPress,
        OnDrop,
        DrawPopup,      // (canvas, dock): the script popup's content
        OnPopupClick,   // (event, dock)
        OnPopupClose,   // (event, dock): the popup closed (by itself or popup.close())
        OnVisibilityChange,  // ({ visible }, dock): the dock was hidden / shown
        // Round 23 phase 23A: a press onPress claimed (it returned true): the held left button's
        // moves and its end (release, or the capture lost: `cancelled`).
        OnDrag,     // ({ x, y }, dock)
        OnRelease,  // ({ x, y, cancelled }, dock)
        OnPopupWheel,  // ({ delta, notches }, dock)
        Count
    };

    virtual ~ScriptEngine() = default;
    // Evaluates the main module (`mainPath`, normalized) with its imports.
    virtual ScriptResult Load(const std::string& mainPath) = 0;
    virtual bool Has(Fn fn) const = 0;
    // Calls an export. Draw / Measure get (canvas, dock); OnSettingsChanged (settings, dock); the
    // others (event, dock) with the event parsed from `eventJson`.
    virtual ScriptResult Call(Fn fn, const std::string& eventJson) = 0;
    virtual ScriptResult FireTimer(int id) = 0;
    // An http request finished: resolves (ok, `json` = the response object as JSON) or rejects
    // (`json` = the error message as a JSON string) its promise, then runs the jobs that follow.
    virtual ScriptResult Resolve(int id, bool ok, const std::string& json) = 0;
    // Round 6 phase 6C: settles the promise of a host request (popup.editText) `id`: resolves it
    // with the JSON value `json` (ok), or rejects it with an Error whose message is `json` (a JSON
    // string), then runs the jobs that follow. An unknown id does nothing.
    virtual ScriptResult Settle(int id, bool ok, const std::string& json) = 0;
    // The settings changed (re-read through ScriptHost::SettingsJson before the next call).
    virtual void SettingsChanged() = 0;
    // Bytes allocated by the script heap (JS_ComputeMemoryUsage malloc_size).
    virtual size_t HeapBytes() = 0;
    // A provider changed ("audio", "media", "notifications", "calendar", "weather", "perf", "network",
    // "input" (round 27)): its onChange listeners
    // run with its new state. "calendarReminder": the onReminder listeners get `payload` (JSON);
    // "storage" (round 6 phase 6C): storage.onChange listeners get `payload` ({ key }, JSON).
    virtual ScriptResult Emit(const std::string& channel, const std::string& payload = {}) = 0;

    // --- round 25 phase 25A: re-entry ---
    // A call into the script is on the stack (every entry above then answers Deferred / Busy).
    virtual bool Busy() const = 0;
    // The calls kept while it was busy (in order; repeats of the same timer, provider channel,
    // hover / drag / visibility / settings / tick coalesced; bounded, and a chain of calls that
    // keep re-triggering one another through RunDeferred is cut after a few rounds with a warning).
    virtual size_t DeferredCalls() const = 0;
    // Runs the oldest kept call (not while Busy); `what` names it for the host's messages.
    virtual ScriptResult RunDeferred(std::string& what) = 0;
};

std::unique_ptr<ScriptEngine> CreateQuickJsEngine(ScriptHost& host, const ScriptLimits& limits);

// Round 29 phase 29A (`WinDock.exe --validate-widget`): parses and compiles `source` as an ES module
// named `name` in a throwaway runtime of its own: no host API is bound, nothing runs (not even the
// top-level code). Compiling a module also compiles its static imports (QuickJS-ng resolves them
// then): `read` gives a package file by its normalized path (Widgets::ResolvePath rules, as the
// widget's own loader). True when it all compiles; else `message` (the engine's error text) and the
// position (`line` / `column` 1-based, 0 when the engine gave none) in `where` (the file it is in).
bool CheckScriptSyntax(const std::string& source, const std::string& name,
                       const std::function<bool(const std::string& path, std::string& bytes)>& read, std::wstring& message,
                       std::string& where, int& line, int& column);
