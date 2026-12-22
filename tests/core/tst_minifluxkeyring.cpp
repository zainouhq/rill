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
    // Another service never sees this one's entries, under the same slot either.
    const auto sync = rill::Keyring::platform("org.rill.Rill.ReadLaterSync", "Rill Read Later sync");
    const auto password = QByteArray("p\xC3\xA4ss word\"'$");
    if (!sync->read(slot).isEmpty()) return 5;
    if (!sync->write(slot, password) || sync->read(slot) != password || keys->read(slot) != value) return 6;
    // A password is what was typed, spaces around it included.
    for (const QByteArray& typed : {QByteArray(" a "), QByteArray("a\t"), QByteArray("\xC2\xA0" "a")})
        if (!sync->write(slot, typed) || sync->read(slot) != typed) return 8;
    if (!sync->remove(slot) || !sync->read(slot).isEmpty() || keys->read(slot) != value) return 7;
    if (!keys->remove(slot) || !keys->read(slot).isEmpty()) return 3;
    // Disconnect can race with the user clearing the same item.
    if (!keys->remove(slot)) return 4;
    return 0;
}
