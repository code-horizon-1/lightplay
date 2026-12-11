#pragma once
#include <QString>
namespace lightplay::app {
// Opt-in ONLY (default off): installs a Windows unhandled-exception
// filter that writes a local minidump into dumpDir. Nothing is ever
// uploaded; the user may attach the file to a bug report manually.
// No-op on non-Windows. Call once, early, only if the user opted in.
void installLocalCrashDumpHandler(const QString& dumpDir);
} // namespace lightplay::app
