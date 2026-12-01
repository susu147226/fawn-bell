#include "picker_client_mode.h"

#include "../common/current_user_security.h"
#include "../ipc/picker_client.h"

#include <windows.h>
#include <bcrypt.h>

#include <string>
#include <thread>

namespace luling::app {
namespace {

ipc::picker::RequestId MakeRequestId() {
    ipc::picker::RequestId id{};
    if (BCryptGenRandom(nullptr, id.data(), static_cast<ULONG>(id.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        const auto tick = GetTickCount64();
        for (size_t i = 0; i < id.size(); ++i)
            id[i] = static_cast<uint8_t>(tick >> ((i % 8) * 8)) + static_cast<uint8_t>(i + 1);
    }
    for (auto& byte : id)
        if (!byte) byte = 1;
    return id;
}

std::wstring ExecutablePath() {
    std::wstring path(32768, L'\0');
    const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    path.resize(size);
    return path;
}

std::wstring Describe(const ipc::picker::Message& message) {
    const auto* body = std::get_if<ipc::picker::Response>(&message.body);
    if (!body) return L"no response";
    switch (body->status) {
        case ipc::picker::Status::Accepted: {
            std::wstring text = L"accepted";
            for (const auto& path : body->paths) {
                std::wstring wide;
                for (const char16_t c : path) wide.push_back(static_cast<wchar_t>(c));
                text += L" " + wide;
            }
            return text;
        }
        case ipc::picker::Status::Cancelled: return L"cancelled";
        case ipc::picker::Status::Unsupported: return L"unsupported error=" + std::to_wstring(body->error_code);
        case ipc::picker::Status::Failed: return L"failed error=" + std::to_wstring(body->error_code);
    }
    return L"unknown";
}

void WriteResult(const std::wstring& path, const std::wstring& text) {
    if (path.empty()) return;
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<size_t>(bytes > 1 ? bytes - 1 : 0), '\0');
    if (bytes > 1)
        WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, utf8.data(), bytes, nullptr, nullptr);
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") == 0 && file) {
        fwrite(utf8.data(), 1, utf8.size(), file);
        fclose(file);
    }
}

} // namespace

int RunPickerRemoteTest(int argc, wchar_t** argv) {
    bool cancel = false;
    std::wstring out;
    for (int i = 0; i < argc; ++i) {
        if (wcscmp(argv[i], L"cancel") == 0) cancel = true;
        if (wcscmp(argv[i], L"wait") == 0) cancel = false;
        if (wcscmp(argv[i], L"--out") == 0 && i + 1 < argc) out = argv[++i];
    }

    ipc::picker::Request body;
    body.operation = ipc::picker::Operation::OpenFiles;
    body.required_capabilities = ipc::picker::Open | ipc::picker::Filters;
    body.filters = {{u"All files (*.*)", u"*.*"}, {u"Text documents (*.txt; *.md)", u"*.txt;*.md"}};
    const ipc::picker::Message request{MakeRequestId(), body};

    FILE* trace = nullptr;
    if (_wfopen_s(&trace, L"C:\\Temp\\picker-trace.txt", L"ab") == 0 && trace) {
        fwprintf(trace, L"enter argc=%d out=%ls\n", argc, out.c_str());
        fclose(trace);
    }

    HANDLE cancel_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!cancel_event) return 1;
    std::thread timer;
    if (cancel) {
        timer = std::thread([cancel_event] {
            Sleep(800);
            SetEvent(cancel_event);
        });
    }
    const auto outcome = ipc::picker::RunPickerClientDetailed(
        ExecutablePath(), request, nullptr, cancel_event);
    if (timer.joinable()) timer.join();
    CloseHandle(cancel_event);

    const std::wstring text = Describe(outcome.response);
    WriteResult(out, text);
    if (out.empty()) {
        std::wstring line = text + L"\n";
        fwrite(line.c_str(), sizeof(wchar_t), line.size(), stdout);
    }
    if (out.empty()) {
        std::wstring line = text + L"\n";
        fwrite(line.c_str(), sizeof(wchar_t), line.size(), stdout);
    }
    return 0;
}

} // namespace luling::app
