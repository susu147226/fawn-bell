#include "../ipc/picker_protocol.h"

#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace luling::ipc::picker;

int failures = 0;
void Check(bool ok, const char* name) {
    std::cout << (ok ? "[PASS] " : "[FAIL] ") << name << '\n';
    if (!ok) ++failures;
}

RequestId Id(uint8_t seed = 1) {
    RequestId id{};
    for (size_t i = 0; i < id.size(); ++i) id[i] = static_cast<uint8_t>(seed + i);
    return id;
}

Request OpenRequest() {
    Request request;
    request.operation = Operation::OpenFiles;
    request.required_capabilities = Open | Filters;
    request.initial_directory = u"C:\\Windows";
    request.filters = {{u"All files (*.*)", u"*.*"}};
    return request;
}
} // namespace

int main() {
    std::vector<uint8_t> wire;

    {
        const Message request{Id(), OpenRequest()};
        const auto error = Encode(request, wire);
        Check(error == CodecError::None, "encode request");
        Message decoded;
        Check(Decode(wire, decoded) == CodecError::None, "decode request");
        Check(decoded == request, "request round trip");
    }
    {
        Check(wire.size() >= 28, "header present");
        Check(wire[0] == 0x4c && wire[1] == 0x50 && wire[2] == 0x43 && wire[3] == 0x4b,
              "magic is LPCK");
        Check(wire[4] == 1 && wire[5] == 0, "version 1");
        Check(wire[6] == 1 && wire[7] == 0, "kind request");
        uint32_t payload = 0;
        for (size_t i = 0; i < 4; ++i) payload |= static_cast<uint32_t>(wire[8 + i]) << (i * 8);
        Check(payload == wire.size() - 28, "payload length exact");
    }
    {
        bool every_truncation_fails = true;
        for (size_t length = 0; length < wire.size(); ++length) {
            Message decoded;
            if (Decode(std::span<const uint8_t>(wire.data(), length), decoded) == CodecError::None)
                every_truncation_fails = false;
        }
        Check(every_truncation_fails, "every truncation rejected");
        std::vector<uint8_t> trailing = wire;
        trailing.push_back(0);
        Message decoded;
        Check(Decode(trailing, decoded) != CodecError::None, "trailing byte rejected");
    }
    {
        Request request = OpenRequest();
        request.initial_directory = std::u16string(1, u'\xd800'); // Unpaired high surrogate.
        const Message message{Id(), request};
        std::vector<uint8_t> output;
        Check(Encode(message, output) == CodecError::InvalidSemantics, "unpaired surrogate rejected");
    }
    {
        Message message{RequestId{}, OpenRequest()};
        std::vector<uint8_t> output;
        Check(Encode(message, output) == CodecError::InvalidSemantics, "zero request id rejected");
    }
    {
        Request request = OpenRequest();
        request.required_capabilities |= 0x80000000u;
        const Message message{Id(), request};
        std::vector<uint8_t> output;
        Check(Encode(message, output) == CodecError::UnsupportedCapability,
              "unknown capability rejected");
    }
    {
        Request request = OpenRequest();
        request.operation = Operation::SaveFile;
        request.required_capabilities = Save | MultiSelect;
        request.options = AllowMultiSelect;
        const Message message{Id(), request};
        std::vector<uint8_t> output;
        Check(Encode(message, output) == CodecError::InvalidSemantics,
              "multiselect save rejected");
    }
    {
        Request request = OpenRequest();
        request.filter_index = 3;
        const Message message{Id(), request};
        std::vector<uint8_t> output;
        Check(Encode(message, output) == CodecError::InvalidSemantics,
              "filter index out of range rejected");
    }
    {
        Response response;
        response.status = Status::Accepted;
        const Message message{Id(), response};
        std::vector<uint8_t> output;
        Check(Encode(message, output) == CodecError::InvalidSemantics,
              "accepted without paths rejected");
    }
    {
        Response response;
        response.status = Status::Cancelled;
        response.paths = {u"C:\\x"};
        const Message message{Id(), response};
        std::vector<uint8_t> output;
        Check(Encode(message, output) == CodecError::InvalidSemantics,
              "cancelled with paths rejected");
    }
    {
        Request request = OpenRequest();
        const Message request_message{Id(), request};
        Response response;
        response.operation = Operation::OpenFiles;
        response.status = Status::Accepted;
        response.paths = {u"C:\\x"};
        const Message response_message{Id(), response};
        Check(ValidateResponse(request_message, response_message), "response binds to request");
        const Message other{Id(9), response};
        Check(!ValidateResponse(request_message, other), "wrong request id rejected");
        Message failed = response_message;
        std::get<Response>(failed.body).operation = Operation::SaveFile;
        Check(!ValidateResponse(request_message, failed), "wrong operation rejected");
    }
    {
        const Message hello{Id(3), SessionHello{}};
        const auto welcome = MakeSessionWelcome(hello);
        Check(ValidateSessionWelcome(hello, welcome), "session hello/welcome");
        Message bad = hello;
        std::get<SessionHello>(bad.body).max_version = 0;
        Check(!ValidateSessionWelcome(bad, MakeSessionWelcome(bad)), "bad hello rejected");
    }
    {
        // Response can be decoded only after its header says response (kind 2).
        Message request{Id(), OpenRequest()};
        Response response;
        response.operation = Operation::OpenFiles;
        response.status = Status::Cancelled;
        const Message message{Id(7), response};
        std::vector<uint8_t> output;
        Check(Encode(message, output) == CodecError::None, "encode cancelled response");
        Message decoded;
        Check(Decode(output, decoded) == CodecError::None && decoded == message,
              "response round trip");
    }

    std::cout << (failures ? "FAILURES " : "ALL PASS ") << failures << '\n';
    return failures ? 1 : 0;
}
