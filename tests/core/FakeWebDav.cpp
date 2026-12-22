#include "FakeWebDav.h"
#include <QDateTime>
#include <QUrl>

namespace {
QString parentOf(const QString& path) { return path.contains('/') ? path.left(path.lastIndexOf('/')) : QString(); }
FakeWebDav::Response status(int code) { FakeWebDav::Response r; r.status = code; return r; }
}

FakeWebDav::FakeWebDav(bool withLocation) {
    if (withLocation) nodes.insert("", {true, {}, 0});
    init();
}

FakeWebDav::FakeWebDav(const QSslConfiguration& tls) : http(tls) {
    nodes.insert("", {true, {}, 0});
    init();
}

void FakeWebDav::init() {
    http.keepAlive = true;
    http.fallback = [this](const Request& request) { return answer(request); };
}

QString FakeWebDav::etag(const Node& node) const {
    if (etags == Etags::Seconds) return QStringLiteral("\"%1-%2\"").arg(node.seconds, 0, 16).arg(node.data.size(), 0, 16);
    const auto value = QStringLiteral("\"v%1\"").arg(node.version);
    return etags == Etags::Missing ? QString() : etags == Etags::Weak ? "W/" + value : value;
}

FakeWebDav::Response FakeWebDav::answer(const Request& request) {
    const QString root = QUrl::fromPercentEncoding(kRoot.toUtf8());
    QString path = QUrl::fromPercentEncoding(request.path.toUtf8());
    while (path.endsWith('/')) path.chop(1);
    const bool inside = path == root || path.startsWith(root + '/');
    path = inside ? path.mid(root.size() + 1) : "outside:" + path;
    m_log << request.method + ' ' + path;
    if (before)
        if (auto replaced = before(request, path)) return *replaced;
    Response response = inside ? serve(request, path) : status(404);
    if (after) after(request, path, response);
    return response;
}

FakeWebDav::Response FakeWebDav::serve(const Request& request, const QString& path) {
    if (request.headers.value("authorization") != "Basic " + QString::fromLatin1((username.toUtf8() + ':' + password).toBase64())) {
        auto r = status(401);
        r.headers.insert("WWW-Authenticate", "Basic realm=\"fake\"");
        return r;
    }
    const auto node = nodes.constFind(path);
    const bool exists = node != nodes.cend();
    const QString condition = request.headers.value("if-match"), noneMatch = request.headers.value("if-none-match");
    if (request.method == "PROPFIND") {
        if (!exists) return status(404);
        QByteArray body = "<?xml version=\"1.0\"?>\n<d:multistatus xmlns:d=\"DAV:\" xmlns:oc=\"http://owncloud.org/ns\">" + entry(path, *node);
        if (request.headers.value("depth") == "1")
            for (auto it = nodes.cbegin(); it != nodes.cend(); ++it)
                if (!it.key().isEmpty() && it.key() != path && parentOf(it.key()) == path) body += entry(it.key(), *it);
        auto r = status(207);
        r.body = body + "</d:multistatus>";
        r.headers.insert("Content-Type", "application/xml; charset=utf-8");
        return r;
    }
    if (request.method == "GET") {
        if (!exists) return status(404);
        if (node->folder) return status(405);
        const auto tag = etag(*node);
        auto r = status(200);
        if (!tag.isEmpty()) r.headers.insert("ETag", tag);
        if (!noneMatch.isEmpty() && noneMatch == tag) { r.status = 304; return r; }
        r.body = node->data;
        return r;
    }
    if (request.method == "PUT") {
        if (exists && node->folder) return status(405);
        if (!nodes.value(parentOf(path)).folder) return status(409);
        if (honorsIfNoneMatch && noneMatch == "*" && exists) return status(412);
        if (honorsIfMatch && !condition.isEmpty() && (!exists || condition != etag(*node) || condition.startsWith("W/"))) return status(412);
        nodes.insert(path, {false, request.body, ++m_version, QDateTime::currentSecsSinceEpoch()});
        auto r = status(exists ? 204 : 201);
        if (etagOnPut && etags != Etags::Missing) r.headers.insert("ETag", etag(nodes.value(path)));
        return r;
    }
    if (request.method == "DELETE") {
        if (!exists) return status(404);
        for (auto it = nodes.begin(); it != nodes.end();) it = path.isEmpty() || it.key() == path || it.key().startsWith(path + '/') ? nodes.erase(it) : ++it;
        return status(204);
    }
    if (request.method == "MKCOL") {
        if (exists) return status(405);
        if (!path.isEmpty() && !nodes.value(parentOf(path)).folder) return status(409);
        nodes.insert(path, {true, {}, 0});
        return status(201);
    }
    return status(501);
}

QByteArray FakeWebDav::entry(const QString& path, const Node& node) const {
    QString href = kRoot + (path.isEmpty() ? QString() : '/' + path);
    if (node.folder) href += '/';
    if (hrefs == Hrefs::LowerCaseEscapes) href.replace("%C3%A4", "%c3%a4");
    if (hrefs == Hrefs::EscapeEverything) {
        QStringList parts = QUrl::fromPercentEncoding(href.toUtf8()).split('/');
        for (QString& part : parts) {
            QString escaped;
            for (const char c : part.toUtf8()) escaped += '%' + QString::fromLatin1(QByteArray(1, c).toHex());
            part = escaped;
        }
        href = parts.join('/');
    }
    if (hrefs == Hrefs::FullUrl) href.prepend(http.baseUrl());
    if (hrefs == Hrefs::OtherHost) href.prepend("https://internal.example:8443");
    const auto tag = etag(node);
    QByteArray out = "<d:response><d:href>" + href.toHtmlEscaped().toUtf8() + "</d:href><d:propstat><d:prop>";
    if (!node.folder && !tag.isEmpty()) out += "<d:getetag>" + tag.toHtmlEscaped().toUtf8() + "</d:getetag>";
    out += node.folder ? "<d:resourcetype><d:collection/></d:resourcetype>" : "<d:resourcetype/>";
    out += "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>";
    if (node.folder) out += "<d:propstat><d:prop><d:getetag/></d:prop><d:status>HTTP/1.1 404 Not Found</d:status></d:propstat>";
    return out + "</d:response>";
}

void FakeWebDav::put(const QString& path, const QByteArray& data) {
    for (QString folder = parentOf(path); !folder.isEmpty(); folder = parentOf(folder))
        if (!nodes.contains(folder)) nodes.insert(folder, {true, {}, 0});
    nodes.insert(path, {false, data, ++m_version});
}

QStringList FakeWebDav::names(const QString& folder) const {
    QStringList out;
    for (auto it = nodes.cbegin(); it != nodes.cend(); ++it)
        if (!it.key().isEmpty() && it.key() != folder && parentOf(it.key()) == folder) out << it.key().section('/', -1);
    return out;
}

QStringList FakeWebDav::takeLog() { return std::exchange(m_log, {}); }
