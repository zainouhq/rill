#pragma once
#include <QObject>
#include <QSettings>

class Settings : public QObject {
    Q_OBJECT
    Q_PROPERTY(int refreshIntervalMinutes READ refreshIntervalMinutes WRITE setRefreshIntervalMinutes NOTIFY changed)
    Q_PROPERTY(int retentionDays READ retentionDays WRITE setRetentionDays NOTIFY changed)
    Q_PROPERTY(QString readingFont READ readingFont WRITE setReadingFont NOTIFY changed)
    Q_PROPERTY(int readingFontSize READ readingFontSize WRITE setReadingFontSize NOTIFY changed)
    Q_PROPERTY(bool bionic READ bionic WRITE setBionic NOTIFY changed)
    Q_PROPERTY(bool reduceMotion READ reduceMotion WRITE setReduceMotion NOTIFY changed)
    Q_PROPERTY(int accountsWidth READ accountsWidth WRITE setAccountsWidth NOTIFY changed)
    Q_PROPERTY(int sidebarWidth READ sidebarWidth WRITE setSidebarWidth NOTIFY changed)
    Q_PROPERTY(int listWidth READ listWidth WRITE setListWidth NOTIFY changed)
    Q_PROPERTY(bool sidebarCollapsed READ sidebarCollapsed WRITE setSidebarCollapsed NOTIFY changed)
    Q_PROPERTY(bool accountsVisible READ accountsVisible WRITE setAccountsVisible NOTIFY changed)
    Q_PROPERTY(int startView READ startView WRITE setStartView NOTIFY changed)
public:
    explicit Settings(const QString& path, QObject* parent = nullptr);
    static QString defaultPath();
    QString path() const { return m_settings.fileName(); }

    int refreshIntervalMinutes() const { return get("sync/refreshIntervalMinutes", 15).toInt(); }
    void setRefreshIntervalMinutes(int v) { if (v == refreshIntervalMinutes()) return; set("sync/refreshIntervalMinutes", v); }
    int retentionDays() const { return get("sync/retentionDays", 30).toInt(); }
    void setRetentionDays(int v) { if (v == retentionDays()) return; set("sync/retentionDays", v); }
    QString readingFont() const { return get("reading/font", QString()).toString(); }
    void setReadingFont(const QString& v) { if (v == readingFont()) return; set("reading/font", v); }
    int readingFontSize() const { return get("reading/fontSize", 17).toInt(); }
    void setReadingFontSize(int v) { if (v == readingFontSize()) return; set("reading/fontSize", v); }
    bool bionic() const { return get("reading/bionic", false).toBool(); }
    void setBionic(bool v) { if (v == bionic()) return; set("reading/bionic", v); }
    bool reduceMotion() const { return get("ui/reduceMotion", false).toBool(); }
    void setReduceMotion(bool v) { if (v == reduceMotion()) return; set("ui/reduceMotion", v); }
    int accountsWidth() const { return get("ui/accountsWidth", 180).toInt(); }
    void setAccountsWidth(int v) { if (v == accountsWidth()) return; set("ui/accountsWidth", v); }
    int sidebarWidth() const { return get("ui/sidebarWidth", 240).toInt(); }
    void setSidebarWidth(int v) { if (v == sidebarWidth()) return; set("ui/sidebarWidth", v); }
    int listWidth() const { return get("ui/listWidth", 320).toInt(); }
    void setListWidth(int v) { if (v == listWidth()) return; set("ui/listWidth", v); }
    bool sidebarCollapsed() const { return get("ui/sidebarCollapsed", false).toBool(); }
    void setSidebarCollapsed(bool v) { if (v == sidebarCollapsed()) return; set("ui/sidebarCollapsed", v); }
    bool accountsVisible() const { return get("ui/accountsVisible", false).toBool(); }
    void setAccountsVisible(bool v) { if (v == accountsVisible()) return; set("ui/accountsVisible", v); }
    int startView() const { return get("ui/startView", 0).toInt(); }
    void setStartView(int v) { if (v == startView()) return; set("ui/startView", v); }

signals:
    void changed();

private:
    QVariant get(const char* key, const QVariant& fallback) const { return m_settings.value(QLatin1String(key), fallback); }
    void set(const char* key, const QVariant& value);
    void restrictPermissions();

    QSettings m_settings;
};
