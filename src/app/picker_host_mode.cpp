#include "picker_host_mode.h"

#include "../ipc/picker_session.h"
#include "../ui/FluentTokens.h"
#include "../ui/folder_picker_dialog.h"
#include "picker_bridge_model.h"

#include <windows.h>

#include <string>

namespace luling::app {

int RunPickerHostMode(int argc, wchar_t** argv) {
    if (argc < 2) return 2;
    const std::wstring pipe = argv[0];
    wchar_t* end = nullptr;
    const auto parent_pid = wcstoul(argv[1], &end, 10);
    if (!parent_pid || !end || *end) return 2;
    HWND owner = nullptr;
    if (argc >= 3) {
        const auto value = wcstoull(argv[2], &end, 10);
        if (!value || !end || *end) return 2;
        owner = reinterpret_cast<HWND>(static_cast<uintptr_t>(value));
    }

    ipc::picker::PipeHandle parent(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, parent_pid));
    if (!parent) return 3;
    ipc::picker::Channel channel;
    if (!ipc::picker::Connect(pipe, parent.Get(), channel, {nullptr, 10000})) return 3;
    ipc::picker::Message request;
    if (!ipc::picker::ReceivePickerSessionRequest(channel, request)) return 3;
    const auto* body = std::get_if<ipc::picker::Request>(&request.body);
    if (!body) return 4;

    // The caller's owner window is only a placement hint, and only when it
    // really belongs to the authenticated parent process.
    HWND placement = nullptr;
    if (owner) {
        DWORD owner_pid = 0;
        GetWindowThreadProcessId(owner, &owner_pid);
        if (owner_pid == parent_pid) placement = owner;
    }

    ipc::picker::Response response;
    response.operation = body->operation;
    ui::FolderPickerSpec spec;
    std::wstring reason;
    if (!PickerRequestToSpec(*body, spec, reason)) {
        response.status = ipc::picker::Status::Unsupported;
        response.error_source = ipc::picker::ErrorSource::Protocol;
        response.error_code = ERROR_NOT_SUPPORTED;
    } else {
        spec.placement_owner = placement;
        spec.own_owner = false;
        // Tell the caller the window is about to appear. The caller uses this
        // as the point after which waiting on the user is expected; a host
        // that never gets this far is abandoned and the native dialog opens.
        ipc::picker::SessionEvent ready;
        ready.kind = ipc::picker::EventKind::Ready;
        channel.Send(ipc::picker::Message{request.request_id, ready}, {nullptr, 5000});
        ui::FilePickerResult result;
        const bool picked = ui::ShowFilePicker(nullptr, spec,
            ui::ShouldUseDarkMode(ui::ThemeMode::Auto), ui::GetAccentColor(), result);
        if (picked) {
            response.status = ipc::picker::Status::Accepted;
            response.filter_index = static_cast<uint32_t>(result.filter_index);
            for (const auto& path : result.paths) {
                std::u16string text;
                text.reserve(path.size());
                for (const wchar_t c : path) text.push_back(static_cast<char16_t>(c));
                response.paths.push_back(std::move(text));
            }
            if (response.paths.empty()) {
                response.status = ipc::picker::Status::Cancelled;
                response.filter_index = 0;
            }
        } else {
            response.status = ipc::picker::Status::Cancelled;
        }
    }

    ipc::picker::Message reply{request.request_id, std::move(response)};
    channel.Send(reply, {nullptr, 5000});
    return 0;
}

} // namespace luling::app
