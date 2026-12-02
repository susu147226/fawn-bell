// ai_voice_ui.cpp - 语音输入's app side (ai_voice_ui.h): WASAPI capture on a
// timer, one recognition upload per finished sentence (in order), the 语音设置
// menu and the 语音识别连接 card with its hosted EDITs.
#include "ai_voice_ui.h"

#include "ai_assistant.h"
#include "ai_model_key.h"
#include "ai_settings.h"
#include "ai_voice_capture.h"
#include "ai_voice_service.h"
#include "app_internal.h"
#include "../common/json_value.h"
#include "../common/localization.h"
#include "../ui/ai_panel_view.h"
#include "../ui/ai_panel_voice.h"
#include "../ui/edit_host.h"
#include "../ui/fluent_menu.h"
#include "../ui/typography.h"
#include "../ui/ui_motion.h"
#include "../ui/ui_renderer.h"

#include <shellapi.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace luling::app::ai {
namespace {

using P = ui::AiPanelPart;
constexpr UINT_PTR kTimerVoice = 0x4157;

std::wstring Pick(const wchar_t* zh, const wchar_t* en) { return l10n::Pick(zh, en); }

std::wstring Trim(std::wstring text) {
    auto space = [](wchar_t ch) {
        return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n' || ch == 0x3000;
    };
    size_t a = 0, b = text.size();
    while (a < b && space(text[a])) ++a;
    while (b > a && space(text[b - 1])) --b;
    return text.substr(a, b - a);
}

const VoicePreset* PresetAt(int index) {
    size_t count = 0;
    const VoicePreset* presets = VoicePresets(count);
    return index >= 0 && index < static_cast<int>(count) ? &presets[index] : nullptr;
}

int PresetIndexOf(const std::string& id) {
    size_t count = 0;
    const VoicePreset* presets = VoicePresets(count);
    for (size_t i = 0; i < count; ++i)
        if (id == presets[i].id) return static_cast<int>(i);
    return 2;  // custom
}

std::wstring ServiceLabel(const VoicePrefs& prefs) {
    std::wstring name;
    switch (PresetIndexOf(prefs.service)) {
    case 0: name = L"硅基流动"; break;
    case 1: name = L"OpenAI"; break;
    default: name = Pick(L"自定义", L"Custom"); break;
    }
    const std::wstring model = prefs.model.empty() ? std::wstring() : ShortVoiceModel(prefs.model);
    return model.empty() ? name : name + L" · " + model;
}

}  // namespace

struct VoiceUi {
    VoicePrefs prefs;
    bool key_saved = false;
    // Listening.
    bool listening = false;
    std::shared_ptr<VoiceRecorder> rec;
    VoiceRecorder::Snapshot snap;
    uint64_t started_at = 0;
    uint64_t shake_at = 0;
    bool timer_on = false;
    // Sentences waiting for / in recognition, in the order spoken.
    struct Job {
        std::atomic<bool> done{false};
        VoiceAnswer answer;
    };
    std::deque<std::shared_ptr<Job>> jobs;
    std::wstring last_error;
    // 语音设置 menu.
    bool menu_open = false;
    std::vector<VoiceMic> mics;
    std::wstring default_mic;
    // 语音识别连接 card.
    bool card_open = false;
    int card_service = 0;
    HWND url_edit = nullptr;
    HWND key_edit = nullptr;
    bool url_shown = false;
    bool key_shown = false;
    bool url_focus_pending = false;
    bool key_focus_pending = false;
    HFONT font = nullptr;
    float font_scale = 0.0f;
    int line_px = 0;
    // The test recognition of the card (armed by 保存并测试).
    bool test_running = false;
    uint64_t test_done_at = 0;
    std::wstring test_text;
    bool test_ok = false;
};

namespace {

VoiceUi* Ui(AppState& s) {
    auto& slot = s.aiAssistant.voice;
    if (!slot) {
        slot = std::make_shared<VoiceUi>();
        bool malformed = false;
        const Settings settings = LoadSettings(&malformed);
        if (!malformed) slot->prefs = settings.assistant.voice;
        slot->key_saved = HasVoiceKey();
        slot->card_service = slot->prefs.service.empty() ? 0 : PresetIndexOf(slot->prefs.service);
    }
    return slot.get();
}

void Redraw(AppState& s) {
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

bool Connected(const VoiceUi& u) { return u.prefs.Configured() && u.key_saved; }

void SavePrefs(VoiceUi& u) {
    bool malformed = false;
    Settings settings = LoadSettings(&malformed);
    if (malformed) return;
    settings.assistant.voice = u.prefs;
    (void)SaveSettings(settings);
}

void Reload(VoiceUi& u) {
    if (u.rec) return;
    bool malformed = false;
    const Settings settings = LoadSettings(&malformed);
    if (!malformed) u.prefs = settings.assistant.voice;
    u.key_saved = HasVoiceKey();
}

// ---- card EDITs ----

void EnsureFont(AppState& s, VoiceUi& u) {
    if (u.font && std::abs(u.font_scale - s.scale) < 0.001f) return;
    if (u.font) DeleteObject(u.font);
    u.font = ui::typography::CreateEditFont(s.scale, 13.0f);
    u.font_scale = s.scale;
    u.line_px = 0;
    for (HWND e : {u.url_edit, u.key_edit}) {
        if (!e || !u.font) continue;
        SendMessageW(e, WM_SETFONT, reinterpret_cast<WPARAM>(u.font), TRUE);
        SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    }
    if (u.font && s.hwnd) {
        HDC hdc = GetDC(s.hwnd);
        HFONT old = static_cast<HFONT>(SelectObject(hdc, u.font));
        TEXTMETRICW tm{};
        GetTextMetricsW(hdc, &tm);
        SelectObject(hdc, old);
        ReleaseDC(s.hwnd, hdc);
        u.line_px = static_cast<int>(tm.tmHeight);
    }
}

LRESULT CALLBACK VoiceEditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id,
                               DWORD_PTR ref) {
    (void)id;
    auto* s = reinterpret_cast<AppState*>(ref);
    if (!s || !s->aiAssistant.voice) return DefWindowProcW(hwnd, msg, wp, lp);
    VoiceUi& u = *s->aiAssistant.voice;
    const bool is_key = hwnd == u.key_edit;
    const bool is_url = hwnd == u.url_edit;
    if (!is_key && !is_url) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            u.card_open = false;
            s->aiAssistant.focus_pending = true;
            Redraw(*s);
            return 0;
        }
        if (wp == VK_RETURN) {
            // Enter saves; the card's own button does the rest.
            u.card_open = false;
            Redraw(*s);
            return 0;
        }
        break;
    case WM_CHAR:
        if (wp == VK_RETURN || wp == VK_ESCAPE) return 0;
        break;
    default:
        break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

HWND MakeEdit(AppState& s, bool password) {
    const DWORD style = WS_CLIPSIBLINGS | WS_TABSTOP | ES_AUTOHSCROLL | (password ? ES_PASSWORD : 0);
    HWND e = ui::CreateRedirectedChildEdit(s.hwnd, L"", style);
    if (!e) return nullptr;
    SetWindowTheme(e, L"", L"");
    SendMessageW(e, EM_LIMITTEXT, 512, 0);
    SendMessageW(e, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(password ? L"粘贴 API key" : L"https://api.siliconflow.cn/v1"));
    SetWindowSubclass(e, VoiceEditProc, 0x4157, reinterpret_cast<DWORD_PTR>(&s));
    return e;
}

void EnsureEdits(AppState& s, VoiceUi& u) {
    if (!s.hwnd) return;
    if (!u.key_edit) u.key_edit = MakeEdit(s, true);
    if (!u.url_edit) u.url_edit = MakeEdit(s, false);
}

void HideEdit(HWND edit, bool& shown) {
    if (edit && shown) {
        ShowWindow(edit, SW_HIDE);
        shown = false;
    }
}

std::wstring EditText(HWND edit) {
    if (!edit) return {};
    const int len = GetWindowTextLengthW(edit);
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    const int copied = GetWindowTextW(edit, text.data(), len + 1);
    text.resize(static_cast<size_t>(copied < 0 ? 0 : copied));
    return text;
}

void SetEditText(HWND edit, const std::wstring& text) {
    if (edit) SetWindowTextW(edit, text.c_str());
}

void FocusEdit(AppState& s, HWND edit, bool& pending) {
    if (!edit) return;
    pending = false;
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, 0, -1);
    s.aiAssistant.focused = false;
}

void Place(AppState& s, VoiceUi& u, HWND edit, bool& shown, int field, bool& focus_pending) {
    D2D1_RECT_F r{};
    if (!edit || !s.renderer.AiPanel().VoiceFieldRect(field, r)) {
        HideEdit(edit, shown);
        return;
    }
    const int line = (std::max)(u.line_px, 1);
    const int x = static_cast<int>(std::lround(r.left));
    const int w = (std::max)(1, static_cast<int>(std::lround(r.right - r.left)));
    const int y = static_cast<int>(std::lround((r.top + r.bottom) * 0.5f - static_cast<float>(line) * 0.5f));
    RECT cur{};
    GetWindowRect(edit, &cur);
    MapWindowPoints(nullptr, s.hwnd, reinterpret_cast<POINT*>(&cur), 2);
    const bool placed =
        cur.left == x && cur.top == y && cur.right - cur.left == w && cur.bottom - cur.top == line;
    if (!placed || !shown || !IsWindowVisible(edit)) {
        SetWindowPos(edit, HWND_TOP, x, y, w, line, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        shown = true;
        ui::PresentChildEdit(s.compositor, s.compositor.TextFormat(),
                             ui::ColorFromRef(ui::EditTextColor(s.darkMode)),
                             ui::ColorFromRef(ui::EditBackColor(s.darkMode)), edit);
    }
    if (focus_pending && IsWindowVisible(edit)) FocusEdit(s, edit, focus_pending);
}

void OpenCard(AppState& s, VoiceUi& u) {
    u.menu_open = false;
    u.card_open = true;
    u.card_service = u.prefs.service.empty() ? 0 : PresetIndexOf(u.prefs.service);
    EnsureFont(s, u);
    EnsureEdits(s, u);
    SetEditText(u.url_edit, json::Wide(u.prefs.base_url));
    SetEditText(u.key_edit, L"");
    u.key_focus_pending = true;
    s.aiAssistant.focus_pending = false;
    Redraw(s);
}

void CloseCard(AppState& s, VoiceUi& u) {
    u.card_open = false;
    // Release the keyboard back to the composer.
    if (GetFocus() == u.url_edit || GetFocus() == u.key_edit) SetFocus(s.hwnd);
    s.aiAssistant.focus_pending = true;
    Redraw(s);
}

void SaveCard(AppState& s, VoiceUi& u) {
    const VoicePreset* preset = PresetAt(u.card_service);
    if (preset) {
        u.prefs.service = preset->id;
        u.prefs.base_url = preset->base_url ? json::Utf8(std::wstring(preset->base_url)) : std::string();
        u.prefs.model = preset->model;
    }
    const std::wstring typed_url = Trim(EditText(u.url_edit));
    if (!typed_url.empty()) u.prefs.base_url = json::Utf8(typed_url);
    const std::wstring typed_key = Trim(EditText(u.key_edit));
    if (!typed_key.empty()) u.key_saved = SaveVoiceKey(typed_key);
    u.test_running = false;
    u.test_text.clear();
    u.test_ok = false;
    SavePrefs(u);
    CloseCard(s, u);
}

void StartListening(AppState& s, VoiceUi& u) {
    VoiceRecorder::Options options;
    options.mic_id = json::Wide(u.prefs.mic);
    options.pause_ms = u.prefs.pause == 0 ? 0 : (u.prefs.pause == 2 ? 2000 : 1000);
    u.rec = VoiceRecorder::Start(options);
    if (!u.rec) {
        u.shake_at = ui::motion::NowMs();
        u.last_error = Pick(L"没有找到可用的麦克风", L"No microphone was found");
        Redraw(s);
        return;
    }
    u.listening = true;
    u.started_at = ui::motion::NowMs();
    u.last_error.clear();
    if (!u.timer_on && s.hwnd) {
        SetTimer(s.hwnd, kTimerVoice, 50, nullptr);
        u.timer_on = true;
    }
    Redraw(s);
}

void StopListening(AppState& s, VoiceUi& u) {
    if (u.rec) u.rec->Stop();
    u.listening = false;
    Redraw(s);
}

void AppendComposerText(AppState& s, const std::wstring& text) {
    AiAssistantState& a = s.aiAssistant;
    if (text.empty()) return;
    if (!a.edit) return;
    std::wstring current = EditText(a.edit);
    if (!current.empty() && current.back() != L' ' && current.back() != L'\n') current += L' ';
    current += text;
    SetWindowTextW(a.edit, current.c_str());
    a.text_len = static_cast<int>(current.size());
    a.focus_pending = true;
    Redraw(s);
}

void ArmTimer(AppState& s, VoiceUi& u) {
    if (!u.timer_on && s.hwnd && (u.listening || !u.jobs.empty())) {
        SetTimer(s.hwnd, kTimerVoice, 50, nullptr);
        u.timer_on = true;
    }
}

}  // namespace

// ---------------------------------------------------------------------------

bool AiVoiceActivate(AppState& s, const ui::AiPanelHit& hit) {
    VoiceUi* up = Ui(s);
    VoiceUi& u = *up;
    switch (hit.part) {
    case P::Mic: {
        if (u.listening) {
            StopListening(s, u);
            break;
        }
        Reload(u);
        if (!Connected(u)) {
            u.shake_at = ui::motion::NowMs();
            OpenCard(s, u);
            break;
        }
        if (ReadMicAccess() != MicAccess::Allowed) {
            u.shake_at = ui::motion::NowMs();
            ShellExecuteW(s.hwnd, L"open", L"ms-settings:privacy-microphone", nullptr, nullptr,
                          SW_SHOWNORMAL);
            break;
        }
        StartListening(s, u);
        break;
    }
    case P::MicMenu:
        u.menu_open = !u.menu_open;
        if (u.menu_open) {
            Reload(u);
            u.mics = ListVoiceMics(&u.default_mic);
        }
        Redraw(s);
        break;
    case P::VoiceMenu:
        break;  // the menu's own background swallows the click
    case P::VoiceManage:
        OpenCard(s, u);
        break;
    case P::VoiceMicPick:
        if (EnsureMenu(s)) {
            std::vector<ui::FluentMenuItem> items;
            int command = 1;
            std::vector<std::wstring> ids;
            const VoiceMic* current = nullptr;
            for (const VoiceMic& mic : u.mics) {
                ui::FluentMenuItem item;
                item.command = command;
                item.text = mic.name;
                item.radio = mic.id == json::Wide(u.prefs.mic);
                items.push_back(std::move(item));
                ids.push_back(mic.id);
                if (item.radio) current = &mic;
                ++command;
            }
            (void)current;
            ui::FluentMenuItem system_item;
            system_item.command = 0;
            system_item.text = Pick(L"系统默认", L"System default");
            system_item.radio = u.prefs.mic.empty();
            items.insert(items.begin(), std::move(system_item));
            POINT pt{};
            GetCursorPos(&pt);
            const int chosen = s.menu->TrackPopup(pt, std::move(items));
            if (chosen == 0) {
                u.prefs.mic.clear();
                SavePrefs(u);
            } else if (chosen >= 1 && chosen <= static_cast<int>(ids.size())) {
                u.prefs.mic = json::Utf8(ids[static_cast<size_t>(chosen - 1)]);
                SavePrefs(u);
            }
        }
        Redraw(s);
        break;
    case P::VoicePause:
        if (hit.index >= 0 && hit.index <= 2) {
            u.prefs.pause = hit.index;
            SavePrefs(u);
        }
        Redraw(s);
        break;
    case P::VoiceCard:
        break;
    case P::VoiceClose:
    case P::VoiceCancel:
        CloseCard(s, u);
        break;
    case P::VoiceService:
        if (hit.index >= 0 && hit.index <= 2) {
            u.card_service = hit.index;
            const VoicePreset* preset = PresetAt(hit.index);
            if (preset) {
                SetEditText(u.url_edit, preset->base_url ? std::wstring(preset->base_url) : std::wstring());
            }
            Redraw(s);
        }
        break;
    case P::VoiceUrlField:
        EnsureFont(s, u);
        EnsureEdits(s, u);
        u.url_focus_pending = true;
        Redraw(s);
        break;
    case P::VoiceKeyField:
        EnsureFont(s, u);
        EnsureEdits(s, u);
        u.key_focus_pending = true;
        Redraw(s);
        break;
    case P::VoiceModel:
        // The model follows the service's preset; a custom service keeps the
        // typed model (the settings page lists the service's models).
        Redraw(s);
        break;
    case P::VoiceSave:
        SaveCard(s, u);
        break;
    case P::VoiceRemove:
        (void)ClearVoiceKey();
        u.key_saved = false;
        u.prefs = VoicePrefs{};
        SavePrefs(u);
        u.test_running = false;
        u.test_text.clear();
        CloseCard(s, u);
        break;
    default:
        // A click anywhere else dismisses the menu or the card.
        if (u.menu_open) {
            u.menu_open = false;
            Redraw(s);
        }
        if (u.card_open) CloseCard(s, u);
        return false;
    }
    return true;
}

void AiVoiceRunDue(AppState& s) {
    AiAssistantState& a = s.aiAssistant;
    if (!a.voice) return;
    VoiceUi& u = *a.voice;
    bool redraw = false;
    if (u.rec) {
        const VoiceRecorder::Snapshot snap = u.rec->Read();
        u.snap = snap;
        std::vector<int16_t> sentence;
        while (u.rec->PopSentence(sentence)) {
            if (!sentence.empty()) {
                // One upload per sentence, on a worker thread.
                VoiceEndpoint endpoint;
                endpoint.base_url = json::Wide(u.prefs.base_url);
                endpoint.model = u.prefs.model;
                (void)LoadVoiceKey(endpoint.key);
                auto job = std::make_shared<VoiceUi::Job>();
                const std::string wav = EncodeVoiceWav(sentence);
                std::thread([job, endpoint = std::move(endpoint), wav]() mutable {
                    job->answer = TranscribeVoice(std::move(endpoint), wav);
                    job->done.store(true);
                }).detach();
                u.jobs.push_back(std::move(job));
            }
            sentence.clear();
        }
        if (snap.state == VoiceRecorder::State::Failed) {
            u.last_error = Pick(L"麦克风无法使用", L"The microphone could not be used");
            u.shake_at = ui::motion::NowMs();
            u.listening = false;
            u.rec.reset();
        } else if (snap.state == VoiceRecorder::State::Ended && u.jobs.empty()) {
            u.listening = false;
            u.rec.reset();
        }
        redraw = true;
    }
    // Deliver finished recognitions in the order spoken.
    while (!u.jobs.empty() && u.jobs.front()->done.load()) {
        const auto& answer = u.jobs.front()->answer;
        if (answer.Ok()) {
            const std::wstring text = Trim(json::Wide(answer.text));
            if (!text.empty()) AppendComposerText(s, text);
        } else {
            u.last_error = answer.error_message.empty()
                               ? Pick(L"识别失败，请检查语音连接", L"Recognition failed; check the voice connection")
                               : json::Wide(answer.error_message);
        }
        u.jobs.pop_front();
        redraw = true;
    }
    if (!u.listening && u.jobs.empty() && u.timer_on) {
        KillTimer(s.hwnd, kTimerVoice);
        u.timer_on = false;
    } else {
        ArmTimer(s, u);
    }
    if (redraw) Redraw(s);
}

void AiVoiceLayout(AppState& s) {
    if (!s.aiAssistant.voice) return;
    VoiceUi& u = *s.aiAssistant.voice;
    if (!u.card_open) {
        HideEdit(u.url_edit, u.url_shown);
        HideEdit(u.key_edit, u.key_shown);
        return;
    }
    EnsureFont(s, u);
    EnsureEdits(s, u);
    Place(s, u, u.url_edit, u.url_shown, 0, u.url_focus_pending);
    Place(s, u, u.key_edit, u.key_shown, 1, u.key_focus_pending);
}

void AiVoiceDestroy(AppState& s) {
    if (!s.aiAssistant.voice) return;
    VoiceUi& u = *s.aiAssistant.voice;
    if (u.rec) u.rec->Stop();
    u.rec.reset();
    u.listening = false;
    u.jobs.clear();
    if (u.timer_on && s.hwnd) KillTimer(s.hwnd, kTimerVoice);
    u.timer_on = false;
    HideEdit(u.url_edit, u.url_shown);
    HideEdit(u.key_edit, u.key_shown);
    if (u.font) DeleteObject(u.font);
    u.font = nullptr;
    u.menu_open = false;
    u.card_open = false;
}

bool AiVoiceMenuOpen(const AppState& s) {
    return s.aiAssistant.voice && s.aiAssistant.voice->menu_open;
}

bool AiVoiceCardOpen(const AppState& s) {
    return s.aiAssistant.voice && s.aiAssistant.voice->card_open;
}

void AiVoiceFill(AppState& s, ui::AiVoiceView& out) {
    VoiceUi* up = Ui(s);
    VoiceUi& u = *up;
    out.available = true;  // the mic is always there; clicking checks setup
    out.listening = u.listening;
    if (u.shake_at && ui::motion::NowMs() - u.shake_at > 1200) u.shake_at = 0;
    out.shake_at = u.shake_at;
    out.levels = u.snap.levels;
    if (u.listening) {
        const uint32_t el = u.snap.elapsed_ms;
        wchar_t buf[16];
        swprintf_s(buf, L"%u:%02u", el / 60000, (el / 1000) % 60);
        out.time = buf;
    }
    out.recognizing = !u.jobs.empty();
    if (out.recognizing) out.recognizing_text = Pick(L"识别中…", L"Transcribing…");
    out.service = Connected(u) ? ServiceLabel(u.prefs) : Pick(L"还没有语音连接", L"No voice connection");
    if (!u.last_error.empty())
        out.hint = u.last_error;
    else if (u.listening)
        out.hint = u.prefs.pause == 0 ? Pick(L"再点一次麦克风结束", L"Click the microphone again to finish")
                                      : Pick(L"说完停顿一下就会识别，或再点一次麦克风",
                                             L"Pause after speaking, or click the microphone again");
    else
        out.hint = Pick(L"只在点麦克风时录音", L"The microphone records only while listening");

    out.menu_open = u.menu_open;
    if (u.menu_open) {
        auto menu = std::make_shared<ui::AiVoiceMenuView>();
        menu->heading = Pick(L"语音识别", L"Speech recognition");
        menu->service = Connected(u) ? ServiceLabel(u.prefs)
                                     : Pick(L"还没有语音连接", L"No voice connection");
        menu->service_sub = Connected(u) ? Pick(L"已连接", L"Connected")
                                         : Pick(L"点「添加」配置识别服务", L"Add a recognition service");
        menu->connected = Connected(u);
        menu->manage = Connected(u) ? Pick(L"管理连接", L"Manage") : Pick(L"添加", L"Add");
        menu->mic_label = Pick(L"麦克风", L"Microphone");
        const std::wstring want = json::Wide(u.prefs.mic);
        const VoiceMic* current = nullptr;
        for (const VoiceMic& mic : u.mics)
            if (mic.id == want || (want.empty() && mic.id == u.default_mic)) current = &mic;
        if (current) {
            menu->mic_name = current->name;
        } else if (u.mics.empty()) {
            menu->mic_name = Pick(L"没有找到", L"None found");
            menu->mic_missing = true;
        } else {
            menu->mic_name = Pick(L"系统默认", L"System default");
        }
        menu->pause_heading = Pick(L"停顿多久算说完", L"Pause that ends a sentence");
        menu->pauses = {Pick(L"1 秒", L"1 second"), Pick(L"2 秒", L"2 seconds"), Pick(L"手动", L"Manual")};
        menu->pause = u.prefs.pause;
        menu->note = Pick(L"只在点麦克风时录音，音频在本机识别后即丢弃。",
                          L"Records only while listening; audio is discarded after recognition.");
        out.menu = std::move(menu);
    }
    if (u.card_open) {
        auto card = std::make_shared<ui::AiVoiceCardView>();
        card->title = Connected(u) ? Pick(L"语音识别连接", L"Speech recognition connection")
                                   : Pick(L"添加语音识别连接", L"Add a speech recognition connection");
        card->sub = Pick(L"语音在点麦克风时才上传；音频只发一次，不在本机保存。",
                         L"Audio is uploaded only while listening, once, and never kept.");
        card->service_label = Pick(L"服务", L"Service");
        card->services = {L"硅基流动", L"OpenAI", Pick(L"自定义", L"Custom")};
        card->service = std::clamp(u.card_service, 0, 2);
        card->url_label = Pick(L"地址", L"Address");
        card->url_placeholder = L"https://api.siliconflow.cn/v1";
        card->url_edit = true;
        card->key_label = L"API key";
        card->key_note = Pick(L"只存在本机", L"Stored on this PC only");
        card->key_placeholder = Pick(L"粘贴 API key", L"Paste the API key");
        card->key_edit = true;
        card->model_label = Pick(L"模型", L"Model");
        card->model = u.prefs.model.empty() ? std::wstring() : json::Wide(u.prefs.model);
        card->model_placeholder = L"FunAudioLLM/SenseVoiceSmall";
        card->model_ready = true;
        card->test = u.test_running ? ui::AiVoiceTest::Running
                                    : (u.test_ok ? ui::AiVoiceTest::Ok
                                                 : (u.test_text.empty() ? ui::AiVoiceTest::None
                                                                        : ui::AiVoiceTest::Bad));
        card->test_text = u.test_text;
        card->privacy = Pick(L"key 用 DPAPI 加密保存在本机，不上传到别处。",
                             L"The key is encrypted on this PC and never sent elsewhere.");
        card->remove = Connected(u) || u.key_saved ? Pick(L"移除连接", L"Remove connection") : std::wstring();
        card->cancel = Pick(L"取消", L"Cancel");
        card->save = Pick(L"保存", L"Save");
        card->can_save = !Trim(EditText(u.key_edit)).empty() || u.key_saved;
        out.card = std::move(card);
    }
}

}  // namespace luling::app::ai
