#pragma once
#include <QColor>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QTimer>
#include <functional>

namespace rill {

class ThemeProvider : public QObject {
    Q_OBJECT
    Q_PROPERTY(int textSize READ textSize NOTIFY changed)
    Q_PROPERTY(bool dark READ dark NOTIFY changed)
    Q_PROPERTY(bool omarchy READ omarchy NOTIFY changed)
    Q_PROPERTY(QString themeName READ themeName NOTIFY changed)
    Q_PROPERTY(QString fontFamily READ fontFamily NOTIFY changed)
    Q_PROPERTY(QString systemFontFamily READ systemFontFamily NOTIFY changed)
    Q_PROPERTY(QString readingFontFamily READ readingFontFamily NOTIFY changed)
    Q_PROPERTY(QColor accent READ accent NOTIFY changed)
    Q_PROPERTY(QColor selection READ selection NOTIFY changed)
    Q_PROPERTY(QColor muted READ muted NOTIFY changed)
    Q_PROPERTY(QColor background READ background NOTIFY changed)
    Q_PROPERTY(QColor darkBackground READ darkBackground NOTIFY changed)
    Q_PROPERTY(QColor darkerBackground READ darkerBackground NOTIFY changed)
    Q_PROPERTY(QColor lighterBackground READ lighterBackground NOTIFY changed)
    Q_PROPERTY(QColor foreground READ foreground NOTIFY changed)
    Q_PROPERTY(QColor darkForeground READ darkForeground NOTIFY changed)
    Q_PROPERTY(QColor lightForeground READ lightForeground NOTIFY changed)
    Q_PROPERTY(QColor brightForeground READ brightForeground NOTIFY changed)
    Q_PROPERTY(QColor red READ red NOTIFY changed)
    Q_PROPERTY(QColor yellow READ yellow NOTIFY changed)
    Q_PROPERTY(QColor orange READ orange NOTIFY changed)
    Q_PROPERTY(QColor green READ green NOTIFY changed)
    Q_PROPERTY(QColor cyan READ cyan NOTIFY changed)
    Q_PROPERTY(QColor blue READ blue NOTIFY changed)
    Q_PROPERTY(QColor magenta READ magenta NOTIFY changed)
    Q_PROPERTY(QColor brown READ brown NOTIFY changed)
public:
    explicit ThemeProvider(QObject* parent = nullptr);
    explicit ThemeProvider(const QString& stateDir, QObject* parent = nullptr);

    ThemeProvider(const QString& stateDir, const QString& configDir, QObject* parent = nullptr);

    static QHash<QString, QString> parseColorsToml(const QString& text);

    void setFallbackDark(bool dark);
    void setFontResolver(std::function<QString(const QString&)> resolver);
    void setReadingFontOverride(const QString& family);
    void reload();

    int textSize() const { return m_textSize; }
    bool dark() const { return m_dark; }
    bool omarchy() const { return m_omarchy; }
    QString themeName() const { return m_themeName; }
    QString fontFamily() const { return m_fontFamily; }
    QString systemFontFamily() const { return m_systemFontFamily; }
    QString readingFontFamily() const { return m_readingOverride.isEmpty() ? m_systemFontFamily : m_readingOverride; }

    Q_INVOKABLE QColor color(const QString& token) const;
    Q_INVOKABLE QColor withAlpha(const QColor& c, qreal alpha) const;

    QColor accent() const { return color("accent"); }
    QColor selection() const { return color("selection"); }
    QColor muted() const { return color("muted"); }
    QColor background() const { return color("background"); }
    QColor darkBackground() const { return color("dark_background"); }
    QColor darkerBackground() const { return color("darker_background"); }
    QColor lighterBackground() const { return color("lighter_background"); }
    QColor foreground() const { return color("foreground"); }
    QColor darkForeground() const { return color("dark_foreground"); }
    QColor lightForeground() const { return color("light_foreground"); }
    QColor brightForeground() const { return color("bright_foreground"); }
    QColor red() const { return color("red"); }
    QColor yellow() const { return color("yellow"); }
    QColor orange() const { return color("orange"); }
    QColor green() const { return color("green"); }
    QColor cyan() const { return color("cyan"); }
    QColor blue() const { return color("blue"); }
    QColor magenta() const { return color("magenta"); }
    QColor brown() const { return color("brown"); }

signals:
    void changed();

private:
    void init();
    void scheduleReload();
    void applyFallback();
    void watchPaths();
    QString resolveFont(const QString& alias) const;

    QString m_stateDir, m_configDir;
    int m_textSize = 12;
    QHash<QString, QString> m_colors;
    bool m_dark = true, m_fallbackDark = true, m_omarchy = false;
    QString m_themeName, m_fontFamily, m_systemFontFamily, m_readingOverride;
    std::function<QString(const QString&)> m_fontResolver;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
};

}
