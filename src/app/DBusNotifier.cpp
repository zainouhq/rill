#include "DBusNotifier.h"
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QRegularExpression>
#include "Log.h"

namespace {
const QString kService = QStringLiteral("org.freedesktop.Notifications");
const QString kPath = QStringLiteral("/org/freedesktop/Notifications");
const QString kBus = QStringLiteral("org.freedesktop.DBus");

// Calls `done` with the reply on a later turn of the event loop.
template <class... Types, class Done>
void ask(QObject* context, const QDBusConnection& bus, const QDBusMessage& message, Done done) {
    auto* watcher = new QDBusPendingCallWatcher(bus.asyncCall(message), context);
    QObject::connect(watcher, &QDBusPendingCallWatcher::finished, context, [done](QDBusPendingCallWatcher* w) {
        w->deleteLater();
        done(QDBusPendingReply<Types...>(*w));
    });
}

// Text that shows as it is where markup is read. The Omarchy shell decodes escapes repeatedly and then
// looks for tags, so an escaped tag would come back as one: an invisible word joiner keeps it apart.
QString withoutMarkup(QString text) {
    static const QRegularExpression start(QStringLiteral("([<&])(?=\\S)"));
    return text.replace(start, QStringLiteral("\\1\u2060")).toHtmlEscaped();
}
}

std::unique_ptr<Notifier> Notifier::create() { return std::make_unique<DBusNotifier>(QDBusConnection::sessionBus()); }

DBusNotifier::DBusNotifier(const QDBusConnection& bus, QObject* parent)
    : Notifier(parent), m_bus(bus), m_watcher(kService, bus, QDBusServiceWatcher::WatchForOwnerChange) {
    if (!m_bus.isConnected()) return;
    connect(&m_watcher, &QDBusServiceWatcher::serviceOwnerChanged, this, [this](const QString&, const QString&, const QString& owner) {
        // Another service, or the same one started again: it knows none of the earlier notifications.
        ++m_owner;
        m_markup.reset();
        m_targets.clear();
        m_tokens.clear();
        if (owner.isEmpty()) look(); else setAvailable(true);
    });
    m_bus.connect(kService, kPath, kService, "ActionInvoked", this, SLOT(actionInvoked(uint, QString)));
    m_bus.connect(kService, kPath, kService, "ActivationToken", this, SLOT(activationToken(uint, QString)));
    m_bus.connect(kService, kPath, kService, "NotificationClosed", this, SLOT(closed(uint, uint)));
    look();
}

void DBusNotifier::look() {
    auto owned = QDBusMessage::createMethodCall(kBus, "/org/freedesktop/DBus", kBus, "NameHasOwner");
    owned << kService;
    ask<bool>(this, m_bus, owned, [this, owner = m_owner](const QDBusPendingReply<bool>& reply) {
        if (owner != m_owner) return;                   // it came or went meanwhile
        if (reply.isValid() && reply.value()) return setAvailable(true);
        const auto startable = QDBusMessage::createMethodCall(kBus, "/org/freedesktop/DBus", kBus, "ListActivatableNames");
        ask<QStringList>(this, m_bus, startable, [this, owner](const QDBusPendingReply<QStringList>& reply) {
            if (owner == m_owner) setAvailable(reply.isValid() && reply.value().contains(kService));
        });
    });
}

void DBusNotifier::setAvailable(bool available) {
    if (available == m_available) return;
    m_available = available;
    emit availableChanged();
}

void DBusNotifier::show(const QString& title, const QString& text, qint64 target) {
    if (!m_available) return;
    if (m_markup) return send({title, text, target});
    m_waiting.append({title, text, target});
    if (m_waiting.size() > 1) return;                   // the question is on its way
    const auto question = QDBusMessage::createMethodCall(kService, kPath, kService, "GetCapabilities");
    ask<QStringList>(this, m_bus, question, [this, owner = m_owner](const QDBusPendingReply<QStringList>& reply) {
        // Without an answer, text shown with its escapes is better than text read as markup.
        if (owner == m_owner) m_markup = !reply.isValid() || reply.value().contains("body-markup");
        for (const auto& notification : std::exchange(m_waiting, {})) send(notification);
    });
}

void DBusNotifier::send(const Waiting& n) {
    auto call = QDBusMessage::createMethodCall(kService, kPath, kService, "Notify");
    call << QStringLiteral("Rill") << uint(0) << QStringLiteral("rill") << n.title << (m_markup.value_or(true) ? withoutMarkup(n.text) : n.text)
         << QStringList{"default", "Open"} << QVariantMap{{"desktop-entry", "rill"}} << -1;
    ask<uint>(this, m_bus, call, [this, target = n.target, owner = m_owner](const QDBusPendingReply<uint>& reply) {
        if (!reply.isValid()) qCWarning(rillReader) << "no notification:" << reply.error().message();
        else if (owner == m_owner) m_targets.insert(reply.value(), target);
    });
}

void DBusNotifier::activationToken(uint id, const QString& token) {
    if (m_targets.contains(id)) m_tokens.insert(id, token);
}

void DBusNotifier::actionInvoked(uint id, const QString& action) {
    if (action != "default" || !m_targets.contains(id)) return;
    const auto target = m_targets.value(id);
    // Qt gives it to the compositor when the window asks to be active. Nothing started later may use it.
    const auto token = m_tokens.take(id);
    if (!token.isEmpty()) qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
    emit chosen(target);
    qunsetenv("XDG_ACTIVATION_TOKEN");
}

void DBusNotifier::closed(uint id, uint) {
    m_targets.remove(id);
    m_tokens.remove(id);
}
