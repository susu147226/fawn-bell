// explorer_takeover_test_main.cpp — live smoke test of the Explorer window
// takeover's observation path: a new explorer.exe /select window is veiled
// before its first frame, admitted after a stable selection, and handed to
// the app, which declines; stopping the takeover must restore the window.
// Spawns a real Explorer window and leaves it open on purpose (it is closed
// at the end). No user files are touched.
#include "../app/explorer_window_takeover.h"
#include "../app/explorer_window_veil.h"

#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

namespace {

int failures = 0;
int passed = 0;

void Check(bool ok, const char* label) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
    if (ok) ++passed;
    else ++failures;
}

constexpr UINT kTakeoverMessage = WM_APP + 100;
HWND g_explorer = nullptr;                       // the Explorer window we opened
bool g_veiled_seen = false;

bool HasClass(HWND hwnd, const wchar_t* name) {
    wchar_t text[64]{};
    return GetClassNameW(hwnd, text, ARRAYSIZE(text)) && wcscmp(text, name) == 0;
}

LRESULT CALLBACK HostProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == kTakeoverMessage) {
        auto* request = reinterpret_cast<luling::app::ExplorerTakeoverRequest*>(lparam);
        if (request && request->handoff) request->handoff->Cancel();
        delete request;
        return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

// Polls the top-level Explorer windows: remembers the one that holds our
// selection and whether it was seen layered at alpha 0.
void SampleExplorer() {
    EnumWindows([](HWND hwnd, LPARAM) -> BOOL {
        if (!HasClass(hwnd, L"CabinetWClass") || GetAncestor(hwnd, GA_ROOT) != hwnd) return TRUE;
        const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        if (!(ex & WS_EX_LAYERED)) return TRUE;
        BYTE alpha = 255;
        DWORD flags = 0, color = 0;
        if (!GetLayeredWindowAttributes(hwnd, &color, &alpha, &flags)) return TRUE;
        if (alpha == 0) {
            if (!g_explorer) g_explorer = hwnd;
            g_veiled_seen = true;
        }
        return TRUE;
    }, 0);
}

}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    wchar_t temp[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, temp)) return 1;
    const std::wstring dir = std::wstring(temp) + L"luling-takeover-test-" +
                             std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring file = dir + L"\\select-me.txt";
    HANDLE f = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = HostProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"LulingTakeoverTestHost";
    RegisterClassExW(&wc);
    HWND host = CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr,
                                wc.hInstance, nullptr);
    if (!host) return 1;

    {
        luling::app::ExplorerWindowTakeover takeover(host, kTakeoverMessage);
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        std::wstring exe;
        wchar_t windows[MAX_PATH]{};
        if (GetWindowsDirectoryW(windows, MAX_PATH)) exe = std::wstring(windows) + L"\\explorer.exe";
        std::wstring command = L"\"" + exe + L"\" /n,/select,\"" + file + L"\"";
        if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                            &si, &pi))
            return 1;
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        const ULONGLONG start = GetTickCount64();
        bool got_request = false;
        std::wstring request_folder;
        std::vector<std::wstring> request_names;
        while (GetTickCount64() - start < 5000) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == kTakeoverMessage) {
                    auto* request = reinterpret_cast<luling::app::ExplorerTakeoverRequest*>(msg.lParam);
                    if (request && !got_request) {
                        got_request = true;
                        request_folder = request->folder;
                        request_names = request->names;
                    }
                    if (request && request->handoff) request->handoff->Cancel();
                    delete request;
                    continue;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            SampleExplorer();
            if (got_request && g_veiled_seen) break;
            Sleep(25);
        }

        Check(g_veiled_seen, "takeover: the new Explorer window is veiled before its first frame");
        Check(got_request, "takeover: the window is admitted and handed to the app");
        Check(got_request && !request_folder.empty() && request_names.size() == 1 &&
                  _wcsicmp(request_names.front().c_str(), L"select-me.txt") == 0,
              "takeover: the handoff carries the folder and the selected file");
        takeover.Stop();
        Sleep(150);
        if (g_explorer && IsWindow(g_explorer)) {
            const LONG_PTR ex = GetWindowLongPtrW(g_explorer, GWL_EXSTYLE);
            Check(!(ex & WS_EX_LAYERED), "takeover: a declined source is visible again");
            PostMessageW(g_explorer, WM_CLOSE, 0, 0);
        } else {
            Check(false, "takeover: a declined source is visible again");
        }
    }

    DeleteFileW(file.c_str());
    RemoveDirectoryW(dir.c_str());
    std::printf("\n%d passed, %d failed\n", passed, failures);
    return failures == 0 ? 0 : 1;
}
