#pragma once
#include "Keyring.h"
#include "Types.h"

namespace rill::MinifluxKeyring {

QString slotFor(const AccountRecord& account);
std::shared_ptr<Keyring> platform();

}
