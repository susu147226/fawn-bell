#pragma once

namespace luling::app {

// Hidden: luling.exe --dialog-auto-enable <dll> | --dialog-auto-disable |
// --dialog-auto-status, optionally with --out <file>. Prints one line:
// enabled | disabled | conflict | missing | mismatch | error: <reason>.
int RunDialogAutoCommand(int argc, wchar_t** argv);

} // namespace luling::app
