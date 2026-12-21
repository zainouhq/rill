#include "MinifluxKeyring.h"
#include <QCryptographicHash>
#ifdef Q_OS_MACOS
#include <Security/Security.h>
#elif !defined(Q_OS_WIN)
#include <QProcess>
#include <QStandardPaths>
#include <QDir>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#endif

namespace rill {

QString MinifluxKeyring::slotFor(const AccountRecord& account) {
    // Bind the random reference to the server and user. A changed endpoint
    // must not receive the credential of the previous one.
    const auto identity = account.endpoint + '\n' + account.username + '\n' + account.authToken;
    return QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex());
}

#ifndef Q_OS_WIN
namespace {
class PlatformKeyring final : public MinifluxKeyring {
#ifdef Q_OS_MACOS
    static CFMutableDictionaryRef query(const QString& slot) {
        auto q = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
        CFDictionarySetValue(q, kSecAttrService, CFSTR("org.rill.Rill.Miniflux"));
        auto account = slot.toCFString();
        CFDictionarySetValue(q, kSecAttrAccount, account);
        CFRelease(account);
        return q;
    }
    QByteArray read(const QString& slot) override {
        auto q = query(slot);
        CFDictionarySetValue(q, kSecReturnData, kCFBooleanTrue);
        CFTypeRef data = nullptr;
        const auto status = SecItemCopyMatching(q, &data);
        CFRelease(q);
        if (status != errSecSuccess) return {};
        auto key = QByteArray::fromCFData(static_cast<CFDataRef>(data));
        CFRelease(data);
        return key;
    }
    bool write(const QString& slot, const QByteArray& key) override {
        auto q = query(slot);
        auto data = key.toCFData();
        CFDictionarySetValue(q, kSecValueData, data);
        CFRelease(data);
        const auto status = SecItemAdd(q, nullptr);
        CFRelease(q);
        return status == errSecSuccess;
    }
    bool remove(const QString& slot) override {
        auto q = query(slot);
        const auto status = SecItemDelete(q);
        CFRelease(q);
        return status == errSecSuccess || status == errSecItemNotFound;
    }
#else
    static bool run(const QString& command, const QString& slot, QByteArray* key = nullptr) {
        QProcess tool;
        QStringList args{command};
        if (command == "store") args << "--label=Rill Miniflux";
        args << "application" << "org.rill.Rill.Miniflux" << "account" << slot;
        // Prefer the system installation. Also support distributions that
        // install helpers under a profile-specific prefix.
        const auto program = QStandardPaths::findExecutable("secret-tool", {
            "/usr/bin", "/usr/local/bin", "/run/current-system/sw/bin", QDir::homePath() + "/.nix-profile/bin"
        });
        if (program.isEmpty()) return false;
        tool.start(program, args);
        if (!tool.waitForStarted()) return false;
        if (command == "store") tool.write(*key);
        tool.closeWriteChannel();
        if (!tool.waitForFinished(30000)) {
            tool.kill();
            tool.waitForFinished();
            return false;
        }
        if (tool.exitStatus() != QProcess::NormalExit || tool.exitCode() != 0) return false;
        if (command == "lookup") *key = tool.readAllStandardOutput().trimmed();
        return true;
    }
    enum class Match { Unknown, Missing, Locked, Unlocked };
    static Match find(const QString& slot) {
        // SearchItems distinguishes a locked item from an absent one without prompting.
        using Attributes = QMap<QString, QString>;
        qDBusRegisterMetaType<Attributes>();
        auto search = QDBusMessage::createMethodCall("org.freedesktop.secrets", "/org/freedesktop/secrets",
                                                     "org.freedesktop.Secret.Service", "SearchItems");
        search << QVariant::fromValue(Attributes{{"application", "org.rill.Rill.Miniflux"}, {"account", slot}});
        const auto reply = QDBusConnection::sessionBus().call(search, QDBus::Block, 5000);
        if (reply.type() != QDBusMessage::ReplyMessage || reply.signature() != "aoao") return Match::Unknown;
        if (!qdbus_cast<QList<QDBusObjectPath>>(reply.arguments().first()).isEmpty()) return Match::Unlocked;
        return qdbus_cast<QList<QDBusObjectPath>>(reply.arguments().last()).isEmpty() ? Match::Missing : Match::Locked;
    }
    QByteArray read(const QString& slot) override {
        if (find(slot) != Match::Unlocked) return {};
        QByteArray key;
        run("lookup", slot, &key);
        return key;
    }
    bool write(const QString& slot, const QByteArray& key) override {
        auto input = key;
        return run("store", slot, &input);
    }
    bool remove(const QString& slot) override {
        // secret-tool also exits nonzero when the item was already removed.
        return run("clear", slot) || find(slot) == Match::Missing;
    }
#endif
};
}

std::shared_ptr<MinifluxKeyring> MinifluxKeyring::platform() {
    return std::make_shared<PlatformKeyring>();
}
#endif

}
