#include "../app/picker_bridge_model.h"

#include <iostream>
#include <string>

namespace {
using namespace luling;
using luling::ipc::picker::Operation;

int failures = 0;
void Check(bool ok, const char* name) {
    std::cout << (ok ? "[PASS] " : "[FAIL] ") << name << '\n';
    if (!ok) ++failures;
}

ipc::picker::Request Base(Operation operation, uint32_t capabilities) {
    ipc::picker::Request request;
    request.operation = operation;
    request.required_capabilities = capabilities;
    request.initial_directory = u"C:\\Pictures";
    request.filename = u"shot.png";
    request.default_extension = u"png";
    request.filters = {{u"Images (*.png; *.jpg)", u"*.png;*.jpg"}};
    return request;
}
} // namespace

int main() {
    {
        auto request = Base(Operation::OpenFiles, ipc::picker::Open | ipc::picker::Filters);
        request.options = ipc::picker::AllowMultiSelect;
        request.required_capabilities |= ipc::picker::MultiSelect;
        ui::FolderPickerSpec spec;
        std::wstring reason;
        Check(app::PickerRequestToSpec(request, spec, reason), "open request maps");
        Check(spec.mode == ui::PickerMode::File, "open mode is File");
        Check(spec.allow_multiselect, "open multiselect");
        Check(spec.initial_path == L"C:\\Pictures", "initial directory");
        Check(spec.filename == L"shot.png", "filename");
        Check(spec.default_extension == L"png", "default extension");
        Check(spec.filters.size() == 1 && spec.filters[0].pattern == L"*.png;*.jpg", "filters");
    }
    {
        auto request = Base(Operation::PickFolder, ipc::picker::Folder);
        request.filters.clear();
        request.filename.clear();
        request.default_extension.clear();
        ui::FolderPickerSpec spec;
        std::wstring reason;
        Check(app::PickerRequestToSpec(request, spec, reason), "folder request maps");
        Check(spec.mode == ui::PickerMode::Folder, "folder mode");
    }
    {
        auto request = Base(Operation::SaveFile, ipc::picker::Save | ipc::picker::Filters);
        request.options = ipc::picker::OverwritePrompt;
        ui::FolderPickerSpec spec;
        std::wstring reason;
        Check(app::PickerRequestToSpec(request, spec, reason), "save request maps");
        Check(spec.mode == ui::PickerMode::Save, "save mode");
        Check(spec.default_extension == L"png", "save default extension");
    }
    {
        auto request = Base(Operation::OpenFiles, ipc::picker::Open);
        request.required_capabilities |= ipc::picker::LocalSaveAccessV1;
        ui::FolderPickerSpec spec;
        std::wstring reason;
        Check(!app::PickerRequestToSpec(request, spec, reason), "unknown capability rejected");
        Check(reason == L"capability", "rejection reason");
    }
    {
        auto request = Base(Operation::OpenFiles, ipc::picker::Open | ipc::picker::Filters);
        request.options = ipc::picker::ShowHidden;
        request.required_capabilities |= ipc::picker::DialogLabels;
        request.label_flags = ipc::picker::LabelTitle;
        request.title = u"Pick a cover";
        ui::FolderPickerSpec spec;
        std::wstring reason;
        Check(app::PickerRequestToSpec(request, spec, reason), "labelled request maps");
        Check(spec.show_hidden, "show hidden");
        Check(spec.title == L"Pick a cover", "title label");
    }

    std::cout << (failures ? "FAILURES " : "ALL PASS ") << failures << '\n';
    return failures ? 1 : 0;
}
