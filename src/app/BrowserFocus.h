#pragma once
#include <QDirIterator>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <algorithm>
#include <functional>

// Gives Rill the keyboard back after B on Hyprland, where a browser that opens a link takes it. Create it just before
// the link goes out; it stops by itself, and deleting it stops it at once.
//
// Hyprland says which window is active, not who made it so. The active window is taken for the browser's doing if its
// application opens web links and it is either new since B was pressed, or became active right after B, as the window of
// a running browser does. The new window may ask again for each link that waited for the browser to start. Anything
// else is taken for the person having moved on, and ends the wait for good.
// These look the same to Rill, and Rill takes the keyboard back:
// - the person goes to an open browser window right after B, or to the new one while another link may still arrive;
// - the person opens a new browser window themselves while Rill still waits;
// - the person goes elsewhere and the browser's new window takes the focus from there between two checks.
class BrowserFocus : public QObject {
public:
    // `earlier`: the links that already wait for the browser to start.
    BrowserFocus(const QString& hyprctl, int earlier) : m_hyprctl(hyprctl), m_earlier(earlier) {
        m_time.start();
        ask({"-j", "clients"}, [this](int code, const QByteArray& reply) {
            const QJsonArray windows = QJsonDocument::fromJson(reply).array();
            if (code != 0 || windows.isEmpty()) return;
            for (const auto& w : windows) m_known << w.toObject()["address"].toString();
            check();
        });
    }
    int waitingLinks() const { return m_waiting && m_time.elapsed() < m_giveUpMs ? m_earlier + 1 : 0; }

private:
    static constexpr int kCheckEveryMs = 100, kGiveUpMs = 6000;
    static constexpr int kTakeBackMs = 300;       // not before the browser is done asking for the focus
    static constexpr int kRunningChecks = 5;      // about 0.45 s: a running Chromium asks after 0.1 to 0.35 s
    static constexpr int kMoreWindowsMs = 1000;   // a restored session can bring several windows, one after the other
    static constexpr int kHangMs = 1000;

    // `done` gets the exit code, or -1 if hyprctl crashed or had to be stopped.
    void ask(const QStringList& args, std::function<void(int, const QByteArray&)> done) {
        auto* p = new QProcess(this);
        connect(p, &QProcess::finished, this, [p, done](int code, QProcess::ExitStatus status) {
            p->deleteLater();
            done(status == QProcess::NormalExit ? code : -1, p->readAllStandardOutput());
        });
        QTimer::singleShot(kHangMs, p, &QProcess::kill);
        p->start(m_hyprctl, args);
    }
    void check() {
        ++m_checks;
        ask({"-j", "activewindow"}, [this](int code, const QByteArray& reply) {
            const QJsonObject window = QJsonDocument::fromJson(reply).object();   // empty on an empty workspace
            const QString address = window["address"].toString(), windowClass = window["class"].toString();
            if (code != 0 || address.isEmpty() || windowClass.isEmpty()) return;
            if (windowClass == QLatin1String("rill")) return checkAgain();
            const bool isNew = !m_known.contains(address);
            const bool running = !isNew && m_waiting && m_checks <= kRunningChecks;
            const bool anotherLink = !isNew && !m_waiting && m_earlier > 0;
            if (!(isNew || running || anotherLink) || !opensWebLinks(windowClass)) return;
            if (m_time.elapsed() < kTakeBackMs) return checkAgain();
            if (anotherLink) --m_earlier;
            m_waiting = false;
            m_known << address;
            m_giveUpMs = running ? 0 : std::min<qint64>(m_giveUpMs, m_time.elapsed() + kMoreWindowsMs);
            focusRill();
        });
    }
    void checkAgain() {
        if (m_time.elapsed() < m_giveUpMs) QTimer::singleShot(kCheckEveryMs, this, [this] { check(); });
    }
    void focusRill() {
        // Hyprland 0.56 reads a dispatch as Lua and rejects the classic `focuswindow class:rill`;
        // older versions reject the Lua form with a non-zero exit, so fall back to the classic one.
        ask({"dispatch", R"(hl.dsp.focus({ window = "class:^(rill)$" }))"}, [this](int code, const QByteArray&) {
            if (code <= 0) return code == 0 ? checkAgain() : void();
            ask({"dispatch", "focuswindow", "class:rill"}, [this](int classic, const QByteArray&) { if (classic == 0) checkAgain(); });
        });
    }
    // Whether the window belongs to an installed application that opens web links. Not only the default one: that
    // entry can be a script that starts another browser, as on Omarchy.
    static bool opensWebLinks(const QString& windowClass) {
        const QRegularExpression declared("^StartupWMClass=" + QRegularExpression::escape(windowClass) + "\\s*$",
                                          QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
        for (const QString& dir : QStandardPaths::standardLocations(QStandardPaths::ApplicationsLocation)) {
            QDirIterator entries(dir, {"*.desktop"}, QDir::Files, QDirIterator::Subdirectories);
            while (entries.hasNext()) {
                QFile entry(entries.next());
                if (!entry.open(QIODevice::ReadOnly)) continue;
                const QString text = QString::fromUtf8(entry.readAll());
                if (!text.contains(QLatin1String("x-scheme-handler/https"))) continue;
                if (entries.fileInfo().completeBaseName().compare(windowClass, Qt::CaseInsensitive) == 0 || text.contains(declared)) return true;
            }
        }
        return false;
    }

    const QString m_hyprctl;
    QElapsedTimer m_time;
    qint64 m_giveUpMs = kGiveUpMs;
    int m_checks = 0;
    int m_earlier;
    bool m_waiting = true;   // Rill has not taken the keyboard back yet
    QSet<QString> m_known;   // windows open when B was pressed, and new ones Rill has taken the keyboard back from
};
