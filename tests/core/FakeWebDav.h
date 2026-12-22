#pragma once
#include <QMap>
#include <optional>
#include "FakeHttpServer.h"

// A WebDAV server in memory, with the differences real servers show and the faults the sync protocol
// must survive as switches. Folders and files are keyed by their path below the location ("" is the
// location, "devices/dev-a/head.json" a file).
class FakeWebDav {
public:
    using Request = FakeHttpServer::Request;
    using Response = FakeHttpServer::Response;
    struct Node {
        bool folder = false;
        QByteArray data;
        qint64 version = 0;
        qint64 seconds = 0;
        bool operator==(const Node&) const = default;
    };
    enum class Etags { Strong, Weak, Missing, Seconds };      // Seconds: of time and size, as nginx does
    enum class Hrefs { Path, FullUrl, OtherHost, LowerCaseEscapes, EscapeEverything };

    explicit FakeWebDav(bool withLocation = true);
    explicit FakeWebDav(const QSslConfiguration& tls);
    QString endpoint() const { return http.baseUrl() + kRoot; }
    static inline const QString kRoot = QStringLiteral("/remote.php/dav/files/te%C3%A4ster%40home/Rill%20sync");

    FakeHttpServer http;
    QMap<QString, Node> nodes;
    QString username = "teäster@home";
    QByteArray password = "made up: påss";
    Etags etags = Etags::Strong;
    Hrefs hrefs = Hrefs::Path;
    bool honorsIfNoneMatch = true, honorsIfMatch = true;
    bool etagOnPut = true;
    // Before a request takes effect: an answer here replaces it. After: may change the answer.
    std::function<std::optional<Response>(const Request&, const QString& path)> before;
    std::function<void(const Request&, const QString& path, Response&)> after;

    void put(const QString& path, const QByteArray& data);             // with the folders above it
    QStringList names(const QString& folder) const;                    // directly in the folder
    // "PUT devices/dev-a/head.json" for every request since the last call.
    QStringList takeLog();

private:
    void init();
    Response answer(const Request& request);
    Response serve(const Request& request, const QString& path);
    QString etag(const Node& node) const;
    QByteArray entry(const QString& path, const Node& node) const;
    qint64 m_version = 0;
    QStringList m_log;
};
