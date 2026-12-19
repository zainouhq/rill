#pragma once
#include <QStringList>

int runLibraryQuery(const QStringList& arguments);
// Usage error for a bare word in command position that is not a command.
int rejectUnknownCommand(const QString& word);
