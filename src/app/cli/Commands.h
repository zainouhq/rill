#pragma once
#include <QStringList>

int runLibraryQuery(const QStringList& arguments);
// A command found by isLibraryQuery: a read-only query, or a write command (docs/cli.md). Creates the application.
int runCommand(int argc, char* argv[], const QStringList& arguments);
// Usage error for a bare word in command position that is not a command.
int rejectUnknownCommand(const QString& word);
