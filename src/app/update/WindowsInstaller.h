#pragma once
#include "Installer.h"

// For a copy that data/windows/installer.nsi put in `folder`.
std::shared_ptr<Installer> windowsInstaller(const QString& folder, const QByteArray& publicKey);
