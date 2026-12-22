#pragma once
#include <QByteArray>
#include <QString>
#include <memory>

namespace rill {

// Secrets in the system's keyring, under one service name for each use.
// Blocking platform calls. Run on a worker, never on the UI thread.
class Keyring {
public:
    virtual ~Keyring() = default;
    // Missing and unavailable keys both read as empty. Removing an absent key succeeds.
    virtual QByteArray read(const QString& slot) = 0;
    virtual bool write(const QString& slot, const QByteArray& key) = 0;
    virtual bool remove(const QString& slot) = 0;
    // `label` is what keyring managers show for the entry on Linux.
    static std::shared_ptr<Keyring> platform(const QString& service, const QString& label);
};

}
