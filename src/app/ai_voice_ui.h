// ai_voice_ui.h - 语音输入's app side: the composer's microphone, the sentence
// queue that uploads to the speech service, the 语音设置 menu and the
// 语音识别连接 card. UI shapes are in ui/ai_panel_voice.h; capture and the
// service are ai_voice_capture.h / ai_voice_service.h.
#pragma once
#include <memory>

namespace luling {
struct AppState;
namespace ui {
struct AiPanelHit;
struct AiVoiceView;
}  // namespace ui
}  // namespace luling

namespace luling::app::ai {

struct VoiceUi;

// True when `hit` is one of the voice parts; the caller just redraws.
bool AiVoiceActivate(AppState& s, const ui::AiPanelHit& hit);
// Fills the panel's voice view (called from the panel model builder).
void AiVoiceFill(AppState& s, ui::AiVoiceView& out);
// The listening timer (kTimerVoice): snapshot, finished sentences, results.
void AiVoiceRunDue(AppState& s);
// Places the card's EDITs over VoiceFieldRect; call after the panel laid out.
void AiVoiceLayout(AppState& s);
// Stops capture, recognition polling and timers (panel closed / window gone).
void AiVoiceDestroy(AppState& s);
// The menu chevron or card is showing: the panel must keep repainting them.
bool AiVoiceMenuOpen(const AppState& s);
bool AiVoiceCardOpen(const AppState& s);

}  // namespace luling::app::ai
