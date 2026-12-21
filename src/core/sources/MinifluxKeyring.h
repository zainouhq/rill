#pragma once
#include "Types.h"
#include <memory>

namespace rill {

// Blocking platform calls. Run on a worker, never on the UI thread.
class MinifluxKeyring {
public:
    virtual ~MinifluxKeyring() = default;
    // Missing and unavailable keys both read as empty. Removing an absent key succeeds.
    virtual QByteArray read(const QString& slot) = 0;
    virtual bool write(const QString& slot, const QByteArray& key) = 0;
    virtual bool remove(const QString& slot) = 0;
    static QString slotFor(const AccountRecord& account);
    static std::shared_ptr<MinifluxKeyring> platform();
};

}
