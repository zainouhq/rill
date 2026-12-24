#pragma once
#include <QString>

// Whether another process shows windows of the app at this path. Commands and the browser extension's host, which
// need nothing from the app after their start, do not count.
bool isOpenElsewhere(const QString& app);
