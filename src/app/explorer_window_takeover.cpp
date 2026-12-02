// explorer_window_takeover.cpp — see explorer_window_takeover.h.
#include "explorer_window_takeover.h"

#include "explorer_window_veil.h"
#include "shell_window_plan.h"
#include "shell_window_registry.h"   // TraceShellWindows

// shlobj.h first: it brings in objbase (`interface`) under WIN32_LEAN_AND_MEAN.
#include <shlobj.h>
#include <exdisp.h>
#include <exdispid.h>
#include <shlwapi.h>
#include <wrl/client.h>

#include <atomic>
#include <algorithm>
#include <cwchar>
#include <map>
#include <mutex>
#include <set>
#include <type_traits>

namespace luling::app {

using Microsoft::WRL::ComPtr;

struct ExplorerWindowTakeover::Shared {
    HWND window = nullptr;
    UINT message = 0;
    std::atomic<bool> stopping{false};
    std::atomic<DWORD> thread_id{0};
    std::mutex handoffs_mutex;
    std::vector<std::weak_ptr<ExplorerHandoff>> handoffs;
};

namespace {

constexpr UINT kStopMessage = WM_APP + 1;   // thread messages
constexpr UINT kScanMessage = WM_APP + 2;
constexpr UINT kPollMessage = WM_APP + 3;
constexpr UINT kPollMs = 50;
constexpr UINT kDiscoveryMs = 1000;
// A new Explorer window stays invisible at most this long while undecided or
// pending handoff; past it the window shows and the takeover carries on.
constexpr ULONGLONG kVeilMaxMs = 2500;

struct PidlDeleter {
    void operator()(std::remove_pointer_t<PIDLIST_ABSOLUTE>* pidl) const noexcept { CoTaskMemFree(pidl); }
};
using UniquePidl = std::unique_ptr<std::remove_pointer_t<PIDLIST_ABSOLUTE>, PidlDeleter>;

bool IsExplorerProcess(DWORD pid) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t image[32768]{}, windows[32768]{};
    DWORD size = ARRAYSIZE(image);
    const bool ok = QueryFullProcessImageNameW(process, 0, image, &size) != FALSE;
    CloseHandle(process);
    const UINT length = GetWindowsDirectoryW(windows, ARRAYSIZE(windows));
    if (!ok || !length || length >= ARRAYSIZE(windows)) return false;
    std::wstring expected = std::wstring(windows) + L"\\explorer.exe";
    return _wcsicmp(image, expected.c_str()) == 0;
}

bool IsWindows11() {
    using VersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto version_fn = reinterpret_cast<VersionFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"));
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof(version);
    return version_fn && version_fn(&version) == 0 && version.dwBuildNumber >= 22000;
}

bool HasClass(HWND hwnd, const wchar_t* name) {
    wchar_t text[64]{};
    return GetClassNameW(hwnd, text, ARRAYSIZE(text)) && wcscmp(text, name) == 0;
}

// Tabs of a File Explorer window: one ShellTabWindowClass each (IShellWindows
// lists only active views on Windows 11).
int CountTabs(HWND root) {
    int tabs = 0;
    EnumChildWindows(root, [](HWND child, LPARAM param) -> BOOL {
        if (HasClass(child, L"ShellTabWindowClass")) ++*reinterpret_cast<int*>(param);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&tabs));
    return tabs;
}

bool IsThisPc(PCIDLIST_ABSOLUTE pidl) {
    PIDLIST_ABSOLUTE computer = nullptr;
    if (FAILED(SHGetKnownFolderIDList(FOLDERID_ComputerFolder, 0, nullptr, &computer))) return false;
    const bool same = ILIsEqual(pidl, computer) != FALSE;
    CoTaskMemFree(computer);
    return same;
}

// DShellWindowsEvents sink. The scan runs from the message loop rather than
// inside Explorer's callback.
class WindowEvents final : public IDispatch {
public:
    explicit WindowEvents(DWORD thread_id) : thread_id_(thread_id) {}

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDispatch || riid == DIID_DShellWindowsEvents) {
            *ppv = static_cast<IDispatch*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(++refs_); }
    IFACEMETHODIMP_(ULONG) Release() override {
        const long refs = --refs_;
        if (refs == 0) delete this;
        return static_cast<ULONG>(refs);
    }
    IFACEMETHODIMP GetTypeInfoCount(UINT* count) override {
        if (!count) return E_POINTER;
        *count = 0;
        return S_OK;
    }
    IFACEMETHODIMP GetTypeInfo(UINT, LCID, ITypeInfo** info) override {
        if (info) *info = nullptr;
        return E_NOTIMPL;
    }
    IFACEMETHODIMP GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) override { return DISP_E_UNKNOWNNAME; }
    IFACEMETHODIMP Invoke(DISPID id, REFIID, LCID, WORD, DISPPARAMS*, VARIANT*, EXCEPINFO*, UINT*) override {
        if (id == DISPID_WINDOWREGISTERED) PostThreadMessageW(thread_id_, kScanMessage,
            (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 1 : 0, 0);
        return S_OK;
    }

private:
    ~WindowEvents() = default;
    std::atomic<long> refs_{1};
    const DWORD thread_id_;
};

// Window properties vanish when an HWND is destroyed, including reuse within
// the same Explorer process/thread. Never overwrite another watcher's marker.
struct WindowIdentity {
    HWND window = nullptr;
    std::wstring property = L"Luling.ExplorerTakeover." + std::to_wstring(GetCurrentProcessId());
    bool Matches() const { return window && GetPropW(window, property.c_str()) == this; }
    ~WindowIdentity() { if (Matches()) RemovePropW(window, property.c_str()); }
};

struct Candidate {
    HWND hwnd = nullptr;
    ULONGLONG registered_at = 0;
    ULONGLONG view_ready_at = 0;
    ExplorerSelectionStability selection_stability;
    ComPtr<IWebBrowser2> browser;
    DWORD process_id = 0;
    DWORD thread_id = 0;
    FILETIME process_created{};
    std::shared_ptr<WindowIdentity> identity;
    ExplorerTakeoverRequest submitted;
};

bool SourceWindowGone(const Candidate& candidate) {
    return !IsWindow(candidate.hwnd);
}

class Watcher {
public:
    explicit Watcher(ExplorerWindowTakeover::Shared& shared) : shared_(shared) {}
    ~Watcher() {
        if (window_events_) UnhookWinEvent(window_events_);
        event_watcher_ = nullptr;
        const auto veiled = std::move(veiled_);
        for (const auto& entry : veiled) UnveilExplorerWindow(entry.first);
        for (auto& candidate : candidates_) {
            if (const auto handoff = candidate.submitted.handoff) {
                handoff->ConfirmClose(SourceWindowGone(candidate));
                handoff->FailClose();
                handoff->Cancel();
            }
        }
        if (point_ && advise_cookie_) point_->Unadvise(advise_cookie_);
        if (timer_) KillTimer(nullptr, timer_);
        if (discovery_timer_) KillTimer(nullptr, discovery_timer_);
    }
    Watcher(const Watcher&) = delete;
    Watcher& operator=(const Watcher&) = delete;

    bool Start() {
        HRESULT hr = CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&windows_));
        TraceShellWindows(L"takeover: CoCreateInstance(ShellWindows) hr=0x%08x", static_cast<unsigned>(hr));
        if (FAILED(hr)) return false;
        // A previous Luling may have exited while a window was veiled.
        UnveilAbandonedExplorerWindows();
        // A visible Explorer may not have registered its Shell view yet. It is
        // still user-owned at startup and must not be admitted by a later scan.
        EnumWindows([](HWND hwnd, LPARAM param) -> BOOL {
            if (HasClass(hwnd, L"CabinetWClass")) reinterpret_cast<Watcher*>(param)->known_.insert(hwnd);
            return TRUE;
        }, reinterpret_cast<LPARAM>(this));
        if (!ForEachExplorerWindow([&](HWND hwnd, IWebBrowser2*) { known_.insert(hwnd); })) return false;
        // Capture the exception before Shell COM finishes registering the view.
        // The marker belongs to this HWND lifetime, so releasing Shift cannot
        // turn a deliberately retained Explorer window into a later candidate.
        event_watcher_ = this;
        window_events_ = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, nullptr,
            OnWindowEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        ComPtr<IConnectionPointContainer> container;
        hr = windows_.As(&container);
        if (SUCCEEDED(hr)) hr = container->FindConnectionPoint(DIID_DShellWindowsEvents, &point_);
        if (SUCCEEDED(hr)) {
            sink_.Attach(new WindowEvents(GetCurrentThreadId()));
            hr = point_->Advise(sink_.Get(), &advise_cookie_);
        }
        TraceShellWindows(L"takeover: watching, %zu windows already open, advise hr=0x%08x",
                          known_.size(), static_cast<unsigned>(hr));
        // Registration callbacks can be missed during subscription or transient
        // Shell enumeration failure. Keep a slow discovery timer independent of
        // the short-lived handoff polling timer.
        discovery_timer_ = SetTimer(nullptr, 0, kDiscoveryMs, nullptr);
        if (FAILED(hr) && !discovery_timer_) return false;
        Scan();
        return true;
    }

    void Timer(UINT_PTR id) {
        if (id == discovery_timer_) Scan();
        else if (id == timer_) Poll();
    }

    void Scan(bool keep_new_windows = false) {
        const size_t previous_candidates = candidates_.size();
        for (auto it = known_.begin(); it != known_.end();) it = IsWindow(*it) ? std::next(it) : known_.erase(it);
        std::erase_if(shift_windows_, [](const auto& entry) { return !entry.second->Matches(); });
        ForEachExplorerWindow([&](HWND hwnd, IWebBrowser2* browser) {
            if (!hwnd || !known_.insert(hwnd).second) return;
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (pid == GetCurrentProcessId() || !IsExplorerProcess(pid)) return;
            // Shift held: File Explorer is wanted this time.
            const auto retained = shift_windows_.find(hwnd);
            if (keep_new_windows || (GetAsyncKeyState(VK_SHIFT) & 0x8000) ||
                (retained != shift_windows_.end() && retained->second->Matches())) {
                TraceShellWindows(L"takeover: hwnd=%p left alone (Shift)", hwnd);
                return;
            }
            Candidate candidate;
            candidate.hwnd = hwnd;
            candidate.registered_at = GetTickCount64();
            candidate.browser = browser;
            candidate.process_id = pid;
            candidate.thread_id = GetWindowThreadProcessId(hwnd, nullptr);
            HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            FILETIME exited{}, kernel{}, user{};
            const bool identified = process && GetProcessTimes(process, &candidate.process_created,
                                                               &exited, &kernel, &user);
            if (process) CloseHandle(process);
            if (!identified || !candidate.thread_id) return;
            candidate.identity = std::make_shared<WindowIdentity>();
            candidate.identity->window = hwnd;
            if (GetPropW(hwnd, candidate.identity->property.c_str()) ||
                !SetPropW(hwnd, candidate.identity->property.c_str(), candidate.identity.get()))
                return;
            candidates_.push_back(std::move(candidate));
            TraceShellWindows(L"takeover: new Explorer window hwnd=%p", hwnd);
        });
        ReconcileVeils();
        UpdateTimer();
        // Start the stability observation now, rather than after the first
        // timer period. COM stays outside registration/WinEvent callbacks.
        if (candidates_.size() > previous_candidates)
            PostThreadMessageW(GetCurrentThreadId(), kPollMessage, 0, 0);
    }

    void Poll() {
        for (auto it = candidates_.begin(); it != candidates_.end();) {
            if (const auto handoff = it->submitted.handoff;
                handoff && handoff->state == HandoffState::Closing) {
                // Observe destruction before timeout/stop: a successful HRESULT
                // is only acceptance and Explorer can ignore a close request.
                if (handoff->ConfirmClose(SourceWindowGone(*it))) {
                    it = candidates_.erase(it);
                } else if (GetTickCount64() >= handoff->deadline_tick) {
                    handoff->FailClose(HandoffState::Expired);
                    it = candidates_.erase(it);
                } else {
                    ++it;
                }
                continue;
            }
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000) {
                if (it->submitted.handoff) it->submitted.handoff->Cancel();
                it = candidates_.erase(it);
                continue;
            }
            if (it->submitted.handoff) {
                const auto handoff = it->submitted.handoff;
                if (shared_.stopping) handoff->Cancel();
                else if (GetTickCount64() >= handoff->deadline_tick) handoff->Cancel(HandoffState::Expired);
                const auto state = handoff->state.load();
                if (state == HandoffState::Pending) {
                    if (!IsWindow(it->hwnd)) handoff->Cancel();
                    ++it;
                    continue;
                }
                if (state != HandoffState::Ready) {
                    it = candidates_.erase(it);
                    continue;
                }
                // Admission and the final close recheck keep requiring the
                // complete folder, selection and single-tab evidence.
                if (!IsWindow(it->hwnd)) {
                    handoff->Cancel();
                    it = candidates_.erase(it);
                    continue;
                }
                if (FinishClose(*it) == SourceCloseStep::Wait) {
                    ++it;
                    continue;
                }
                if (handoff->state == HandoffState::Closing) ++it;
                else it = candidates_.erase(it);
                continue;
            }
            ExplorerWindowProbe probe;
            ExplorerTakeoverRequest request;
            Read(*it, probe, request);
            const ULONGLONG now = GetTickCount64();
            probe.age_ms = static_cast<unsigned>(now - it->registered_at);
            probe.selection_read = request.selection_read;
            probe.stable_age_ms = it->selection_stability.Observe(probe.age_ms,
                probe.view_ready && probe.supported && request.selection_read, request.folder, request.names);
            if (probe.view_ready && !it->view_ready_at) it->view_ready_at = now;
            probe.view_age_ms = it->view_ready_at ? static_cast<unsigned>(now - it->view_ready_at) : 0;
            const ExplorerTakeoverStep step = DecideExplorerTakeover(probe);
            if (step == ExplorerTakeoverStep::Wait) {
                ++it;
                continue;
            }
            TraceShellWindows(L"takeover: hwnd=%p %s after %u ms folder=[%s] selected=%zu", it->hwnd,
                              step == ExplorerTakeoverStep::Take ? L"taken" : L"left", probe.age_ms,
                              request.folder.c_str(), request.names.size());
            if (step == ExplorerTakeoverStep::Take && Take(*it, std::move(request))) {
                ++it;
                continue;
            }
            it = candidates_.erase(it);
        }
        ReconcileVeils();
        UpdateTimer();
    }

private:
    static void CALLBACK OnWindowEvent(HWINEVENTHOOK, DWORD event, HWND hwnd,
                                       LONG object, LONG child, DWORD, DWORD) {
        auto* watcher = event_watcher_;
        if (!watcher || !hwnd || object != OBJID_WINDOW || child != CHILDID_SELF) return;
        if (event == EVENT_OBJECT_DESTROY) {
            watcher->shift_windows_.erase(hwnd);
            watcher->known_.erase(hwnd);
            watcher->veiled_.erase(hwnd);
            // The callback can run during a COM call. Defer confirmation to
            // the message loop; Poll still verifies the original lifetime.
            if (std::any_of(watcher->candidates_.begin(), watcher->candidates_.end(),
                    [hwnd](const Candidate& candidate) { return candidate.hwnd == hwnd; }))
                PostThreadMessageW(GetCurrentThreadId(), kPollMessage, 0, 0);
            return;
        }
        // Hide a new window before its first frame; the takeover decides next.
        if ((event == EVENT_OBJECT_CREATE || event == EVENT_OBJECT_SHOW) &&
            !(GetAsyncKeyState(VK_SHIFT) & 0x8000))
            watcher->VeilNewWindow(hwnd);
        if ((event != EVENT_OBJECT_SHOW && !(GetAsyncKeyState(VK_SHIFT) & 0x8000)) ||
            !HasClass(hwnd, L"CabinetWClass") || GetAncestor(hwnd, GA_ROOT) != hwnd) return;
        if (!(GetAsyncKeyState(VK_SHIFT) & 0x8000)) return;
        auto identity = std::make_shared<WindowIdentity>();
        identity->window = hwnd;
        // Do not replace the candidate marker if registration already arrived.
        if (GetPropW(hwnd, identity->property.c_str())) return;
        if (SetPropW(hwnd, identity->property.c_str(), identity.get()))
            watcher->shift_windows_[hwnd] = std::move(identity);
        else
            watcher->known_.insert(hwnd); // retaining Explorer is the safe failure mode
    }

    // Out-of-context events arrive asynchronously, but Explorer creates the
    // frame well before it first shows it; the style change is synchronous.
    void VeilNewWindow(HWND hwnd) {
        if (shared_.stopping || veiled_.contains(hwnd) || known_.contains(hwnd) ||
            !HasClass(hwnd, L"CabinetWClass") || GetAncestor(hwnd, GA_ROOT) != hwnd) return;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (!pid || pid == GetCurrentProcessId() || !IsExplorerProcess(pid)) return;
        // Claim the entry before the cross-thread call can dispatch more events.
        veiled_[hwnd] = GetTickCount64();
        // Whether the first frame was already on screen when the event arrived.
        const bool was_visible = IsWindowVisible(hwnd) != FALSE;
        const bool veiled = VeilExplorerWindow(hwnd);
        TraceShellWindows(L"takeover: veil hwnd=%p pid=%lu ok=%d visible=%d", hwnd, pid,
                          veiled ? 1 : 0, was_visible ? 1 : 0);
        if (!veiled) veiled_.erase(hwnd);
        UpdateTimer();
    }

    // Keeps a window veiled only while it may still become Luling's: not yet
    // registered, under decision, or in an active handoff.
    void ReconcileVeils() {
        const ULONGLONG now = GetTickCount64();
        for (auto it = veiled_.begin(); it != veiled_.end();) {
            const HWND hwnd = it->first;
            if (!IsWindow(hwnd)) {
                it = veiled_.erase(it);
                continue;
            }
            const auto candidate = std::find_if(candidates_.begin(), candidates_.end(),
                [hwnd](const Candidate& value) { return value.hwnd == hwnd; });
            HandoffState state = HandoffState::Pending;
            const bool handoff = candidate != candidates_.end() && candidate->submitted.handoff;
            if (handoff) state = candidate->submitted.handoff->state.load();
            const bool release =
                (handoff && state == HandoffState::Closing) ? false
                : (handoff && state != HandoffState::Pending && state != HandoffState::Ready) ? true
                : (candidate == candidates_.end() && known_.contains(hwnd)) ? true
                : (now - it->second >= kVeilMaxMs);
            if (!release) {
                ++it;
                continue;
            }
            UnveilExplorerWindow(hwnd);
            it = veiled_.erase(it);
        }
    }

    template <class Fn>
    bool ForEachExplorerWindow(Fn&& fn) {
        long count = 0;
        if (!windows_) return false;
        if (FAILED(windows_->get_Count(&count)) || count < 0) return false;
        bool complete = true;
        for (long i = 0; i < count; ++i) {
            VARIANT index;
            VariantInit(&index);
            index.vt = VT_I4;
            index.lVal = i;
            ComPtr<IDispatch> item;
            const HRESULT item_hr = windows_->Item(index, &item);
            const auto item_result = ClassifyShellWindowItem(item_hr, item.Get() != nullptr);
            if (item_result == ShellWindowItemResult::Absent) continue;
            if (item_result == ShellWindowItemResult::Invalid) {
                complete = false;
                continue;
            }
            // Luling's own panes (shell_window_registry) are IWebBrowserApp only.
            ComPtr<IWebBrowser2> browser;
            if (FAILED(item.As(&browser))) continue;
            SHANDLE_PTR handle = 0;
            if (FAILED(browser->get_HWND(&handle)) || !handle) {
                complete = false;
                continue;
            }
            fn(reinterpret_cast<HWND>(handle), browser.Get());
        }
        return complete;
    }

    static void Read(const Candidate& candidate, ExplorerWindowProbe& probe, ExplorerTakeoverRequest& request) {
        ComPtr<IServiceProvider> provider;
        ComPtr<IShellBrowser> shell_browser;
        ComPtr<IShellView> view;
        ComPtr<IFolderView2> folder_view;
        ComPtr<IPersistFolder2> folder;
        if (FAILED(candidate.browser.As(&provider)) ||
            FAILED(provider->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&shell_browser))) ||
            FAILED(shell_browser->QueryActiveShellView(&view)) || !view || FAILED(view.As(&folder_view)) ||
            FAILED(folder_view->GetFolder(IID_PPV_ARGS(&folder))))
            return;
        PIDLIST_ABSOLUTE raw = nullptr;
        if (FAILED(folder->GetCurFolder(&raw)) || !raw) return;
        UniquePidl pidl(raw);
        probe.view_ready = true;
        PWSTR path = nullptr;
        if (SUCCEEDED(SHGetNameFromIDList(pidl.get(), SIGDN_FILESYSPATH, &path)) && path) {
            // A real directory: not a .zip or other file shown as a folder.
            const DWORD attributes = GetFileAttributesW(path);
            probe.supported = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
            request.folder = path;
            CoTaskMemFree(path);
        } else if (IsThisPc(pidl.get())) {
            probe.supported = true;
        }
        if (!probe.supported) return;
        // GetSelection fails when nothing is selected, which is a valid (empty)
        // selection: a plain "explorer.exe <folder>" window has none.
        int selected = 0;
        if (FAILED(folder_view->ItemCount(SVGIO_SELECTION, &selected))) return;
        if (selected == 0) {
            request.selection_read = true;
            return;
        }
        ComPtr<IShellItemArray> items;
        DWORD count = 0;
        if (folder_view->GetSelection(FALSE, &items) != S_OK || !items || FAILED(items->GetCount(&count))) return;
        for (DWORD i = 0; i < count; ++i) {
            ComPtr<IShellItem> item;
            PWSTR name = nullptr;
            if (FAILED(items->GetItemAt(i, &item)) ||
                FAILED(item->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &name)) || !name)
                return;
            request.names.emplace_back(name);
            CoTaskMemFree(name);
        }
        request.selection_read = true;
        probe.selected = request.names.size();
    }

    SourceCloseProbe CloseProbe(const Candidate& candidate, ExplorerTakeoverRequest& current) {
        SourceCloseProbe probe;
        DWORD pid = 0;
        const DWORD tid = GetWindowThreadProcessId(candidate.hwnd, &pid);
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        FILETIME created{}, exited{}, kernel{}, user{};
        const bool same_process = process && GetProcessTimes(process, &created, &exited, &kernel, &user) &&
            CompareFileTime(&created, &candidate.process_created) == 0;
        if (process) CloseHandle(process);
        SHANDLE_PTR handle = 0;
        const bool same_window = candidate.identity && candidate.identity->Matches() &&
                                 same_process && tid == candidate.thread_id &&
                                 pid == candidate.process_id && IsExplorerProcess(pid) &&
                                 SUCCEEDED(candidate.browser->get_HWND(&handle)) &&
                                 reinterpret_cast<HWND>(handle) == candidate.hwnd;
        if (!same_window) return probe;
        const HWND root = GetAncestor(candidate.hwnd, GA_ROOT);
        size_t views = 0;
        const bool complete = ForEachExplorerWindow([&](HWND hwnd, IWebBrowser2*) {
            if (GetAncestor(hwnd, GA_ROOT) == root) ++views;
        });
        // IShellWindows lists only active views on Windows 11; the tab
        // windows show whether anything else would close with this one.
        const int tabs = CountTabs(root);
        probe.single_tab = complete && root && views == 1 && (tabs == 1 || (tabs == 0 && !IsWindows11()));
        ExplorerWindowProbe view;
        Read(candidate, view, current);
        probe.identity_kept = view.view_ready && view.supported && current.selection_read &&
                              current.folder == candidate.submitted.folder;
        auto previous = candidate.submitted.names;
        auto now_selected = current.names;
        std::sort(previous.begin(), previous.end());
        std::sort(now_selected.begin(), now_selected.end());
        probe.selection_changed = previous != now_selected;
        probe.sent_selection = !candidate.submitted.names.empty();
        probe.view_age_ms = candidate.view_ready_at
            ? static_cast<unsigned>(GetTickCount64() - candidate.view_ready_at) : 0;
        return probe;
    }

    SourceCloseStep FinishClose(Candidate& candidate) {
        // Re-read immediately before claiming close: preparation may have
        // completed long after admission, and COM calls can pump messages.
        ExplorerTakeoverRequest current;
        const SourceCloseStep step = DecideSourceClose(CloseProbe(candidate, current));
        if (step == SourceCloseStep::Wait) return step;
        if (step != SourceCloseStep::Close) {
            candidate.submitted.handoff->Cancel();
            return step;
        }
        {
            std::lock_guard lock(shared_.handoffs_mutex);
            // Stop and ClaimClose share this linearization point. No COM while
            // holding it: Stop must not wait indefinitely on an Explorer call.
            DWORD pid = 0;
            const DWORD tid = GetWindowThreadProcessId(candidate.hwnd, &pid);
            const int tabs = CountTabs(GetAncestor(candidate.hwnd, GA_ROOT));
            if (shared_.stopping || !candidate.identity->Matches() ||
                pid != candidate.process_id || tid != candidate.thread_id ||
                (tabs != 1 && (tabs != 0 || IsWindows11())) ||
                !candidate.submitted.handoff->ClaimClose(GetTickCount64())) {
                candidate.submitted.handoff->Cancel();
                return SourceCloseStep::Abort;
            }
        }
        const HRESULT hr = candidate.browser->Quit();
        // Quit accepting the command is not proof the window closed; Poll's
        // Closing branch waits for the window to be gone or the deadline.
        if (candidate.submitted.handoff->ConfirmClose(SourceWindowGone(candidate))) {
            // Closed; the candidate stays until the next Poll drops it.
        } else if (FAILED(hr)) {
            candidate.submitted.handoff->FailClose();
        }
        TraceShellWindows(L"takeover: hwnd=%p Quit hr=0x%08x", candidate.hwnd, static_cast<unsigned>(hr));
        return SourceCloseStep::Close;
    }

    bool Take(Candidate& candidate, ExplorerTakeoverRequest request) {
        if (!request.selection_read || shared_.stopping) return false;
        request.handoff = std::make_shared<ExplorerHandoff>(GetTickCount64() + 10000);
        candidate.submitted = request;
        {
            std::lock_guard lock(shared_.handoffs_mutex);
            if (shared_.stopping) {
                request.handoff->Cancel();
                return false;
            }
            std::erase_if(shared_.handoffs, [](const auto& value) { return value.expired(); });
            shared_.handoffs.push_back(request.handoff);
        }
        auto posted = std::make_unique<ExplorerTakeoverRequest>(std::move(request));
        if (!PostMessageW(shared_.window, shared_.message, 0, reinterpret_cast<LPARAM>(posted.get()))) {
            candidate.submitted.handoff->Cancel();
            return false;
        }
        posted.release();
        return true;
    }

    void UpdateTimer() {
        const bool busy = !candidates_.empty() || !veiled_.empty();
        if (busy && !timer_) timer_ = SetTimer(nullptr, 0, kPollMs, nullptr);
        else if (!busy && timer_) {
            KillTimer(nullptr, timer_);
            timer_ = 0;
        }
    }

    ExplorerWindowTakeover::Shared& shared_;
    ComPtr<IShellWindows> windows_;
    ComPtr<IConnectionPoint> point_;
    ComPtr<WindowEvents> sink_;
    DWORD advise_cookie_ = 0;
    inline static thread_local Watcher* event_watcher_ = nullptr;
    HWINEVENTHOOK window_events_ = nullptr;
    std::map<HWND, std::shared_ptr<WindowIdentity>> shift_windows_;
    std::set<HWND> known_;
    std::map<HWND, ULONGLONG> veiled_;   // veiled window -> veil tick
    std::vector<Candidate> candidates_;
    UINT_PTR timer_ = 0;
    UINT_PTR discovery_timer_ = 0;
};

DWORD WINAPI TakeoverThread(void* param) {
    std::shared_ptr<ExplorerWindowTakeover::Shared> shared =
        std::move(*static_cast<std::shared_ptr<ExplorerWindowTakeover::Shared>*>(param));
    delete static_cast<std::shared_ptr<ExplorerWindowTakeover::Shared>*>(param);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;
    {
        MSG msg{};
        PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);   // queue before Stop can post
        shared->thread_id = GetCurrentThreadId();
        Watcher watcher(*shared);
        // Without the shell (Explorer not running) there is nothing to take.
        if (!shared->stopping) watcher.Start();
        while (!shared->stopping && GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (!msg.hwnd && msg.message == kScanMessage) {
                watcher.Scan(msg.wParam != 0);
                continue;
            }
            if (!msg.hwnd && msg.message == kPollMessage) {
                watcher.Poll();
                continue;
            }
            if (!msg.hwnd && msg.message == WM_TIMER) {
                watcher.Timer(msg.wParam);
                continue;
            }
            if (!msg.hwnd && msg.message == kStopMessage) continue;
            // COM delivers Explorer's events through this loop.
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    CoUninitialize();
    return 0;
}

} // namespace

ExplorerWindowTakeover::ExplorerWindowTakeover(HWND window, UINT message)
    : shared_(std::make_shared<Shared>()) {
    shared_->window = window;
    shared_->message = message;
    auto* param = new std::shared_ptr<Shared>(shared_);
    thread_ = CreateThread(nullptr, 0, &TakeoverThread, param, 0, nullptr);
    if (!thread_) delete param;
}

ExplorerWindowTakeover::~ExplorerWindowTakeover() { Stop(); }

void ExplorerWindowTakeover::Stop(DWORD timeout_ms) {
    if (!thread_) return;
    {
        std::lock_guard lock(shared_->handoffs_mutex);
        shared_->stopping = true;
        for (auto& weak : shared_->handoffs) if (auto handoff = weak.lock()) handoff->Cancel();
    }
    // Before the thread has a queue the post fails; it checks `stopping`
    // right after creating one.
    if (const DWORD thread_id = shared_->thread_id) PostThreadMessageW(thread_id, kStopMessage, 0, 0);
    WaitForSingleObject(thread_, timeout_ms);
    CloseHandle(thread_);
    thread_ = nullptr;
}

} // namespace luling::app
