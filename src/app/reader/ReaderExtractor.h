#pragma once
#include "AddressGuard.h"
#include <QList>
#include <QNetworkAccessManager>
#include <QUrl>
#include <functional>
#include <memory>

class QWebEngineProfile;

namespace rill {

struct ExtractResult {
    bool ok = false;
    QString title, byline, contentHtml, error;      // a page that only lacks a text still gives its title
    bool answered = false;                          // by a website, if only with an error; else it is gone or this computer offline
};

// The text of a YouTube video's page, from plain text. The mark tells it from what earlier versions kept of such
// a page, which could be YouTube's cookie notice.
QString videoText(const QString& text);
bool isVideoText(const QString& html);

// Fetches an article page and runs Readability on it in a hidden WebEngine page. Requests queue
// behind kMaxConcurrent running ones, not counting pages nobody asked for; `done` is always called later from the event loop, exactly
// once, and never after the extractor is destroyed.
class ReaderExtractor : public AddressGuard {
    Q_OBJECT
public:
    static constexpr int kMaxConcurrent = 2;
    static constexpr qint64 kMaxPageBytes = 5 * 1024 * 1024;

    explicit ReaderExtractor(QNetworkAccessManager* nam, QObject* parent = nullptr);
    ~ReaderExtractor() override;
    // Only http(s) URLs are fetched. A request for a URL already queued or in flight shares its result.
    virtual void extract(const QUrl& url, std::function<void(ExtractResult)> done);
    // For a page nobody here asked for: nothing is requested from this computer or its network, whatever
    // the link, its name or a redirect points to (see AddressGuard).
    virtual void extractPublic(const QUrl& url, std::function<void(ExtractResult)> done);
    virtual void extractFromHtml(const QString& html, const QUrl& baseUrl, std::function<void(ExtractResult)> done);
    // Bounds each phase (fetch, then parse); the transfer timeout alone misses a server that trickles.
    void setDeadline(int ms) { m_deadlineMs = ms; }

private:
    struct Job;
    using JobPtr = std::shared_ptr<Job>;

    void ensureProfile();
    void enqueue(const QUrl& url, bool publicOnly, std::function<void(ExtractResult)> done);
    void fetch(const JobPtr& job);
    void ifPublic(const JobPtr& job, const QUrl& url, std::function<void()> then);
    void pump();
    void start(const JobPtr& job);
    void parse(const JobPtr& job);
    void finish(JobPtr job, ExtractResult result);
    void release(Job& job);
    void failLater(std::function<void(ExtractResult)> done, const QString& error);

    QNetworkAccessManager* m_nam;
    QWebEngineProfile* m_profile = nullptr;
    QString m_readabilityJs;
    QList<JobPtr> m_jobs;                       // queued and running, oldest first
    int m_deadlineMs = 30000;
};

}
