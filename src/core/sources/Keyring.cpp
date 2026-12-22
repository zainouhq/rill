#include "Keyring.h"
#ifdef Q_OS_MACOS
#include <Security/Security.h>
#else
#include <QProcess>
#include <QStandardPaths>
#include <QDir>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusMetaType>
#endif

namespace rill {

namespace {
class PlatformKeyring final : public Keyring {
    const QString m_service, m_label;

public:
    PlatformKeyring(const QString& service, const QString& label) : m_service(service), m_label(label) {}

private:
#ifdef Q_OS_MACOS
    CFMutableDictionaryRef query(const QString& slot) const {
        auto q = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CFDictionarySetValue(q, kSecClass, kSecClassGenericPassword);
        auto service = m_service.toCFString();
        CFDictionarySetValue(q, kSecAttrService, service);
        CFRelease(service);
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
    bool run(const QString& command, const QString& slot, QByteArray* key = nullptr) const {
        QProcess tool;
        QStringList args{command};
        if (command == "store") args << "--label=" + m_label;
        args << "application" << m_service << "account" << slot;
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
        if (command == "lookup") *key = tool.readAllStandardOutput();     // exactly as stored
        return true;
    }
    enum class Match { Unknown, Missing, Locked, Unlocked };
    Match find(const QString& slot) const {
        // SearchItems distinguishes a locked item from an absent one without prompting.
        using Attributes = QMap<QString, QString>;
        qDBusRegisterMetaType<Attributes>();
        auto search = QDBusMessage::createMethodCall("org.freedesktop.secrets", "/org/freedesktop/secrets",
                                                     "org.freedesktop.Secret.Service", "SearchItems");
        search << QVariant::fromValue(Attributes{{"application", m_service}, {"account", slot}});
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

std::shared_ptr<Keyring> Keyring::platform(const QString& service, const QString& label) {
    return std::make_shared<PlatformKeyring>(service, label);
}

}
