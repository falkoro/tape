#pragma once

#include <QStringList>

// The commands agents run with no window. `args` excludes the program name.
// isCommand() decides before the application exists whether these arguments
// need a window, so main() can run commands offscreen.
bool isCommand(const QStringList &args);
// Runs a command and returns its exit code (0 or 1).
int runCli(const QStringList &args);
// The file to open in the window, from `tape [open] [file]`.
QString fileToOpen(const QStringList &args);
