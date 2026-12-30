#include "WhatsNew.h"
#include "Settings.h"
#include "Version.h"
#include <QFile>
#include <QRegularExpression>
#include <QUrl>
#include <QVersionNumber>
#include <utility>

namespace {
QString bundled() {
    QFile file(QStringLiteral(":/rill/CHANGELOG.md"));
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}
}

WhatsNew::WhatsNew(QObject* parent) : WhatsNew(bundled(), rill::version(), parent) {}

WhatsNew::WhatsNew(const QString& changelog, const QString& version, QObject* parent)
    : QObject(parent), m_changelog(changelog), m_version(version) {}

QVariantList WhatsNew::between(const QString& changelog, const QString& after, const QString& upTo) {
    static const QRegularExpression heading(QStringLiteral("^## (?:(\\d+\\.\\d+\\.\\d+)\\s*$)?"), QRegularExpression::MultilineOption);
    const auto from = QVersionNumber::fromString(after), to = QVersionNumber::fromString(upTo);
    QVariantList found;
    QString version;
    qsizetype start = 0;
    const auto add = [&](qsizetype end) {
        const auto number = QVersionNumber::fromString(version);
        const QString text = changelog.sliced(start, end - start).trimmed();
        if (!version.isEmpty() && !text.isEmpty() && number > from && number <= to)
            found << QVariantMap{{QStringLiteral("version"), version}, {QStringLiteral("text"), text}};
    };
    for (auto it = heading.globalMatch(changelog); it.hasNext();) {
        const auto match = it.next();
        add(match.capturedStart());
        version = match.captured(1);
        start = match.capturedEnd();
    }
    add(changelog.size());
    return found;
}

void WhatsNew::newLibrary(Settings& settings) const {
    if (settings.lastVersion().isEmpty()) settings.setLastVersion(m_version);
}

void WhatsNew::start(Settings& settings) {
    const QString last = settings.lastVersion();
    if (last == m_version) return;
    settings.setLastVersion(m_version);
    if (!QVersionNumber::fromString(last).isNull()) m_sinceUpdate = between(m_changelog, last, m_version);
    else {
        // Which version was there before is not known.
        const QVariantList changes = all();
        if (!changes.isEmpty() && changes.first().toMap().value(QStringLiteral("version")) == m_version)
            m_sinceUpdate = {changes.first()};
    }
    if (!m_sinceUpdate.isEmpty()) emit sinceUpdateChanged();
}

void WhatsNew::seen() {
    if (!std::exchange(m_sinceUpdate, {}).isEmpty()) emit sinceUpdateChanged();
}

QString WhatsNew::address(const QString& link) const {
    return QUrl(QStringLiteral("https://github.com/zainouhq/rill/blob/master/")).resolved(QUrl(link)).toString(QUrl::FullyEncoded);
}
