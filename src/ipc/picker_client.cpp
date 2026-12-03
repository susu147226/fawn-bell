#include "picker_client.h"
#include "picker_session.h"

#include <filesystem>
#include <optional>
#include <vector>

namespace luling::ipc::picker {
namespace {

Message Terminal(const Message& request, Status status, DWORD error = ERROR_SUCCESS) {
    Response response;
    if (const auto* body = std::get_if<Request>(&request.body)) response.operation = body->operation;
    response.status = status;
    response.error_code = error;
    response.error_source = error ? ErrorSource::Win32 : ErrorSource::None;
    return {request.request_id, std::move(response)};
}

struct ClientGuard {
    bool& active;
    explicit ClientGuard(bool& value) : active(value) { active = true; }
    ~ClientGuard() { active = false; }
};

struct Child {
    PipeHandle job;
    PipeHandle process;
    ~Child() {
        // Closing this private job cannot terminate the caller or unrelated apps.
        job.Reset();
        if (process) WaitForSingleObject(process.Get(), 5000);
    }
};

PickerClientOutcome Exchange(const std::wstring& executable, const std::wstring& desktop,
                             const Message& request, HWND owner, HANDLE cancel) {
    Server server;
    auto transport = Server::Create(server);
    if (!transport) return {Terminal(request, Status::Failed, transport.error), false, false};
    Child child;
    child.job.Reset(CreateJobObjectW(nullptr, nullptr));
    if (!child.job) return {Terminal(request, Status::Failed, GetLastError()), false, false};
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(child.job.Get(), JobObjectExtendedLimitInformation, &limits,
                                 sizeof(limits)))
        return {Terminal(request, Status::Failed, GetLastError()), false, false};
    std::wstring command = L"\"" + executable + L"\" --picker-host " + server.Name() + L" " +
                           std::to_wstring(GetCurrentProcessId());
    if (owner) command += L" " + std::to_wstring(reinterpret_cast<uintptr_t>(owner));
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.lpDesktop = const_cast<wchar_t*>(desktop.c_str());
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr, nullptr, &startup, &info))
        return {Terminal(request, Status::Failed, GetLastError()), false, false};
    child.process.Reset(info.hProcess);
    PipeHandle thread(info.hThread);
    if (!AssignProcessToJobObject(child.job.Get(), child.process.Get())) {
        const DWORD error = GetLastError();
        TerminateProcess(child.process.Get(), error); // Only our still-suspended child.
        return {Terminal(request, Status::Failed, error), false, false};
    }
    AllowSetForegroundWindow(info.dwProcessId);
    if (ResumeThread(thread.Get()) == static_cast<DWORD>(-1))
        return {Terminal(request, Status::Failed, GetLastError()), false, false};
    Channel channel;
    bool request_delivered = false;
    transport = server.Accept(child.process.Get(), channel, {cancel, 10000});
    if (transport) transport = NegotiatePickerSession(channel, request, {cancel, 10000});
    if (transport) {
        request_delivered = true;
        transport = channel.Send(request, {cancel, 10000});
    }
    Message response;
    bool got_response = false;
    bool ui_shown = false;
    if (transport) transport = channel.Receive(response, {cancel, 20000});
    if (transport) {
        const auto* event = std::get_if<SessionEvent>(&response.body);
        if (event && event->kind == EventKind::Ready &&
            response.request_id == request.request_id) {
            // The host reached its window. From here on waiting is the user's
            // decision, so only the host disappearing can end the wait.
            ui_shown = true;
            response = Message{};
            transport = channel.Receive(response, {cancel, INFINITE});
            got_response = static_cast<bool>(transport);
        } else {
            got_response = true;
        }
    }
    if (!transport || !got_response)
        return {Terminal(request,
                         transport.error == ERROR_CANCELLED ? Status::Cancelled : Status::Failed,
                         transport.error == ERROR_CANCELLED ? ERROR_SUCCESS : transport.error),
                request_delivered, ui_shown};
    if (!ValidateResponse(request, response))
        return {Terminal(request, Status::Failed, ERROR_INVALID_DATA), request_delivered,
                ui_shown};
    // No result reaches the caller until the private host is cleaned up.
    WaitForSingleObject(child.process.Get(), 2000);
    const auto* body = std::get_if<Response>(&response.body);
    const bool shown = ui_shown ||
        (body && (body->status == Status::Accepted || body->status == Status::Cancelled));
    return {std::move(response), request_delivered, shown};
}

} // namespace

PickerClientOutcome RunPickerClientDetailed(std::wstring executable, Message request, HWND owner,
                                            HANDLE cancel) {
    static thread_local bool active = false;
    if (active) return {Terminal(request, Status::Failed, ERROR_BUSY), false, false};
    ClientGuard call(active);
    std::vector<uint8_t> encoded;
    if (!std::holds_alternative<Request>(request.body) || Encode(request, encoded) != CodecError::None)
        return {Terminal(request, Status::Failed, ERROR_INVALID_DATA), false, false};
    if (owner && !IsWindow(owner))
        return {Terminal(request, Status::Failed, ERROR_INVALID_WINDOW_HANDLE), false, false};
    if (executable.find(L'"') != std::wstring::npos ||
        !std::filesystem::path(executable).is_absolute())
        return {Terminal(request, Status::Failed, ERROR_INVALID_NAME), false, false};
    if (cancel) {
        const DWORD state = WaitForSingleObject(cancel, 0);
        if (state == WAIT_OBJECT_0) return {Terminal(request, Status::Cancelled), false, false};
        if (state != WAIT_TIMEOUT) return {Terminal(request, Status::Failed, ERROR_INVALID_HANDLE), false, false};
    }
    wchar_t desktop[32768]{};
    DWORD needed = 0;
    if (!GetUserObjectInformationW(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desktop,
                                   sizeof(desktop), &needed))
        return {Terminal(request, Status::Failed, GetLastError()), false, false};
    try {
        return Exchange(executable, desktop, request, owner, cancel);
    } catch (...) {
        return {Terminal(request, Status::Failed, ERROR_NOT_ENOUGH_MEMORY), false, false};
    }
}

Message RunPickerClient(std::wstring executable, Message request, HWND owner, HANDLE cancel) {
    return RunPickerClientDetailed(std::move(executable), std::move(request), owner, cancel).response;
}

} // namespace luling::ipc::picker
