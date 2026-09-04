#include "ThemeProvider.h"
#include "Log.h"
#include <QDir>
#include <QFile>
#include <QProcess>

namespace rill {

namespace {

const QHash<QString, QString> kDarkFallback = {
    {"mode", "dark"}, {"accent", "#7aa2f7"}, {"selection", "#33467c"}, {"muted", "#565f89"},
    {"background", "#1e1e1e"}, {"dark_background", "#171717"}, {"darker_background", "#111111"}, {"lighter_background", "#2a2a2a"},
    {"foreground", "#d4d4d4"}, {"dark_foreground", "#8a8a8a"}, {"light_foreground", "#c0c0c0"}, {"bright_foreground", "#ffffff"},
    {"red", "#f7768e"}, {"yellow", "#e0af68"}, {"orange", "#ff9e64"}, {"green", "#9ece6a"},
    {"cyan", "#7dcfff"}, {"blue", "#7aa2f7"}, {"magenta", "#bb9af7"}, {"brown", "#8b6b4e"},
};

const QHash<QString, QString> kLightFallback = {
    {"mode", "light"}, {"accent", "#2e7de9"}, {"selection", "#d7e3ff"}, {"muted", "#a0a0a0"},
    {"background", "#fafafa"}, {"dark_background", "#f0f0f0"}, {"darker_background", "#e6e6e6"}, {"lighter_background", "#ffffff"},
    {"foreground", "#333333"}, {"dark_foreground", "#777777"}, {"light_foreground", "#555555"}, {"bright_foreground", "#000000"},
    {"red", "#d20f39"}, {"yellow", "#df8e1d"}, {"orange", "#fe640b"}, {"green", "#40a02b"},
    {"cyan", "#179299"}, {"blue", "#2e7de9"}, {"magenta", "#8839ef"}, {"brown", "#7b5b55"},
};

QString snakeCase(const QString& token) {
    QString out;
    for (const QChar ch : token) {
        if (ch.isUpper()) { out += '_'; out += ch.toLower(); }
        else out += ch;
    }
    return out;
}

}

ThemeProvider::ThemeProvider(QObject* parent)
    : ThemeProvider(QDir::homePath() + "/.local/state/omarchy/current", parent) {}

ThemeProvider::ThemeProvider(const QString& stateDir, QObject* parent)
    : QObject(parent), m_stateDir(stateDir) {
    init();
}

void ThemeProvider::init() {
    m_fontResolver = [this](const QString& alias) { return resolveFont(alias); };
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(50);
    connect(&m_debounce, &QTimer::timeout, this, &ThemeProvider::reload);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &ThemeProvider::scheduleReload);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &ThemeProvider::scheduleReload);
    reload();
}

QHash<QString, QString> ThemeProvider::parseColorsToml(const QString& text) {
    QHash<QString, QString> out;
    for (QString line : text.split('\n')) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;
        const int eq = line.indexOf('=');
        if (eq < 0) continue;
        const QString key = line.left(eq).trimmed();
        QString value = line.mid(eq + 1).trimmed();
        const int hash = value.indexOf(" #");
        if (hash > 0 && !value.startsWith('"')) value = value.left(hash).trimmed();
        if (value.size() >= 2 && value.startsWith('"') && value.endsWith('"')) value = value.mid(1, value.size() - 2);
        out[key] = value;
    }
    return out;
}

void ThemeProvider::setFallbackDark(bool dark) {
    m_fallbackDark = dark;
    if (!m_omarchy) { applyFallback(); emit changed(); }
}

void ThemeProvider::setFontResolver(std::function<QString(const QString&)> resolver) {
    m_fontResolver = std::move(resolver);
    m_fontFamily = m_fontResolver("monospace");
    m_readingFontFamily = m_fontResolver("sans-serif");
    emit changed();
}

void ThemeProvider::setReadingFontOverride(const QString& family) {
    m_readingOverride = family;
    emit changed();
}

void ThemeProvider::applyFallback() {
    m_colors = m_fallbackDark ? kDarkFallback : kLightFallback;
    m_dark = m_fallbackDark;
    m_omarchy = false;
    m_themeName.clear();
}

void ThemeProvider::reload() {
    QFile file(m_stateDir + "/theme/colors.toml");
    if (file.open(QIODevice::ReadOnly)) {
        const auto parsed = parseColorsToml(QString::fromUtf8(file.readAll()));
        if (parsed.contains("background") && parsed.contains("foreground")) {
            m_colors = kDarkFallback;              // any token a theme omits keeps a sane value
            for (auto it = parsed.cbegin(); it != parsed.cend(); ++it) m_colors[it.key()] = it.value();
            m_dark = m_colors.value("mode", "dark") != "light";
            m_omarchy = true;
            QFile nameFile(m_stateDir + "/theme.name");
            m_themeName = nameFile.open(QIODevice::ReadOnly) ? QString::fromUtf8(nameFile.readAll()).trimmed() : QString();
        } else {
            qCWarning(rillTheme) << "colors.toml missing background/foreground; using fallback";
            applyFallback();
        }
    } else {
        applyFallback();
    }
    m_fontFamily = m_fontResolver("monospace");
    m_readingFontFamily = m_fontResolver("sans-serif");
    watchPaths();
    emit changed();
}

void ThemeProvider::scheduleReload() {
    m_debounce.start();
}

void ThemeProvider::watchPaths() {
    const QStringList current = m_watcher.files() + m_watcher.directories();
    if (!current.isEmpty()) m_watcher.removePaths(current);
    for (const QString& p : {m_stateDir, m_stateDir + "/theme", m_stateDir + "/theme/colors.toml", m_stateDir + "/theme.name"})
        if (QFile::exists(p)) m_watcher.addPath(p);
}

QString ThemeProvider::resolveFont(const QString& alias) const {
    QProcess p;
    p.start("fc-match", {alias, "-f", "%{family}"});
    if (!p.waitForFinished(1000)) return alias;
    const QString family = QString::fromUtf8(p.readAllStandardOutput()).split(',').value(0).trimmed();
    return family.isEmpty() ? alias : family;
}

QColor ThemeProvider::color(const QString& token) const {
    const QString key = token.contains('_') ? token : snakeCase(token);
    const QString value = m_colors.value(key);
    if (value.isEmpty()) { qCWarning(rillTheme) << "unknown theme token" << token; return QColor("#ff00ff"); }
    return QColor(value);
}

QColor ThemeProvider::withAlpha(const QColor& c, qreal alpha) const {
    QColor out = c;
    out.setAlphaF(alpha);
    return out;
}

}
