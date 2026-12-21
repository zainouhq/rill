#include "ThemeProvider.h"
#include "Log.h"
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QSet>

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

QColor mix(const QColor& from, const QColor& to, qreal t) {
    return QColor::fromRgbF(from.redF() + (to.redF() - from.redF()) * t, from.greenF() + (to.greenF() - from.greenF()) * t,
                            from.blueF() + (to.blueF() - from.blueF()) * t);
}

// Omarchy themes generated from an alacritty palette have only accent, selection, background,
// foreground and color0..15: no mode and none of the shaded or named tokens. Start from the
// fallback palette for the theme's actual mode, derive what the palette implies, then apply every
// valid token the theme does define.
QHash<QString, QString> themeColors(const QHash<QString, QString>& toml, bool dark) {
    QHash<QString, QString> colors = dark ? kDarkFallback : kLightFallback;
    const QColor bg(toml.value("background")), fg(toml.value("foreground"));
    const QColor black(Qt::black), white(Qt::white);
    const auto set = [&colors](const char* token, const QColor& c) { colors[token] = c.name(); };
    // Sunken surfaces are darker in both modes; hover/selection fills move toward the text colour.
    set("dark_background", dark ? mix(bg, black, 0.25) : mix(bg, fg, 0.06));
    set("darker_background", dark ? mix(bg, black, 0.45) : mix(bg, fg, 0.12));
    set("lighter_background", mix(bg, fg, 0.1));
    set("muted", mix(bg, fg, 0.3));
    set("dark_foreground", mix(fg, bg, 0.4));
    set("light_foreground", mix(fg, white, 0.15));
    set("bright_foreground", mix(fg, dark ? white : black, 0.3));
    static const std::pair<const char*, const char*> kAnsi[] = {
        {"red", "color1"}, {"green", "color2"}, {"yellow", "color3"}, {"blue", "color4"}, {"magenta", "color5"}, {"cyan", "color6"},
    };
    for (const auto& [token, ansi] : kAnsi)
        if (QColor::isValidColorName(toml.value(ansi))) colors[token] = toml.value(ansi);
    // Bright black is usually a dimmed foreground, but some palettes (Solarized) use it for a base
    // tone that would out-contrast the foreground or vanish into the background.
    if (const QColor c8(toml.value("color8")); c8.isValid() && qGray(fg.rgb()) != qGray(bg.rgb())) {
        const qreal t = (qGray(c8.rgb()) - qGray(bg.rgb())) / qreal(qGray(fg.rgb()) - qGray(bg.rgb()));
        if (t > 0.25 && t < 1) set("dark_foreground", c8);
    }
    for (auto it = toml.cbegin(); it != toml.cend(); ++it) {
        if (it.key() == u"mode") continue;
        if (QColor::isValidColorName(it.value())) colors[it.key()] = it.value();
        else qCWarning(rillTheme) << "ignoring invalid colour" << it.key() << it.value();
    }
    colors["mode"] = dark ? "dark" : "light";
    return colors;
}

// Omarchy layers the user's shell.toml over the active theme. Only [font]
// controls desktop text size. Resetting it removes the key altogether.
int shellTextSize(const QString& path, int fallback) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return fallback;
    bool fontSection = false;
    while (!file.atEnd()) {
        const auto line = file.readLine().split('#').first().trimmed();
        if (line.startsWith('[')) fontSection = line == "[font]";
        if (!fontSection) continue;
        const auto parts = line.split('=');
        if (parts.size() != 2 || parts.first().trimmed() != "base-size") continue;
        const int size = parts.last().trimmed().toInt();
        return size >= 9 && size <= 20 ? size : fallback;
    }
    return fallback;
}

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
    : ThemeProvider(QDir::homePath() + "/.local/state/omarchy/current",
                    QDir::homePath() + "/.config", parent) {}

ThemeProvider::ThemeProvider(const QString& stateDir, QObject* parent)
    : ThemeProvider(stateDir, QString(), parent) {}

ThemeProvider::ThemeProvider(const QString& stateDir, const QString& configDir, QObject* parent)
    : QObject(parent), m_stateDir(stateDir), m_configDir(configDir) {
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
        if (line.startsWith(QChar(0xFEFF))) line = line.mid(1);
        if (line.isEmpty() || line.startsWith('#')) continue;
        const int eq = line.indexOf('=');
        if (eq < 0) continue;
        const QString key = line.left(eq).trimmed();
        QString value = line.mid(eq + 1).trimmed();
        if (value.startsWith('"') || value.startsWith('\'')) {
            // A basic or literal string, possibly followed by a comment: `accent = "#7aa2f7" # c`.
            const int close = value.indexOf(value.front(), 1);
            if (close < 0) continue;
            value = value.mid(1, close - 1);
        } else if (const int hash = value.indexOf(" #"); hash > 0) {
            value = value.left(hash).trimmed();
        }
        out[key] = value;
    }
    return out;
}

void ThemeProvider::setFallbackDark(bool dark) {
    if (m_fallbackDark == dark) return;
    m_fallbackDark = dark;
    if (!m_omarchy) { applyFallback(); emit changed(); }
}

void ThemeProvider::setFontResolver(std::function<QString(const QString&)> resolver) {
    m_fontResolver = std::move(resolver);
    m_fontFamily = m_fontResolver("monospace");
    m_systemFontFamily = m_fontResolver("sans-serif");
    emit changed();
}

void ThemeProvider::setReadingFontOverride(const QString& family) {
    if (family == m_readingOverride) return;    // called on every settings change; a restyle is costly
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
    const auto oldColors = m_colors;
    const auto oldName = m_themeName, oldMono = m_fontFamily, oldSans = m_systemFontFamily;
    const int oldSize = m_textSize;
    const bool wasOmarchy = m_omarchy;
    watchPaths();
    QFile file(m_stateDir + "/theme/colors.toml");
    if (file.open(QIODevice::ReadOnly)) {
        const auto parsed = parseColorsToml(QString::fromUtf8(file.readAll()));
        const QColor bg(parsed.value("background"));
        if (bg.isValid() && QColor::isValidColorName(parsed.value("foreground"))) {
            const QString mode = parsed.value("mode");
            m_dark = mode == u"dark" || (mode != u"light" && qGray(bg.rgb()) < 128);
            m_colors = themeColors(parsed, m_dark);
            m_omarchy = true;
            QFile nameFile(m_stateDir + "/theme.name");
            m_themeName = nameFile.open(QIODevice::ReadOnly) ? QString::fromUtf8(nameFile.readAll()).trimmed() : QString();
        } else {
            qCWarning(rillTheme) << "colors.toml has no valid background/foreground; using fallback";
            applyFallback();
        }
    } else {
        applyFallback();
    }
    m_fontFamily = m_fontResolver("monospace");
    m_systemFontFamily = m_fontResolver("sans-serif");
    m_textSize = shellTextSize(m_stateDir + "/theme/shell.toml", 12);
    if (!m_configDir.isEmpty()) m_textSize = shellTextSize(m_configDir + "/omarchy/shell.toml", m_textSize);
    if (wasOmarchy != m_omarchy || oldName != m_themeName || oldColors != m_colors ||
        oldMono != m_fontFamily || oldSans != m_systemFontFamily || oldSize != m_textSize)
        emit changed();
}

void ThemeProvider::scheduleReload() {
    m_debounce.start();
}

void ThemeProvider::watchPaths() {
    const QStringList current = m_watcher.files() + m_watcher.directories();
    if (!current.isEmpty()) m_watcher.removePaths(current);
    // Watch files for in-place writes and their parents for atomic replacements.
    // If Omarchy hasn't created the tree yet, follow it from the closest ancestor.
    QStringList files{m_stateDir + "/theme/colors.toml", m_stateDir + "/theme/shell.toml", m_stateDir + "/theme.name"};
    if (!m_configDir.isEmpty()) files << m_configDir + "/omarchy/shell.toml" << m_configDir + "/fontconfig/fonts.conf";
    QSet<QString> paths;
    for (const auto& file : files) {
        if (QFile::exists(file)) paths.insert(file);
        QString dir = QFileInfo(file).absolutePath();
        while (!QDir(dir).exists()) dir = QFileInfo(dir).absolutePath();
        paths.insert(dir);
    }
    m_watcher.addPaths(paths.values());
}

QString ThemeProvider::resolveFont(const QString& alias) const {
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
    // Keep fontconfig aliases live on Omarchy. On macOS and Windows Qt knows
    // the native defaults even if a separate fontconfig installation is present.
    if (!QStandardPaths::findExecutable(QStringLiteral("fc-match")).isEmpty()) {
        QProcess p;
        p.start("fc-match", {alias, "-f", "%{family}"});
        if (!p.waitForFinished(1000)) return alias;
        const QString family = QString::fromUtf8(p.readAllStandardOutput()).split(',').value(0).trimmed();
        return family.isEmpty() ? alias : family;
    }
#endif
    // Without fontconfig Qt's font database answers instead: the UI's glyph icons need a Nerd
    // Font, so an installed one wins for the monospace face, else the system's fixed and UI fonts.
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) return alias;
    if (alias == QLatin1String("monospace")) {
        const QStringList families = QFontDatabase::families();
        for (const QString& preferred : {QStringLiteral("JetBrainsMono Nerd Font"), QStringLiteral("JetBrainsMono Nerd Font Mono")})
            if (families.contains(preferred)) return preferred;
        for (const QString& f : families) if (f.contains(QLatin1String("Nerd Font"), Qt::CaseInsensitive)) return f;
        return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    }
    if (alias == QLatin1String("sans-serif")) return QFontDatabase::systemFont(QFontDatabase::GeneralFont).family();
    return alias;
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
