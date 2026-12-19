#pragma once
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QStringList>
#include <functional>
#include <memory>

class AppController;
class SingleInstance;
class QNetworkAccessManager;
namespace rill { class Store; class SyncEngine; }

// The outcome of one command-line write request: the exit status (0 success, 1 operational failure, 2 usage
// error), the result for standard output and the diagnostics for standard error.
struct ScriptReply {
    int exit = 0;
    QJsonObject result;
    QString error;
    QStringList warnings;
    bool retry = false;   // not done: the process serving it is exiting, so ask again
    QJsonObject toJson() const;
    static ScriptReply fromJson(const QJsonObject& json);
};

// Runs command-line write requests (docs/cli.md) through the window's services, either inside the running
// window or in a command-line process that holds the library alone. A request is a JSON object with "command"
// and its arguments; IDs are decimal strings. "id" and "version" belong to the instance protocol, so the article
// to extract is "article". Requests wait while an import owns the writer.
class ScriptService : public QObject {
    Q_OBJECT
public:
    using Done = std::function<void(const ScriptReply&)>;
    ScriptService(AppController& controller, rill::Store& store, rill::SyncEngine& engine, QNetworkAccessManager* nam,
                  QObject* parent = nullptr);
    ~ScriptService() override;

    // done runs exactly once. The returned function cancels: work not yet committed is dropped and done
    // reports the cancellation at once. Work already sent to a server still completes.
    std::function<void()> run(const QJsonObject& request, Done done);
    bool isIdle() const { return m_jobs.isEmpty(); }
    // A window shows the requests that need one (open). Without it, such a request is handed back to its
    // client to ask again once a window holds the library.
    void setHasWindow(bool window) { m_window = window; }
    // A command-line primary is exiting: drop every unfinished request, telling its client to ask again.
    void handOff();
    // Answer the requests other processes send to this primary. A client that gives up cancels its request.
    void serve(SingleInstance& instance);

signals:
    void idle();

private:
    struct Job;
    using JobPtr = std::shared_ptr<Job>;
    void start(const JobPtr& job);
    void finish(const JobPtr& job, ScriptReply reply);
    void flags(const JobPtr& job, bool readFlag, bool value);
    void save(const JobPtr& job);
    void extract(const JobPtr& job);
    void subscribe(const JobPtr& job);
    void unsubscribe(const JobPtr& job);
    void import(const JobPtr& job);
    void refresh(const JobPtr& job, bool sync);
    void open(const JobPtr& job);

    AppController& m_controller;
    rill::Store& m_store;
    rill::SyncEngine& m_engine;
    QNetworkAccessManager* m_nam;
    bool m_window = false;
    QList<JobPtr> m_jobs, m_waiting;   // running, and waiting for an import to release the writer
};
