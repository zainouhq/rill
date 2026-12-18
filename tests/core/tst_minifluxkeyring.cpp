#include "sources/MinifluxKeyring.h"
#include <QCoreApplication>
#include <QUuid>

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    if (!qEnvironmentVariableIsSet("RILL_DISPOSABLE_KEYRING")) return 77;
    const auto keys = rill::MinifluxKeyring::platform();
    const auto slot = QUuid::createUuid().toString();
    const auto value = QUuid::createUuid().toByteArray();
    if (!keys->write(slot, value)) return 1;
    if (keys->read(slot) != value) return 2;
    if (!keys->remove(slot) || !keys->read(slot).isEmpty()) return 3;
    // Disconnect can race with the user clearing the same item.
    if (!keys->remove(slot)) return 4;
    return 0;
}
