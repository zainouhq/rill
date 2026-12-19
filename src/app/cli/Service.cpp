#include "Service.h"
#include "AppController.h"
#include "SingleInstance.h"
#include "sources/FeedDiscovery.h"
#include "store/Store.h"
#include "sync/SyncEngine.h"
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QPointer>

using namespace rill;

QJsonObject ScriptReply::toJson() const {
    QJsonObject json{{"exit", exit}, {"result", result}};
    if (!error.isEmpty()) json["error"] = error;
    if (!warnings.isEmpty()) json["warnings"] = QJsonArray::fromStringList(warnings);
    if (retry) json["retry"] = true;
    return json;
}

ScriptReply ScriptReply::fromJson(const QJsonObject& json) {
    ScriptReply reply;
    reply.exit = json.value("exit").toInt(1);
    reply.result = json.value("result").toObject();
    reply.error = json.value("error").toString();
    for (const auto& warning : json.value("warnings").toArray()) reply.warnings << warning.toString();
    reply.retry = json.value("retry").toBool();
    return reply;
}

struct ScriptService::Job {
    QJsonObject request;
    Done done;
    bool finished = false, cancelled = false;
    QList<std::function<void()>> onCancel, cleanup;
};

namespace {
constexpr int kMaxIds = 1000;

// A local row ID: a positive decimal string, as the read-only commands print them.
bool positive(const QJsonValue& value, qint64& out) {
    if (!value.isString()) return false;
    bool ok = false;
    out = value.toString().toLongLong(&ok);
    return ok && out > 0 && QString::number(out) == value.toString();
}

bool optionalId(const QJsonObject& request, const QString& key, qint64& out) {
    out = 0;
    return !request.contains(key) || positive(request.value(key), out);
}

ScriptReply usage(const QString& message) { return {2, {}, message, {}}; }
ScriptReply failure(const QString& message) { return {1, {}, message, {}}; }
QString id(qint64 value) { return QString::number(value); }
bool remote(const AccountRecord& account) { return account.kind != "local" && account.kind != "readlater"; }
}

ScriptService::ScriptService(AppController& controller, Store& store, SyncEngine& engine, QNetworkAccessManager* nam,
                             QObject* parent)
    : QObject(parent), m_controller(controller), m_store(store), m_engine(engine), m_nam(nam) {
    // An import publishing on another thread owns the writer: start waiting requests once it lets go.
    connect(&m_store, &Store::importReleased, this, [this] {
        for (const auto& job : std::exchange(m_waiting, {})) if (!job->finished) start(job);
    });
}

ScriptService::~ScriptService() {
    for (const auto& job : m_jobs) {
        job->finished = true;
        for (const auto& clean : job->cleanup) clean();
    }
}

std::function<void()> ScriptService::run(const QJsonObject& request, Done done) {
    auto job = std::make_shared<Job>();
    job->request = request;
    job->done = std::move(done);
    m_jobs.append(job);
    if (m_store.publishingImport()) m_waiting.append(job);
    else start(job);
    return [self = QPointer(this), weak = std::weak_ptr(job)] {
        const auto job = weak.lock();
        if (!self || !job || job->finished) return;
        job->cancelled = true;
        for (const auto& cancel : job->onCancel) cancel();
        self->finish(job, failure("Cancelled."));
    };
}

void ScriptService::handOff() {
    ScriptReply reply = failure("The Rill that held the library exited before this request finished.");
    reply.retry = true;
    for (const auto& job : QList(m_jobs)) {
        if (job->finished) continue;
        job->cancelled = true;
        for (const auto& cancel : job->onCancel) cancel();
        finish(job, reply);
    }
}

void ScriptService::serve(SingleInstance& instance) {
    connect(&instance, &SingleInstance::requestReceived, this, [this](InstanceRequest* request) {
        // A request names its library: one that reached a primary with another library open is refused.
        const auto library = request->body().value("library").toString();
        if (!library.isEmpty() && library != SingleInstance::libraryIdentity(m_store.databasePath())) {
            request->finish(failure("The running Rill has another library open. The request was not applied.").toJson());
            return;
        }
        const auto cancel = run(request->body(), [request = QPointer(request)](const ScriptReply& reply) {
            if (request) request->finish(reply.toJson());
        });
        connect(request, &InstanceRequest::abandoned, this, cancel);
    });
}

void ScriptService::finish(const JobPtr& job, ScriptReply reply) {
    if (job->finished) return;
    job->finished = true;
    for (const auto& clean : job->cleanup) clean();
    m_jobs.removeOne(job);
    m_waiting.removeOne(job);
    job->done(reply);
    if (m_jobs.isEmpty()) emit idle();
}

void ScriptService::start(const JobPtr& job) {
    const auto command = job->request.value("command").toString();
    if (command == "read" || command == "unread") return flags(job, true, command == "read");
    if (command == "star" || command == "unstar") return flags(job, false, command == "star");
    if (command == "save") return save(job);
    if (command == "extract") return extract(job);
    if (command == "subscribe") return subscribe(job);
    if (command == "unsubscribe") return unsubscribe(job);
    if (command == "import") return import(job);
    if (command == "refresh" || command == "sync") return refresh(job, command == "sync");
    if (command == "open") return open(job);
    finish(job, usage("Unknown command."));
}

void ScriptService::flags(const JobPtr& job, bool readFlag, bool value) {
    const auto list = job->request.value("ids").toArray();
    if (list.isEmpty() || list.size() > kMaxIds) return finish(job, usage("Give 1 to 1000 article IDs."));
    QList<qint64> ids;
    for (const auto& item : list) {
        if (!positive(item, ids.emplace_back())) return finish(job, usage("Article IDs are positive integers."));
    }
    qint64 account = 0;
    if (!optionalId(job->request, "account", account)) return finish(job, usage("Account IDs are positive integers."));
    if (account && !m_store.account(account)) return finish(job, failure("No account with that ID."));
    const auto result = m_controller.setArticleFlags(ids, readFlag, value, account);
    finish(job, result.ok ? ScriptReply{0, {{"changed", result.value}}, {}, {}} : failure(result.error));
}

void ScriptService::open(const JobPtr& job) {
    qint64 article = 0;
    qint64 account = 0;
    if (!positive(job->request.value("article"), article) || !optionalId(job->request, "account", account))
        return finish(job, usage("Article and account IDs are positive integers."));
    if (!m_window) {   // a command-line Rill holds the library: its client opens the window once it exits
        ScriptReply reply = failure("A Rill command is still running.");
        reply.retry = true;
        return finish(job, reply);
    }
    const auto result = m_controller.openArticle(article, account);
    if (!result.ok) return finish(job, failure(result.error));
    // A compositor may keep focus where it is (Hyprland does at times): the caller can ask them to focus this process's window.
    const QJsonObject window{{"pid", QCoreApplication::applicationPid()}};
    finish(job, ScriptReply{0, {{"item", QJsonObject{{"id", id(article)}}}, {"window", window}}, {}, {}});
}

void ScriptService::save(const JobPtr& job) {
    const auto url = job->request.value("url").toString();
    if (url.trimmed().isEmpty()) return finish(job, usage("Give a web address to save."));
    m_controller.saveReadLater(url, [self = QPointer(this), job](Result<AppController::SavedLink> r) {
        if (!self) return;
        if (!r.ok) return self->finish(job, failure(r.error + '.'));
        // An earlier extracted copy survives a failed re-save: the article is still extracted.
        ScriptReply reply;
        const bool extracted = r.value.extracted || r.value.keptEarlier;
        reply.result = {{"item", QJsonObject{{"id", id(r.value.id)}, {"extracted", extracted}}}};
        if (!r.value.extracted)
            reply.warnings << (r.value.keptEarlier ? QStringLiteral("Kept the earlier copy: %1").arg(r.value.error)
                                                   : QStringLiteral("Saved the link only: %1").arg(r.value.error));
        self->finish(job, reply);
    });
}

void ScriptService::extract(const JobPtr& job) {
    qint64 article = 0;
    qint64 account = 0;
    if (!positive(job->request.value("article"), article) || !optionalId(job->request, "account", account))
        return finish(job, usage("Article and account IDs are positive integers."));
    if (account) {
        const auto a = m_store.article(article);
        const auto feed = a ? m_store.feed(a->feedId) : std::nullopt;
        if (!feed || feed->accountId != account) return finish(job, failure("No article with that ID in the selected accounts."));
    }
    m_controller.extractArticle(article, [self = QPointer(this), job, article](Result<Unit> r) {
        if (!self) return;
        self->finish(job, r.ok ? ScriptReply{0, {{"item", QJsonObject{{"id", id(article)}}}}, {}, {}} : failure(r.error));
    });
}

void ScriptService::subscribe(const JobPtr& job) {
    const auto url = job->request.value("url").toString();
    qint64 account = 0;
    if (url.trimmed().isEmpty()) return finish(job, usage("Give a feed address to subscribe to."));
    if (!optionalId(job->request, "account", account)) return finish(job, usage("Account IDs are positive integers."));
    if (!account) {
        const auto local = m_store.accountByKind("local");
        if (!local) return finish(job, failure("No local account."));
        account = local->id;
    }
    auto* discovery = new FeedDiscovery(m_nam, this);
    job->onCancel << [discovery] { discovery->cancel(); };
    job->cleanup << [discovery] { discovery->cancel(); discovery->deleteLater(); };
    const auto cancelled = [weak = std::weak_ptr(job)] {
        const auto job = weak.lock();
        return !job || job->cancelled;
    };
    m_controller.subscribeFeed(url, account, job->request.value("title").toString(), *discovery, cancelled,
                               [self = QPointer(this), job, account](Result<qint64> r) {
        if (!self) return;
        if (!r.ok) {
            const bool website = r.error.startsWith("That link is a website");
            return self->finish(job, failure(website ? r.error + " Run 'rill discover URL' and subscribe to one of its feeds." : r.error));
        }
        const QJsonValue feed = r.value ? QJsonValue(id(r.value)) : QJsonValue(QJsonValue::Null);
        // Something the server did differently, such as keeping its own title: on standard error.
        self->finish(job, {0, {{"item", QJsonObject{{"id", feed}, {"accountId", id(account)}}}}, {},
                           r.notice.isEmpty() ? QStringList() : QStringList{r.notice}});
    });
}

void ScriptService::unsubscribe(const JobPtr& job) {
    qint64 feed = 0;
    if (!positive(job->request.value("feed"), feed)) return finish(job, usage("Feed IDs are positive integers."));
    if (job->request.value("yes") != QJsonValue(true))
        return finish(job, usage("Unsubscribing deletes the feed's articles, including starred ones. Add --yes to confirm."));
    const auto cancelled = [weak = std::weak_ptr(job)] {
        const auto job = weak.lock();
        return !job || job->cancelled;
    };
    m_controller.unsubscribeFeed(feed, cancelled, [self = QPointer(this), job, feed](Result<Store::FeedCounts> r) {
        if (!self) return;
        if (!r.ok) return self->finish(job, failure(r.error));
        self->finish(job, {0, {{"item", QJsonObject{{"id", id(feed)}, {"articles", r.value.articles},
                                                    {"starred", r.value.starred}}}}, {}, {}});
    });
}

void ScriptService::import(const JobPtr& job) {
    const auto path = job->request.value("path").toString();
    // The window has its own working directory.
    if (path.isEmpty() || !QDir::isAbsolutePath(path)) return finish(job, usage("Give the OPML file as an absolute path."));
    QString error;
    const auto result = m_controller.importOpmlFile(path, &error);
    if (!result) return finish(job, failure("Cannot import: " + error));
    finish(job, {0, {{"imported", result->imported}, {"folders", result->folders}, {"skipped", result->skipped}}, {}, {}});
}

void ScriptService::refresh(const JobPtr& job, bool sync) {
    qint64 account = 0, feed = 0;
    if (!optionalId(job->request, "account", account) || !optionalId(job->request, "feed", feed))
        return finish(job, usage("Account and feed IDs are positive integers."));
    if (account && feed) return finish(job, usage("Choose an account or a feed, not both."));
    if (sync && feed) return finish(job, usage("Sync works on whole accounts."));
    QList<qint64> targets;
    if (feed) {
        const auto f = m_store.feed(feed);
        const auto owner = f ? m_store.account(f->accountId) : std::nullopt;
        if (!owner) return finish(job, failure("No feed with that ID."));
        if (owner->kind == "readlater") return finish(job, failure("Read Later has no feeds to refresh."));
        targets << owner->id;
    } else if (account) {
        const auto a = m_store.account(account);
        if (!a) return finish(job, failure("No account with that ID."));
        if (a->kind == "readlater") return finish(job, failure("Read Later has no feeds to refresh."));
        if (sync && !remote(*a)) return finish(job, failure(QStringLiteral("Account %1 does not sync with a server.").arg(account)));
        targets << account;
    } else {
        for (const auto& a : m_store.accounts())
            if (a.kind != "readlater" && (!sync || remote(a))) targets << a.id;
    }
    const auto report = [this, job, targets, sync, feed](const QHash<qint64, QString>& outcome) {
        QJsonArray accounts;
        QStringList errors;
        int pending = 0;
        for (const auto target : targets) {
            if (sync) pending += int(m_store.pendingActions(target).size());
            if (!outcome.contains(target)) continue;   // no provider: nothing ran
            const auto error = outcome.value(target);
            accounts << QJsonObject{{"id", id(target)}, {"ok", error.isEmpty()}};
            if (error.isEmpty()) continue;
            const auto a = m_store.account(target);
            errors << QStringLiteral("Account %1 (%2): %3").arg(target).arg(a ? a->name : QString(), error);
        }
        if (feed) {
            const auto f = m_store.feed(feed);
            if (f && !f->lastError.isEmpty()) errors << QStringLiteral("Feed %1: %2").arg(feed).arg(f->lastError);
        }
        QJsonObject result{{"accounts", accounts}};
        if (sync) result["pending"] = pending;
        finish(job, {errors.isEmpty() ? 0 : 1, result, errors.join('\n'), {}});
    };
    if (targets.isEmpty()) return report({});
    // Each job reports its own end, so a refresh queued by the window or another command meanwhile
    // neither delays this answer nor decides its outcome.
    struct Progress { QHash<qint64, QString> outcome; int waiting = 0; };
    auto progress = std::make_shared<Progress>();
    progress->waiting = int(targets.size());
    const auto ended = [self = QPointer(this), job, progress, report](qint64 target) {
        return [self, job, progress, report, target](const std::optional<QString>& error) {
            if (error) progress->outcome.insert(target, *error);   // nullopt: no source, nothing ran
            if (--progress->waiting == 0 && self && !job->finished) report(progress->outcome);
        };
    };
    if (feed) return m_engine.refreshFeed(feed, ended(targets.first()));
    for (const auto target : targets) m_engine.refreshAccount(target, ended(target));
}
