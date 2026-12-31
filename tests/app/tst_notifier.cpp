#include <QtTest>
#include <QDBusConnection>
#include <QDBusError>
#include <QDBusMessage>
#include "DBusNotifier.h"

// Notifications against a message bus of our own (RILL-123): what the service is sent, what a click brings
// back, and a service that comes, goes or is not there.

namespace {

const QString kName = QStringLiteral("org.freedesktop.Notifications");
const QString kPath = QStringLiteral("/org/freedesktop/Notifications");

struct Shown { QString app, icon, title, text; QStringList actions; QVariantMap hints; uint id = 0; };

class Service : public QObject {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.Notifications")
public:
    Service(const QString& address, const QString& connection) : m_connection(connection), m_bus(QDBusConnection::connectToBus(address, connection)) {
        m_bus.registerObject(kPath, this, QDBusConnection::ExportAllSlots);
    }
    ~Service() override { leave(); QDBusConnection::disconnectFromBus(m_connection); }
    bool come() {
        const bool here = m_bus.registerService(kName);
        if (!here) qWarning() << m_bus.lastError();
        return here;
    }
    void leave() { m_bus.unregisterService(kName); }
    // Takes the name over without a moment when nobody has it.
    bool replace(Service& other) {
        const auto request = [](QDBusConnection& bus, uint flags) {
            auto call = QDBusMessage::createMethodCall("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName");
            call << kName << flags;
            return bus.call(call).arguments().value(0).toUInt();
        };
        return request(other.m_bus, 1) == 4 && request(m_bus, 2) == 1;     // may be replaced; replace it
    }
    void send(const QString& signal, const QVariantList& arguments) {
        auto message = QDBusMessage::createSignal(kPath, kName, signal);
        message.setArguments(arguments);
        m_bus.send(message);
    }
    void click(uint id, const QString& token = {}) {
        if (!token.isEmpty()) send("ActivationToken", {id, token});
        send("ActionInvoked", {id, QStringLiteral("default")});
    }

    bool hangs = false;                                                    // does not say what it can do
    std::optional<QStringList> capabilities = QStringList{"body", "actions"};
    QList<Shown> shown;
    int asked = 0;

public slots:
    QStringList GetCapabilities(const QDBusMessage& message) {
        ++asked;
        if (hangs) message.setDelayedReply(true);
        else if (!capabilities) { message.setDelayedReply(true); m_bus.send(message.createErrorReply(QDBusError::Failed, "no")); }
        return capabilities.value_or(QStringList{});
    }
    uint Notify(const QString& app, uint, const QString& icon, const QString& title, const QString& text, const QStringList& actions,
                const QVariantMap& hints, int) {
        shown.append({app, icon, title, text, actions, hints, ++m_last});
        return m_last;
    }

private:
    QString m_connection;
    QDBusConnection m_bus;
    uint m_last = 0;
};

}

class tst_notifier : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    QProcess m_daemon;
    QString m_address;
    int m_connections = 0;

    QString connection() { return QStringLiteral("notifier%1").arg(++m_connections); }
    QDBusConnection client() { return QDBusConnection::connectToBus(m_address, connection()); }
    // Everything sent so far has arrived: the bus answers in order.
    static void settle() { QTest::qWait(100); }

private slots:
    void init() {
        const auto daemon = QStandardPaths::findExecutable("dbus-daemon");
        if (daemon.isEmpty()) QSKIP("needs dbus-daemon");
        QDir().mkpath(m_dir.filePath("services"));
        QFile config(m_dir.filePath("bus.conf"));
        QVERIFY(config.open(QIODevice::WriteOnly));
        config.write(QStringLiteral("<busconfig><type>session</type><listen>unix:dir=%1</listen><servicedir>%1/services</servicedir>"
                                    "<policy context=\"default\"><allow send_destination=\"*\" eavesdrop=\"true\"/><allow eavesdrop=\"true\"/><allow own=\"*\"/></policy></busconfig>")
                         .arg(m_dir.path()).toUtf8());
        config.close();
        m_daemon.start(daemon, {"--config-file=" + config.fileName(), "--nofork", "--print-address"});
        QVERIFY(m_daemon.waitForReadyRead(10'000));
        m_address = QString::fromUtf8(m_daemon.readLine()).trimmed();
        QVERIFY(!m_address.isEmpty());
    }
    void cleanup() {
        m_daemon.kill();
        m_daemon.waitForFinished();
    }

    void aTitleArrivesAsPlainText_data() {
        QTest::addColumn<QStringList>("capabilities");
        QTest::addColumn<QString>("sent");
        const QString apart = "&lt;\u2060b&gt;Q&amp;\u2060A&lt;\u2060/b&gt; http:\u2060//x.example";      // no tag and no link
        QTest::newRow("markup") << QStringList{"body", "body-markup"} << apart;
        QTest::newRow("plain") << QStringList{"body"} << "<b>Q&A</b> http://x.example";
        QTest::newRow("no answer") << QStringList{} << apart;
    }
    void aTitleArrivesAsPlainText() {
        QFETCH(QStringList, capabilities);
        QFETCH(QString, sent);
        Service service(m_address, connection());
        service.capabilities = capabilities.isEmpty() ? std::nullopt : std::optional(capabilities);
        QVERIFY(service.come());
        DBusNotifier notifier(client());
        QTRY_VERIFY(notifier.available());
        notifier.show("<i>Feed</i>", "<b>Q&A</b> http://x.example", 7);
        notifier.show("Feed", "Second", 8);
        QTRY_COMPARE(service.shown.size(), 2);
        QCOMPARE(service.shown.first().text, sent);
        QCOMPARE(service.shown.first().title, "<i>Feed</i>");              // never markup
        QCOMPARE(service.shown.first().app, "Rill");
        QCOMPARE(service.shown.first().hints.value("desktop-entry").toString(), "rill");
        QCOMPARE(service.shown.first().actions.value(0), "default");
        QCOMPARE(service.shown.last().text, "Second");
        QCOMPARE(service.asked, 1);
    }

    void aClickComesBackWithItsToken() {
        Service service(m_address, connection());
        QVERIFY(service.come());
        DBusNotifier notifier(client());
        QTRY_VERIFY(notifier.available());
        QList<std::pair<qint64, QByteArray>> chosen;
        connect(&notifier, &Notifier::chosen, this, [&](qint64 target) { chosen.append({target, qgetenv("XDG_ACTIVATION_TOKEN")}); });
        notifier.show("F", "One", 41);
        notifier.show("F", "Two", 42);
        QTRY_COMPARE(service.shown.size(), 2);
        settle();
        service.click(service.shown.last().id, "token");
        service.click(99, "stray");                                        // of another app
        service.send("ActionInvoked", {service.shown.first().id, QStringLiteral("else")});
        service.click(service.shown.first().id);
        QTRY_COMPARE(chosen.size(), 2);
        QCOMPARE(chosen.first().first, 42);
        QCOMPARE(chosen.first().second, "token");
        QCOMPARE(chosen.last().first, 41);
        QCOMPARE(chosen.last().second, "");
        QVERIFY(!qEnvironmentVariableIsSet("XDG_ACTIVATION_TOKEN"));       // nothing started later may use it
        service.send("NotificationClosed", {service.shown.first().id, uint(2)});
        service.click(service.shown.first().id);
        settle();
        QCOMPARE(chosen.size(), 2);
    }

    void aServiceComesAndGoes() {
        DBusNotifier notifier(client());
        QSignalSpy changed(&notifier, &Notifier::availableChanged), chosen(&notifier, &Notifier::chosen);
        settle();
        QVERIFY(!notifier.available());
        notifier.show("F", "Nobody", 1);
        uint old = 0;
        {
            Service service(m_address, connection());
            QVERIFY(service.come());
            QTRY_VERIFY(notifier.available());
            notifier.show("F", "a & b", 2);
            QTRY_COMPARE(service.shown.size(), 1);
            QCOMPARE(service.shown.first().text, "a & b");
            old = service.shown.first().id;
            settle();
        }
        QTRY_VERIFY(!notifier.available());
        notifier.show("F", "Nobody", 3);
        Service next(m_address, connection());
        next.capabilities = QStringList{"body-markup"};
        QVERIFY(next.come());
        QTRY_VERIFY(notifier.available());
        QCOMPARE(changed.count(), 3);
        next.click(old);                                                   // its ids are its own
        settle();
        QCOMPARE(chosen.count(), 0);
        notifier.show("F", "a & b", 4);
        QTRY_COMPARE(next.shown.size(), 1);
        QCOMPARE(next.shown.first().text, "a &amp; b");
    }

    // Another service takes over from one that hangs, and is asked for itself.
    void aServiceThatHangsHoldsUpNothing() {
        auto old = std::make_unique<Service>(m_address, connection());
        old->hangs = true;
        QVERIFY(old->come());
        DBusNotifier notifier(client());
        QTRY_VERIFY(notifier.available());
        notifier.show("F", "a & b", 1);
        QTRY_COMPARE(old->asked, 1);
        settle();
        QCOMPARE(old->shown.size(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(old->shown.size(), 1, 4000);             // it is sent anyway, soon
        QCOMPARE(old->shown.first().text, "a &amp; b");

        Service hanging(m_address, connection()), next(m_address, connection());
        hanging.hangs = true;
        old.reset();
        QVERIFY(hanging.come());
        QTRY_VERIFY(notifier.available());
        settle();
        notifier.show("F", "c & d", 2);
        QTRY_COMPARE(hanging.asked, 1);
        QVERIFY(next.replace(hanging));
        QTRY_COMPARE_WITH_TIMEOUT(next.shown.size(), 1, 1000);
        QCOMPARE(next.shown.first().text, "c & d");
        QTest::qWait(2200);                                                // the late answer of the one before
        QCOMPARE(next.shown.size() + hanging.shown.size(), 1);
    }

    // A notification written for one service never reaches another that has just taken its place.
    void whatIsWrittenForOneServiceStaysWithIt() {
        Service plain(m_address, connection()), markup(m_address, connection());
        markup.capabilities = QStringList{"body-markup"};
        QVERIFY(plain.come());
        DBusNotifier notifier(client());
        QTRY_VERIFY(notifier.available());
        notifier.show("F", "One", 1);
        QTRY_COMPARE(plain.shown.size(), 1);
        QVERIFY(markup.replace(plain));                                    // and the notifier has not heard of it
        notifier.show("F", "a & b", 2);
        settle();
        QCOMPARE(markup.shown.size(), 0);
        notifier.show("F", "a & b", 3);
        QTRY_COMPARE(markup.shown.size(), 1);
        QCOMPARE(markup.shown.first().text, "a &amp; b");
    }

    // Most desktops start the service with the first notification.
    void aServiceThatHasToStartIsAskedForItself() {
        QFile entry(m_dir.filePath("services/notify.service"));
        QVERIFY(entry.open(QIODevice::WriteOnly));
        entry.write("[D-BUS Service]\nName=org.freedesktop.Notifications\nExec=/bin/sleep 5\n");   // takes a while
        entry.close();
        cleanup();
        init();
        DBusNotifier notifier(client());
        QTRY_VERIFY(notifier.available());
        QSignalSpy chosen(&notifier, &Notifier::chosen);
        notifier.show("F", "a & b", 1);
        QTest::qWait(2300);                                                // longer than a running one may take to answer
        Service service(m_address, connection());
        QVERIFY(service.come());
        QTRY_COMPARE(service.shown.size(), 1);
        settle();
        QCOMPARE(service.shown.size(), 1);
        QCOMPARE(service.shown.first().text, "a & b");
        service.click(service.shown.first().id);
        QTRY_COMPARE(chosen.count(), 1);
        QVERIFY(entry.remove());
    }
    void aServiceThatDoesNotStartIsUnavailable() {
        QFile entry(m_dir.filePath("services/notify.service"));
        QVERIFY(entry.open(QIODevice::WriteOnly));
        entry.write("[D-BUS Service]\nName=org.freedesktop.Notifications\nExec=/bin/false\n");
        entry.close();
        cleanup();
        init();
        DBusNotifier notifier(client());
        QTRY_VERIFY(notifier.available());
        notifier.show("F", "It does not start", 1);
        QTRY_VERIFY(!notifier.available());                                // Settings says so
        Service service(m_address, connection());
        QVERIFY(service.come());
        QTRY_VERIFY(notifier.available());
        notifier.show("F", "It runs", 2);
        QTRY_COMPARE(service.shown.size(), 1);
        QCOMPARE(service.shown.first().text, "It runs");
        QVERIFY(entry.remove());
    }

    void noBusIsNoService() {
        DBusNotifier notifier(QDBusConnection::connectToBus("unix:path=" + m_dir.filePath("none"), connection()));
        settle();
        QVERIFY(!notifier.available());
        notifier.show("F", "T", 1);
    }
};

QTEST_GUILESS_MAIN(tst_notifier)
#include "tst_notifier.moc"
