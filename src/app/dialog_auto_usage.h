#pragma once

#include <string>
#include <vector>

namespace luling::app {

struct DialogAppUsage {
    std::wstring exe;
    int attempts = 0;
    int fallbacks = 0;
    std::wstring last_token; // taken | system | fallback | blocked
    long long last_utc = 0;
    bool blocked = false;
};

struct DialogUsageSnapshot {
    std::vector<DialogAppUsage> apps;
    bool compat = true;
    bool recording = false;
};

// Aggregates the per-process bridge logs and applies automatic per-app
// fallbacks. The result is sorted by most recent use.
DialogUsageSnapshot LoadDialogUsage();

bool SetDialogAutoCompat(bool compat, std::wstring& error);
bool SetDialogAutoRecording(bool on, std::wstring& error);
bool RestoreDialogAutoApp(const std::wstring& exe, std::wstring& error);

// Writes a diagnostic report to the desktop (or the app data directory) and
// returns its path.
bool ExportDialogAutoReport(std::wstring& path, std::wstring& error);

} // namespace luling::app
