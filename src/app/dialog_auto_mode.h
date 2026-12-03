#pragma once

namespace luling::app {

// Hidden: luling.exe --dialog-auto-enable <dll> | --dialog-auto-disable |
// --dialog-auto-status, optionally with --out <file>. Prints one line:
// enabled | disabled | conflict | missing | mismatch | error: <reason>.
int RunDialogAutoCommand(int argc, wchar_t** argv);

// Hidden: creates both registered dialog classes and verifies that the
// returned object is the Luling proxy. 0 = takeover active, 3 = native
// fallback, 4 = failure.
int RunDialogAutoProbe();

// Hidden: opens a real dialog through the registered class. "save" selects
// the save dialog; anything else opens the open dialog.
int RunDialogAutoTest(int argc, wchar_t** argv);

} // namespace luling::app
