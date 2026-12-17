#pragma once

#include <Unknwn.h>
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite.h>

#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "DockElement.h"
#include "HttpClient.h"
#include "Renderer.h"
#include "ScriptEngine.h"
#include "WidgetCanvas.h"
#include "WidgetPackage.h"

class WidgetRuntime;
class StartMenuPlacer;
class WeatherService;
class TextEditorWindow;

// One script widget on one dock (a `{ "kind": "widget", "id": ... }` item): its package, its own
// script runtime (QuickJS: one runtime per instance, so a widget's heap limit, watchdog and garbage
// collector are its own; ~150 KB each), its canvas, timers, settings and log. Owned by the dock
// window (DockWindow::widgets_, keyed by "<id>#<n>"), so it survives the element rebuilds that
// every item-list change causes; the dock's ScriptWidgetElement forwards layout, drawing and input.
//
// States: Ok; Error (the package is missing / unreadable, or the script threw an uncaught
// exception: an error tile with the message is shown until a reload); Suspended (a call ran past
// the manifest's timeLimitMs and the watchdog stopped it: the same tile, no more calls until a
// reload). Reload (ItemCommand 809, DockCommand 126) re-reads the package and starts over.
// Round 25 phase 25D: NeedsConsent (a widget from the widgets folder whose permissions, or whose
// replacing a built-in, the user has not allowed: Widgets::ConsentOf). Its script is never loaded;
// the tile says "Needs permission" and a click on it asks for the consent dialog
// (WidgetRuntime::RequestConsent). A grant or a revoke reloads it (ConsentChanged).
class WidgetInstance final : private ScriptHost, private WidgetCanvas::LayerSink {
public:
    enum class State { Ok = 0, Error = 1, Suspended = 2, NeedsConsent = 3 };

    // The dock that shows the widget.
    class Client {
    public:
        // The widget wants to be redrawn (and re-measured). Called from inside script calls:
        // the dock must defer the redraw (post it).
        virtual void WidgetChanged(WidgetInstance& widget) = 0;
        // The widget asked for a popup to open / close / redraw (TakePopupRequest). Called from
        // inside script calls: the dock defers it.
        virtual void WidgetPopupRequest(WidgetInstance& widget) = 0;
        // The widget's script popup is on screen (not counting a passive one).
        virtual bool WidgetPopupShown(const WidgetInstance& widget) const = 0;
        // The widget's passive popup (popup.open(w, h, { passive: true })) is on screen.
        virtual bool WidgetPassiveShown(const WidgetInstance& widget) const = 0;
        // notifications.activate(id): the app of notification `id` to the front (or started).
        virtual bool WidgetActivateNotification(uint32_t id) = 0;
        // notifications.openCentre(): the dock's notification centre popup over the widget (toggles).
        virtual bool WidgetOpenCentre(WidgetInstance& widget) = 0;
        // popup.editText (round 6 phase 6C): the window that owns the widget's text editor (null:
        // no editor here, the request is refused), the widget's box in screen px, whether the
        // editor is topmost (its owner is) and the side it goes to.
        struct EditorPlace {
            HWND owner = nullptr;
            RECT box{};
            bool topmost = false;
            int side = 0;  // TextEditorWindow::Side: 0 above, 1 below, 2 right, 3 left
        };
        virtual EditorPlace WidgetEditorPlace(const WidgetInstance& widget) const = 0;
        // The widget's editor opened / closed (the dock holds itself shown while it is open).
        virtual void WidgetEditorChanged(WidgetInstance& widget, bool open) = 0;
        // Round 16 phase 16A: the Start menu's placer for shell.sendKeys('start-near') (App's one
        // instance through DockShared). Null: none (previews), the key is sent as 'win'.
        virtual StartMenuPlacer* WidgetStartPlacer() { return nullptr; }
        // Round 23 phase 23A, widget.resize: the widget asks for its box to be w x h DIPs. Called
        // from inside a script call: the window defers it. False: not honoured (a dock: the dock
        // sizes its slots from measure()).
        virtual bool WidgetResize(WidgetInstance&, float /*w*/, float /*h*/) { return false; }

    protected:
        ~Client() = default;
    };

    // What the widget asked of its popup (popup.open / close / redraw / folder / previews).
    struct PopupRequest {
        enum class Kind { None, Open, Close, Redraw, Folder, Previews, Calendar, WeatherSettings };
        Kind kind = Kind::None;
        float width = 0, height = 0;  // Open: DIPs
        bool passive = false;         // Open: the passive kind (ScriptPopup in hover mode, mouse-transparent)
        bool fitHeight = false;       // Open: limit an interactive popup to the monitor's work area
        std::wstring arg;             // Folder: the path; Previews: the app
        int64_t day = INT64_MIN;      // Calendar: the local day to show (INT64_MIN: today)
        std::wstring view;            // Folder: "auto" / "grid" / "list" ("" auto)
    };

    struct LogLine {
        SYSTEMTIME time{};
        ScriptLogLevel level = ScriptLogLevel::Info;
        std::wstring text;
    };

    // `dock`: what the script sees as `dock` while its module loads (SetDock updates it later).
    // `weather`: the place its `weather` provider answers for (ScriptWeatherOf; SetWeatherConfig).
    // Round 6 phase 6E: `dock.preview` makes a preview instance (WidgetPreview): it never registers
    // with the runtime (no instance list, Console, timers, watch or providers), its settings are the
    // manifest's `preview.settings` over the defaults, every side effect is a no-op and the
    // providers answer with WidgetSamples; it is measured and drawn once (DrawInto) and destroyed.
    WidgetInstance(WidgetRuntime& runtime, Client& client, ID2D1Factory1* d2d, IDWriteFactory* dwrite,
                   std::wstring id, std::wstring key, std::wstring itemSettings, const ScriptDockInfo& dock,
                   const WeatherConfig& weather);
    ~WidgetInstance();
    WidgetInstance(const WidgetInstance&) = delete;
    WidgetInstance& operator=(const WidgetInstance&) = delete;

    const std::wstring& Id() const { return id_; }
    const std::wstring& Key() const { return key_; }
    State GetState() const { return state_; }
    const std::wstring& ErrorText() const { return error_; }
    std::wstring Name() const;
    const Widgets::Package* Package() const { return package_.get(); }
    const ScriptDockInfo& DockInfo() const { return dock_; }

    // Loads (again) the package and the script. The first load happens in the constructor.
    void Reload();
    // Round 25 phase 25D: the user granted or revoked this widget's consent: reloads when what it
    // runs no longer matches (NeedsConsent but now allowed, or running but no longer allowed).
    void ConsentChanged();
    // --- popup.editText (round 6 phase 6C) ---
    // Opens the editor asked for in the last script call (the host calls it from its posted popup
    // request handler, never inside a script call). No-op without a pending request.
    void OpenPendingEditor();
    bool EditorOpen() const { return editor_ != nullptr; }
    HWND EditorHwnd() const;
    // Closes the open editor as OK (true) / Cancel (false) would (automation). False: none open.
    bool CloseEditor(bool ok);
    // The item's `settings` object changed (raw JSON): onSettingsChanged(settings) and a redraw.
    void SetSettings(const std::wstring& itemSettings);
    // Round 5 phase A: the place of its `weather` provider (its own settings' place, else its
    // dock's first weather item's, else the defaults). A new place moves it to that place's service.
    void SetWeatherConfig(const WeatherConfig& weather);
    const WeatherConfig& WeatherCfg() const { return weather_; }
    // The dock's view of the widget (axis, edge, theme, scale ...), before measuring and drawing.
    void SetDock(const ScriptDockInfo& info);
    void SetMagnified(bool magnified) { dock_.magnified = magnified; }
    // Round 6 phase 6B, a standalone widget (ScriptDockInfo::standalone): its box is this size in
    // DIPs (the window's client area); Measure returns it without asking measure() or the manifest.
    void SetStandaloneBox(float widthDip, float heightDip);
    // The dock went off / came back on screen (auto-hide, a desktop dock): dock.visible and
    // onVisibilityChange({ visible }) when it changed. Round 26 phase 26A: off screen the refresh
    // tick pauses and redraw requests are kept; on screen one catch-up tick and one redraw.
    void SetVisible(bool visible);
    // Round 27: the dock / window shows it, or a popup of it is open (WidgetRuntime: the network and
    // input providers go quiet while none of their users can be seen).
    bool CanBeSeen() const;
    // The system time / time zone changed or the machine resumed: aligned refreshes are re-aligned
    // and a refreshing widget ticks at once.
    void TimeChanged();

    // The box in physical px (main along the dock, cross across it): measure(), else the
    // manifest's size hint for the axis. Cached until the widget asks for a redraw.
    ElementSize Measure(const LayoutContext& ctx);
    // Draws the content (or the error tile) into the slot's surface, at the last Measure's size.
    HRESULT Render(Renderer& renderer, Layer& layer, const LayoutContext& ctx);
    // Round 6 phase 6E (a preview): the box of the last Measure in px (upright), and a draw of the
    // content into `dc` (its transform maps the box's top-left; already cleared). An error leaves
    // the instance in the Error / Suspended state (nothing drawn).
    void PixelSize(UINT& w, UINT& h) const;
    void DrawInto(ID2D1DeviceContext* dc);
    bool Preview() const { return preview_; }

    // Input on the widget's box; x / y in DIPs from its top-left (upright).
    // Round 23 phase 23A: true when onPress returned true: the widget claims the held button (the
    // dock / window then starts no drag or move of its own, forwards the pointer's moves to Drag
    // and ends with Release instead of a click).
    bool Press(float x, float y);
    bool Capturing() const { return capturing_; }
    // The claimed button moved (onDrag) / went up or the capture was lost (onRelease, `cancelled`).
    // No-ops unless Capturing().
    void Drag(float x, float y);
    void Release(float x, float y, bool cancelled);
    // `closedPopup`: the press closed this widget's popup (a click on the widget toggles it).
    void Click(float x, float y, bool closedPopup = false);
    void MiddleClick(float x, float y);
    // True if the widget consumed it (its onWheel returned true).
    bool Wheel(float x, float y, int delta, bool horizontal);
    void Hover(bool inside, float x, float y);
    // Files dropped on the widget: it exports onDrop and has the "shell" permission.
    bool AcceptsDrops() const;
    void Drop(const std::vector<std::wstring>& files, float x, float y);

    // --- its popup (hosted by the dock) ---
    bool PopupShownNow() const { return client_.WidgetPopupShown(*this); }
    PopupRequest TakePopupRequest() {
        PopupRequest r = popupRequest_;
        popupRequest_ = PopupRequest{};
        return r;
    }
    // Round 28 phase 28A, notify.banner: the banner the script asked for, handed to the dock / the
    // standalone window with the popup requests (WidgetPopupRequest). False: none waiting.
    struct Banner {
        std::wstring title, text;
        bool sound = false;
    };
    bool TakeBanner(Banner& out) {
        if (!bannerPending_) return false;
        out = std::move(banner_);
        banner_ = Banner{};
        bannerPending_ = false;
        return true;
    }
    // The limits notify.banner enforces per instance (docs/widgets.md "notify").
    static constexpr size_t kBannerTitleMax = 80, kBannerTextMax = 160;
    static constexpr double kBannerGapMs = 5000.0;
    // drawPopup(canvas, dock) into the popup's surface (w x h DIPs at `scale`).
    void RenderPopup(ID2D1DeviceContext* dc, float w, float h, float scale);
    void PopupClick(float x, float y, int button);
    void PopupWheel(int delta);
    // The popup closed (by itself, or the dock closed it): onPopupClose({ passive }).
    void PopupClosed(bool passive = false);

    // WidgetRuntime: a provider this widget used changed ("audio", "media", "perf" ...).
    void ProviderChanged(const char* channel, const std::string& payload = {});
    // WidgetRuntime: an http request of generation `generation` finished.
    void OnHttpResult(uint64_t generation, int id, const Http::Result& result);
    // WidgetRuntime (round 6 phase 6C): another instance of this widget id changed storage key
    // `key` (storage.onChange).
    void StorageChanged(const std::string& key);
    // A folder widget with `watch`: its id and canonical folder (false: not watched).
    bool WatchFolder(std::wstring& id, std::wstring& folder) const;
    // A line of the host's own in the widget's log (reloads, file changes).
    void Note(const std::wstring& line) { Log(ScriptLogLevel::Info, line); }
    // Round 29 phase 29C (WidgetRuntime, posted): the settings.set changes since the last call
    // ("key" -> JSON, validated), for the writer.
    std::vector<std::pair<std::wstring, std::wstring>> TakeSettingsWrites() {
        std::vector<std::pair<std::wstring, std::wstring>> out = std::move(pendingSettings_);
        pendingSettings_.clear();
        return out;
    }

    // Round 25 phase 25A, WidgetRuntime (posted, PostDeferred): what had to wait while a call into
    // this script was on the stack runs now: an engine that failed or a reload asked for meanwhile,
    // shell.open / notifications.activate (they can pump messages, so they never run inside a
    // call), the redraws skipped, then the calls the engine kept (ScriptEngine::RunDeferred).
    // Nothing while a call is still on the stack (that call's end posts it again).
    void RunDeferred();

    // A redraw was requested since the last Render (clears the flag).
    bool TakeChanged() {
        const bool c = changed_;
        changed_ = false;
        return c;
    }
    // WidgetRuntime: timer `id` (0: the refresh tick) is due.
    void OnTimer(int id);

    // weather.get()'s object (docs/widgets.md "weather"), UTF-8 JSON; `place`: the widget's own
    // place (its name and label; the service may be shared with another item of the same place).
    static std::string WeatherJson(const WeatherService& weather, const WeatherConfig& place);

    // Diagnostics (QueryState, the Console).
    size_t HeapBytes() const { return engine_ ? engine_->HeapBytes() : 0; }
    uint64_t DrawCount() const { return draws_; }
    const std::deque<LogLine>& LogLines() const { return log_; }
    uint64_t LogTotal() const { return logTotal_; }

private:
    static constexpr size_t kMaxLogLines = 500;
    static constexpr size_t kMaxTimers = 64;

    // --- ScriptHost ---
    void Log(ScriptLogLevel level, const std::wstring& line) override;
    bool ReadFile(const std::string& path, std::string& bytes, std::wstring& error) override;
    WidgetCanvas* Canvas() override { return inCanvas_ ? &canvas_ : nullptr; }
    const ScriptDockInfo& Dock() const override { return dock_; }
    const std::string& SettingsJson() const override { return settings_; }
    bool ScheduleTimer(int id, uint32_t ms, bool repeat) override;
    void CancelTimer(int id) override;
    void RequestRedraw() override;
    void SetRefresh(uint32_t ms, const std::wstring& timeZone) override;
    bool Permitted(Permission p) const override;
    bool StorageGet(const std::string& key, std::string& json) override;
    bool StorageSet(const std::string& key, const std::string& json, std::wstring& error) override;
    void StorageRemove(const std::string& key) override;
    std::vector<std::string> StorageKeys() override;
    int HttpStart(const std::wstring& method, const std::wstring& url, const std::wstring& headers,
                  const std::string& body, uint32_t timeoutMs, std::wstring& error) override;
    bool ShellOpen(const std::wstring& target, const std::wstring& args, std::wstring& error) override;
    bool ShellList(const std::wstring& folder, std::string& json, std::wstring& error) override;
    bool SendKeys(const std::wstring& name, std::wstring& error) override;
    bool AudioGet(bool apps, std::string& json, std::wstring& error) override;
    bool AudioSet(const std::string& what, double number, const std::wstring& text, std::wstring& error) override;
    bool MediaGet(std::string& json, std::wstring& error) override;
    bool MediaCommand(const std::string& command, std::wstring& error) override;
    bool MediaArt(std::string& token, std::wstring& error) override;
    bool MediaSeek(double seconds, std::wstring& error) override;
    bool ResizeWindow(float w, float h) override;
    bool NotificationsGet(std::string& json, std::wstring& error) override;
    bool NotificationsCommand(const std::string& command, double id, std::wstring& error) override;
    bool PopupOpen(float w, float h, bool passive, bool fitHeight, std::wstring& error) override;
    void PopupClose() override;
    bool PopupShown() const override { return client_.WidgetPopupShown(*this); }
    void PopupRedraw() override;
    bool PopupFolder(const std::wstring& path, const std::wstring& view, std::wstring& error) override;
    bool PopupPreviews(const std::wstring& app, std::wstring& error) override;
    bool PopupCalendar(int64_t day, std::wstring& error) override;
    int EditText(const EditTextRequest& request, std::wstring& error) override;
    // The editor closed (OK: the text; else cancelled): its promise settles.
    void OnEditorDone(uint64_t generation, int id, bool ok, const std::wstring& text);
    // The editor goes without settling anything (a reload, a failure, the instance goes).
    void DropEditor(bool tellClient);
    // dock_.itemKey from the dock id and the instance key.
    void UpdateItemKey();
    bool CalendarCall(const std::string& what, const std::string& args, std::string& json, std::wstring& error) override;
    bool WeatherCall(const std::string& what, const std::string& args, std::string& json, std::wstring& error) override;
    bool PerfCall(const std::string& what, double number, std::string& json, std::wstring& error) override;
    bool PerfSeries(const std::string& key, size_t n, std::vector<double>& out, std::wstring& error) override;
    bool NetworkCall(const std::string& what, std::string& json, std::wstring& error) override;  // round 27 phase 27B
    bool InputCall(const std::string& what, const std::wstring& text, std::string& json, std::wstring& error) override;  // 27C
    bool NotifyBanner(const std::wstring& title, const std::wstring& text, bool sound, std::wstring& error) override;  // 28A
    // --- round 29 phase 29C ---
    bool SettingsSet(const std::wstring& key, const std::string& json, std::wstring& error) override;
    bool LinksOpen(const std::wstring& url, std::wstring& error) override;
    // The hosts the user typed into this item's host settings and allowed (Http::Request::userHosts).
    std::vector<std::wstring> UserHosts() const;
    // The plain values of its secret settings (4 characters or more): replaced by "[secret]" in
    // every line of its log and in its error tile.
    void UpdateSecrets();
    std::wstring Redact(const std::wstring& text) const;
    std::vector<std::wstring> secrets_;
    // settings.set: what waits for the runtime's posted write, and the rate limit (a bucket of
    // kSettingsBurst writes, one more every kSettingsRefillMs).
    std::vector<std::pair<std::wstring, std::wstring>> pendingSettings_;
    double settingsTokens_ = 0.0;
    double settingsTokensAt_ = -1.0;
    double settingsWarnedAt_ = -1e12;
    static constexpr double kSettingsBurst = 5.0;
    static constexpr double kSettingsRefillMs = 10000.0;
    // links.open: the last click on the widget or its popup (WidgetNowMs), and whether a link was
    // opened for it already (one per click, within kGestureMs).
    double gestureAt_ = -1e12;
    bool gestureUsed_ = true;
    static constexpr double kGestureMs = 1500.0;
    void Gesture();
    // shell.sendKeys's pressing of an allow-listed combination `n` (lower case), the permission
    // already checked (round 27 phase 27C: input.next presses "win+space" under "input"). `who`
    // names the caller in errors and the log.
    bool PressCombo(const std::wstring& n, const wchar_t* who, std::wstring& error);
    std::vector<std::string> PackageFiles() override;
    void RequestPopup(PopupRequest r);
    bool HostAllowed(const std::wstring& host) const;

    // --- composition layers (round 16 phase 16F, canvas.layer): WidgetCanvas::LayerSink ---
    // While Render() draws the slot, a layer's content is recorded into a Direct2D command list
    // on the renderer's resource context (a DirectComposition surface cannot be drawn while
    // another one is: the slot's own surface is open then); after the slot's draw,
    // RealizeLayers draws each list into a child visual of the slot, places it, clips it and
    // gives it its animations (DWM runs them; nothing here ticks). Layers draw() did not declare
    // again are destroyed. A parent visual that was recreated (device loss, ResetLayers) is
    // noticed by its pointer: the child is made again under the new one.
    ID2D1DeviceContext* BeginLayer(const CanvasLayerSpec& spec, float scale) override;
    void EndLayer() override;
    struct ChildLayer {
        Layer layer;
        IDCompositionVisual2* parentVisual = nullptr;  // the visual it was created under
        CanvasLayerSpec spec;
        std::string animatedKey;  // spec.key of the animations now attached ("" static)
        winrt::com_ptr<ID2D1CommandList> list;  // the content recorded by this draw, until realized
        winrt::com_ptr<IDCompositionRotateTransform> rotate;
        winrt::com_ptr<IDCompositionTranslateTransform> translate;
        bool used = false;
    };
    void RealizeLayers(Renderer& renderer, Layer& slot, float scale);
    void ApplyLayerTracks(Renderer& renderer, ChildLayer& ch, float scale);
    void DropLayers(Renderer* renderer);

    // A call's outcome: a failure moves the widget to Error / Suspended (logged, timers stopped,
    // the tile shown). True if it went fine. Round 25 phase 25A: also charges the call's time to
    // the CPU budget (ChargeCpu), and after the outermost call posts what waited for it
    // (KickDeferred). Deferred (kept for later) counts as fine, Busy (refused) as not.
    bool Check(const ScriptResult& r, const char* what);
    void Fail(State state, const std::wstring& message);

    // --- round 25 phase 25A: re-entry and the CPU budget ---
    // A call into the script is on the stack (the live engine's, or one Fail retired meanwhile).
    bool InCall() const { return (engine_ && engine_->Busy()) || (retired_ && retired_->Busy()); }
    bool HasDeferred() const;
    // Posts RunDeferred when something waits and no call is on the stack (not for a preview).
    void KickDeferred();
    // A script's share of the UI thread: the wall time of its calls (draw, measure, events,
    // timers, provider callbacks, http results...) summed in one-second buckets over a sliding
    // window. Past the budget the widget is suspended (Fail). False then.
    bool ChargeCpu(double ms);
    // More than kCpuBudgetMs of script time within the last kCpuWindowS seconds (half the UI thread
    // for ten seconds) suspends the widget. Chosen from what the bundled widgets do (read from
    // widgets\, not profiled): the analog clock's 16 ms sweep, the analog date's and the photo
    // frame's 16 ms transitions draw one small frame per timer (around a millisecond of script
    // each: under 10 % of the thread at 60 frames a second), the media marquee runs at 33 - 100 ms,
    // the clocks and system monitors wake once a second or less. The heaviest normal moment is the
    // photo frame decoding a large photo inside a call (its manifest allows 1000 ms) once per
    // picture: at the shortest "Time per picture" (1 s) the budget still holds a 400 ms decode every
    // second plus its transition; a longer window would let a runaway freeze the dock for longer,
    // a shorter one would trip on a few slow decodes in a row. What does trip it is the runaway the
    // per-call watchdog cannot see: 64 timers each running just under timeLimitMs.
    static constexpr double kCpuBudgetMs = 5000.0;
    static constexpr int kCpuWindowS = 10;
    double cpuMs_[kCpuWindowS]{};  // script ms per second (ring, by second % kCpuWindowS)
    int64_t cpuSecond_ = 0;        // the second of the newest bucket
    void ScheduleRefresh();
    // Round 26 phase 26A: the refresh tick only while the widget can be seen. Unseen: the dock (or
    // window) is off screen and no popup of the widget is open. PauseRefresh cancels timer 0 and
    // remembers when it was due (`missedNow`: the tick firing now is the one skipped);
    // ResumeRefresh posts a redraw kept meanwhile, schedules the refresh aligned again and runs
    // one tick at once when a boundary passed while hidden.
    bool Unseen() const;
    void PauseRefresh(bool missedNow = false);
    void ResumeRefresh();
    bool refreshPaused_ = false;  // timer 0 is cancelled until ResumeRefresh
    double pausedDue_ = 0.0;      // WidgetNowMs of the first tick skipped (or that would have run)
    bool redrawOnShow_ = false;   // RequestRedraw came while Unseen: WidgetChanged on the show
    // The upright box size in DIPs for the current dock (from the cached measure).
    void BoxDips(float& w, float& h) const;
    void DrawErrorTile(ID2D1DeviceContext* dc, float w, float h);
    static std::string EventJson(float x, float y);

    WidgetRuntime& runtime_;
    Client& client_;
    const bool preview_;  // round 6 phase 6E: a preview instance (dock.preview; never changes)
    // A preview's storage writes (key -> JSON, nullopt: removed): reads see them over the real
    // store, nothing is ever written to the widget's file.
    std::map<std::string, std::optional<std::string>> scratch_;
    size_t previewTimers_ = 0;  // timers a preview accepted (they never fire)
    std::wstring id_;
    std::wstring key_;
    std::wstring itemSettings_;
    WeatherConfig weather_;
    std::shared_ptr<const Widgets::Package> package_;
    std::unique_ptr<ScriptEngine> engine_;
    WidgetCanvas canvas_;
    bool inCanvas_ = false;
    ScriptDockInfo dock_;
    std::string settings_ = "{}";
    State state_ = State::Ok;
    std::wstring error_;
    bool changed_ = true;
    bool capturing_ = false;  // round 23 phase 23A: onPress claimed the held button (until Release)
    uint32_t refreshMs_ = 0;
    bool refreshSet_ = false;  // the script called timer.setRefresh (overrides the manifest)
    std::wstring refreshZone_;  // its timeZone option (round 5 phase D): aligned to that zone's time of day
    // A new one per load and per failure (http results and the editor of an older one are dropped).
    // Round 25 phase 25A: taken from a process-wide counter (WidgetInstance.cpp NextGeneration):
    // every instance used to count from 0, so a result posted for an instance that went could be
    // taken by a new instance allocated at the same address with the same count (request ids
    // start at 1 in every instance too).
    uint64_t generation_ = 0;
    // Round 25 phase 25A: what waits for the call on the stack to return (RunDeferred).
    struct AfterCall {
        enum class Kind { ShellOpen, Activate } kind = Kind::ShellOpen;
        std::wstring target, args;  // ShellOpen: the expanded target and its arguments
        std::wstring shown;         // ShellOpen: the target as the script gave it (messages)
        uint32_t id = 0;            // Activate: the notification
    };
    static constexpr size_t kMaxAfterCall = 16;  // per call; more are refused (a script opening 16 things at once is broken)
    std::vector<AfterCall> afterCall_;
    std::unique_ptr<ScriptEngine> retired_;  // Fail during a call: freed once that call returned
    bool reloadAfterCall_ = false;           // Reload asked for during a call
    bool redrawAfterCall_ = false;           // a draw / measure was refused during a call
    bool popupRedrawAfterCall_ = false;      // a drawPopup was refused during a call
    int nextRequest_ = 1;
    int requests_ = 0;         // http requests in flight (this generation)
    PopupRequest popupRequest_;
    // notify.banner (round 28 phase 28A): the one waiting for the host, and when the last was asked.
    Banner banner_;
    bool bannerPending_ = false;
    double lastBannerMs_ = -1e12;
    // popup.editText: the request waiting for the host's posted handler, and the open editor (a
    // self-deleting window; null when none).
    struct EditPending {
        int id = 0;
        uint64_t generation = 0;
        EditTextRequest request;
    };
    std::unique_ptr<EditPending> editPending_;
    TextEditorWindow* editor_ = nullptr;
    int nextEdit_ = 1;
    // Measure cache.
    bool measured_ = false;
    DockAxis measuredAxis_ = DockAxis::Horizontal;
    float measuredScale_ = 0.0f;
    float measuredIcon_ = 0.0f;
    float measuredBarCross_ = 0.0f;  // round 11 phase 11C: LayoutContext::barCross (a flush box)
    ElementSize size_{};  // px
    float boxW_ = 0.0f, boxH_ = 0.0f;  // standalone: the window's client size, DIPs
    uint64_t draws_ = 0;
    std::deque<LogLine> log_;
    uint64_t logTotal_ = 0;
    // Round 16 phase 16F: the slot's composition layers, in creation order (later ones in front).
    std::map<std::string, ChildLayer> layers_;
    std::vector<std::string> layerOrder_;
    Renderer* layerRenderer_ = nullptr;  // the renderer of the Render() in progress
    std::string openLayer_;              // the layer recording now
    winrt::com_ptr<ID2D1Image> savedTarget_;
};
