#pragma once

namespace luling::app {

// Hidden: luling.exe --picker-remote-test [cancel|wait] [--out <file>]
// Starts a picker host through the real client path. "cancel" cancels after
// the host is up; "wait" leaves the dialog to the user.
int RunPickerRemoteTest(int argc, wchar_t** argv);

} // namespace luling::app
