#include "Updater.h"
#include "Settings.h"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLoggingCategory>
#include <QMetaEnum>
#include <QNetworkAccessManager>
#include <QRegularExpression>
#include <QVersionNumber>
#include <QtConcurrentRun>

Q_LOGGING_CATEGORY(lcUpdate, "rill.update", QtInfoMsg)

namespace {
constexpr qint64 Day = 24 * 60 * 60;
constexpr qint64 MostText = 64 * 1024;       // SHA256SUMS and its signature
constexpr qint64 MostPackage = 1LL << 30;
constexpr int Quarter = 15 * 60 * 1000, Hour = 4 * Quarter;

qint64 now() { return QDateTime::currentSecsSinceEpoch(); }
bool newer(const QString& a, const QString& b) { return QVersionNumber::fromString(a) > QVersionNumber::fromString(b); }
}

Updater::Updater(std::shared_ptr<Installer> installer, const QString& address, const QString& installed,
                 Settings& settings, QNetworkAccessManager& nam, QObject* parent)
    : QObject(parent), m_installer(std::move(installer)), m_address(address), m_installed(installed),
      m_settings(settings), m_nam(nam), m_lock(m_installer->lockFile()) {
    m_lock.setStaleLockTime(0);   // a download can take long; the lock of a process that is gone still gives way
    connect(&m_timer, &QTimer::timeout, this, &Updater::tick);
    connect(&m_settings, &Settings::changed, this, [this, was = settings.automaticUpdates()]() mutable {
        const bool on = m_settings.automaticUpdates();
        if (std::exchange(was, on) == on) return;
        if (on && m_timer.isActive()) check(false);
        else if (!on && !m_asked && m_reply) m_reply->abort();
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
        m_installer->cancel();
        if (m_state != Ready || (!m_settings.automaticUpdates() && !m_asked)) return;
        if (const QString error = m_installer->finish(m_version); !error.isEmpty())
            qCWarning(lcUpdate).noquote() << "Cannot install Rill" << m_version << "-" << error;
    });
}

Updater::~Updater() {
    if (!m_reply) return;
    m_reply->disconnect(this);
    m_reply->abort();
}

void Updater::start(int firstMs) {
    run([installer = m_installer] { return installer->waiting(); }, [this](const QString& version) {
        if (!version.isEmpty() && m_state == Idle) setState(Ready, version);
    });
    m_timer.start(firstMs);
}

void Updater::tick() {
    m_timer.setInterval(Quarter);
    const qint64 last = m_settings.lastUpdateCheck(), time = now();
    if (m_settings.automaticUpdates() && (time < last || time - last >= Day)) check(false);
}

void Updater::check(bool asked) {
    if (m_restarting) return;
    if (m_state == Checking || m_state == Downloading) {
        m_asked = m_asked || asked;
        return;
    }
    m_asked = asked || (m_asked && m_state == Ready);
    m_before = m_state == Ready || m_state == Available || m_state == Failed ? m_state : Idle;
    m_known = m_version;
    setState(Checking, m_version);
    // The redirect names the newest version. Only the signed list decides whether that is believed.
    QNetworkReply* reply = get(QStringLiteral("latest/SHA256SUMS"), false);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        static const QRegularExpression folder(QStringLiteral("/v(\\d+\\.\\d+\\.\\d+)/SHA256SUMS$"));
        // Not the parsed LocationHeader, which Qt leaves empty for an address without a host.
        const auto match = folder.match(QUrl::fromEncoded(reply->rawHeader("Location")).path());
        if (reply->error() != QNetworkReply::NoError || !match.hasMatch()) return offline();
        const QString version = match.captured(1);
        if (m_before == Ready && !newer(version, m_known)) {
            checked();
            return setState(Ready, m_known);
        }
        if (!newer(version, m_installed)) {
            checked();
            return setState(m_asked ? Current : Idle, {});
        }
        read('v' + version + QStringLiteral("/SHA256SUMS"), [this, version](const QByteArray& checksums) {
            read('v' + version + QStringLiteral("/SHA256SUMS.sig"), [this, version, checksums](const QByteArray& signature) {
                m_version = version;
                if (!m_installer->verify(checksums, signature)) return fail(QStringLiteral("its signature is not valid"));
                found(version, checksums);
            });
        });
    });
}

void Updater::found(const QString& version, const QByteArray& checksums) {
    m_checksums = checksums;
    // The name in the signed list ties it to this version.
    if (checksum(m_installer->package(version)).isEmpty()) return fail(QStringLiteral("it has no file for this system"));
    if (m_settings.automaticUpdates() && m_installer->writable()) {
        if (!m_asked && m_settings.failedUpdate() == version) return fail(QStringLiteral("it failed before"));
        return installFound();
    }
    checked();
    setState(Available, version);
}

void Updater::install() {
    if (m_state != Available || !m_installer->writable()) return;
    m_asked = true;
    m_before = Available;
    m_known = m_version;
    installFound();
}

void Updater::installFound() {
    // Another Rill, with another library, is installing. It may be done by the next check.
    QDir().mkpath(QFileInfo(m_installer->lockFile()).absolutePath());
    if (!m_lock.tryLock()) return settle(m_before, m_known);
    setState(Downloading, m_version);
    run([installer = m_installer, version = m_version] { return installer->has(version) ? version : QString(); },
        [this](const QString& there) {
            if (!there.isEmpty()) {
                checked();
                return settle(Ready, m_version);
            }
            download(!checksum(m_installer->patch(m_version)).isEmpty());
        });
}

void Updater::download(bool isPatch) {
    const QString name = isPatch ? m_installer->patch(m_version) : m_installer->package(m_version);
    auto file = std::make_shared<QFile>(m_installer->downloadPath());
    auto hash = std::make_shared<QCryptographicHash>(QCryptographicHash::Sha256);
    if (!QDir().mkpath(QFileInfo(*file).absolutePath()) || !file->open(QIODevice::WriteOnly | QIODevice::Truncate))
        return fail(file->errorString());
    QNetworkReply* reply = get('v' + m_version + '/' + name);
    const auto save = [reply, file, hash] {
        const QByteArray bytes = reply->readAll();
        hash->addData(bytes);
        if (file->write(bytes) != bytes.size() || file->size() > MostPackage) reply->abort();
    };
    connect(reply, &QNetworkReply::readyRead, this, save);
    connect(reply, &QNetworkReply::finished, this, [this, reply, file, hash, save, name, isPatch] {
        const bool complete = reply->error() == QNetworkReply::NoError;
        if (complete) save();
        const bool written = file->error() == QFile::NoError && file->flush();
        file->close();
        const bool tooLarge = file->size() > MostPackage;
        const auto failed = [this, file, isPatch](const QString& error) {
            file->remove();
            if (!isPatch) {
                m_settings.setFailedUpdate(m_version);
                return fail(error);
            }
            qCInfo(lcUpdate).noquote() << "Downloading all of Rill" << m_version << "because the patch failed:" << error;
            download(false);
        };
        if (!written) return failed(file->errorString());
        if (!complete && !m_asked && !m_settings.automaticUpdates()) {
            file->remove();
            return settle(m_before, m_known);
        }
        if (tooLarge) return failed(QStringLiteral("the download is too large"));
        if (!complete && !isPatch) {
            qCInfo(lcUpdate).noquote() << "Rill" << m_version << "did not arrive:" << reply->errorString();
            file->remove();
            if (m_timer.isActive()) m_timer.start(Hour);    // not all of it every quarter of an hour
            return offline();
        }
        if (!complete) return failed(reply->errorString());
        if (hash->result().toHex() != checksum(name)) return failed(QStringLiteral("the download is damaged"));
        run([installer = m_installer, path = file->fileName(), isPatch, version = m_version,
             sha256 = checksum(m_installer->package(m_version))] { return installer->install(path, isPatch, version, sha256); },
            [this, failed](const QString& error) {
                if (!error.isEmpty()) return failed(error);
                checked();
                settle(Ready, m_version);
            });
    });
}

void Updater::restart() {
    if (m_state != Ready || m_restarting) return;
    m_asked = true;
    m_restarting = true;
    emit changed();
    resume();
}

void Updater::resume() {
    if (!m_restarting || m_busy()) return;
    if (m_installer->reopen(m_arguments)) return QCoreApplication::quit();
    m_restarting = false;
    fail(QStringLiteral("Rill cannot start again by itself"));
}

void Updater::openDownloads() { QDesktopServices::openUrl(QUrl(m_address + '/')); }

QNetworkReply* Updater::get(const QString& path, bool follow) {
    QNetworkRequest request(QUrl(m_address + '/' + path));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, int(follow ? QNetworkRequest::NoLessSafeRedirectPolicy
                                                                              : QNetworkRequest::ManualRedirectPolicy));
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setTransferTimeout(60000);       // without any progress
    m_reply = m_nam.get(request);
    connect(m_reply, &QNetworkReply::finished, m_reply, &QObject::deleteLater);
    return m_reply;
}

void Updater::read(const QString& path, std::function<void(QByteArray)> done) {
    QNetworkReply* reply = get(path);
    connect(reply, &QNetworkReply::downloadProgress, this, [reply](qint64 received) { if (received > MostText) reply->abort(); });
    connect(reply, &QNetworkReply::finished, this, [this, reply, done = std::move(done)] {
        if (reply->error() != QNetworkReply::NoError) return offline();
        done(reply->readAll());
    });
}

void Updater::run(std::function<QString()> work, std::function<void(QString)> done) {
    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [watcher, done = std::move(done)] {
        watcher->deleteLater();
        done(watcher->result());
    });
    watcher->setFuture(QtConcurrent::run(std::move(work)));
}

void Updater::checked() { m_settings.setLastUpdateCheck(now()); }

// Tried again at the next tick, not only the next day.
void Updater::offline() {
    if (m_asked && m_before == Idle) return settle(Offline, {});
    settle(m_before, m_known);
}

void Updater::fail(const QString& error) {
    qCWarning(lcUpdate).noquote() << "Cannot install Rill" << m_version << "-" << error;
    checked();
    if (m_before == Ready && m_state != Ready) return settle(Ready, m_known);
    settle(Failed, m_version);
}

void Updater::settle(State state, const QString& version) {
    m_lock.unlock();
    setState(state, version);
}

QString Updater::status() const {
    return QString::fromLatin1(QMetaEnum::fromType<State>().valueToKey(m_state)).toLower();
}

void Updater::setState(State state, const QString& version) {
    m_state = state;
    m_version = version;
    emit changed();
}

QByteArray Updater::checksum(const QString& name) const {
    for (const QByteArray& line : m_checksums.split('\n'))
        if (line.size() > 66 && line.mid(64, 2) == "  " && line.mid(66) == name.toUtf8()) return line.first(64);
    return {};
}
