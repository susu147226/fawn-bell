// background_video.h — video / animated-picture wallpaper through the FFmpeg
// preview pack. The window owns one player per HWND: the app's UI timer syncs
// the path and client size, pumps decoded frames into the renderer, and stops
// the player when the window goes away. Without the pack there is no player
// and the still-image path stays in charge.
#pragma once
#include <windows.h>
#include <memory>
#include <string>

namespace luling::ui { struct FfmpegFrame; }

namespace luling::app {

// True for files the video player handles: video containers and APNG. Animated
// WebP stays on the material's libwebp decoder.
bool IsBackgroundVideoPath(const std::wstring& path);
void SyncBackgroundVideo(HWND window, const std::wstring& path, SIZE client);
std::shared_ptr<const ui::FfmpegFrame> TickBackgroundVideo(HWND window);
// Hidden/minimized windows release the decoder; the probed info is kept so
// showing the window starts it again without another probe.
void SetBackgroundVideoActive(HWND window, bool active);
void StopBackgroundVideo(HWND window);

} // namespace luling::app
