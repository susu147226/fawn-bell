#include "picker_bridge_model.h"

namespace luling::app {
namespace {

std::wstring FromUtf16(const std::u16string& text) {
    std::wstring out;
    out.reserve(text.size());
    for (const char16_t c : text) out.push_back(static_cast<wchar_t>(c));
    return out;
}

constexpr uint32_t kLocalCapabilities =
    ipc::picker::Open | ipc::picker::Folder | ipc::picker::Save |
    ipc::picker::MultiSelect | ipc::picker::Filters | ipc::picker::DialogLabels;

} // namespace

bool PickerRequestToSpec(const ipc::picker::Request& request, ui::FolderPickerSpec& spec,
                         std::wstring& reason) {
    if (request.required_capabilities & ~kLocalCapabilities) {
        reason = L"capability";
        return false;
    }
    switch (request.operation) {
        case ipc::picker::Operation::OpenFiles: spec.mode = ui::PickerMode::File; break;
        case ipc::picker::Operation::PickFolder: spec.mode = ui::PickerMode::Folder; break;
        case ipc::picker::Operation::SaveFile: spec.mode = ui::PickerMode::Save; break;
        default: reason = L"operation"; return false;
    }
    spec.initial_path = FromUtf16(request.initial_directory);
    spec.filename = FromUtf16(request.filename);
    spec.default_extension = FromUtf16(request.default_extension);
    spec.filters.clear();
    for (const auto& filter : request.filters) {
        spec.filters.push_back({FromUtf16(filter.label), FromUtf16(filter.pattern)});
    }
    spec.filter_index = request.filter_index;
    spec.allow_multiselect = (request.options & ipc::picker::AllowMultiSelect) != 0;
    spec.show_hidden = (request.options & ipc::picker::ShowHidden) != 0;
    if (request.label_flags & ipc::picker::LabelTitle) spec.title = FromUtf16(request.title);
    return true;
}

} // namespace luling::app
