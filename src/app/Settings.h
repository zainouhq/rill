#pragma once
#include <QObject>
#include <QSettings>

class Settings : public QObject {
    Q_OBJECT
    Q_PROPERTY(int refreshIntervalMinutes READ refreshIntervalMinutes WRITE setRefreshIntervalMinutes NOTIFY changed)
    Q_PROPERTY(int retentionDays READ retentionDays WRITE setRetentionDays NOTIFY changed)
    Q_PROPERTY(QString readingStyle READ readingStyle WRITE setReadingStyle NOTIFY changed)
    Q_PROPERTY(QString readingFont READ readingFont WRITE setReadingFont NOTIFY changed)
    Q_PROPERTY(int readingFontSize READ readingFontSize WRITE setReadingFontSize NOTIFY changed)
    Q_PROPERTY(int readingLineHeight READ readingLineHeight WRITE setReadingLineHeight NOTIFY changed)
    Q_PROPERTY(int readingMeasure READ readingMeasure WRITE setReadingMeasure NOTIFY changed)
    Q_PROPERTY(bool readingTypographyIsDefault READ readingTypographyIsDefault NOTIFY changed)
    Q_PROPERTY(bool storyThumbnails READ storyThumbnails WRITE setStoryThumbnails NOTIFY changed)
    Q_PROPERTY(bool remoteImages READ remoteImages WRITE setRemoteImages NOTIFY changed)
    Q_PROPERTY(bool offlineImages READ offlineImages WRITE setOfflineImages NOTIFY changed)
    Q_PROPERTY(int offlineImageLimitMB READ offlineImageLimitMB WRITE setOfflineImageLimitMB NOTIFY changed)
    Q_PROPERTY(bool bionic READ bionic WRITE setBionic NOTIFY changed)
    Q_PROPERTY(bool reduceMotion READ reduceMotion WRITE setReduceMotion NOTIFY changed)
    Q_PROPERTY(bool automaticUpdates READ automaticUpdates WRITE setAutomaticUpdates NOTIFY changed)
    Q_PROPERTY(bool compactList READ compactList WRITE setCompactList NOTIFY changed)
    Q_PROPERTY(bool showHidden READ showHidden WRITE setShowHidden NOTIFY changed)
    Q_PROPERTY(bool notifications READ notifications WRITE setNotifications NOTIFY changed)
    Q_PROPERTY(int accountsWidth READ accountsWidth WRITE setAccountsWidth NOTIFY changed)
    Q_PROPERTY(int sidebarWidth READ sidebarWidth WRITE setSidebarWidth NOTIFY changed)
    Q_PROPERTY(int listWidth READ listWidth WRITE setListWidth NOTIFY changed)
    Q_PROPERTY(bool sidebarCollapsed READ sidebarCollapsed WRITE setSidebarCollapsed NOTIFY changed)
    // Read-only for QML: the mode changes through App.viewMode, which keeps the sidebar and list in step.
    Q_PROPERTY(int viewMode READ viewMode NOTIFY changed)
public:
    enum class ReadingDefaults { Editorial, Mac };
    explicit Settings(const QString& path, QObject* parent = nullptr,
                      ReadingDefaults defaults = ReadingDefaults::Editorial);
    static QString defaultPath();
    QString path() const { return m_settings.fileName(); }

    int refreshIntervalMinutes() const { return getInt(RefreshInterval); }
    void setRefreshIntervalMinutes(int v) { setInt(RefreshInterval, v); }
    int retentionDays() const { return getInt(RetentionDays); }
    void setRetentionDays(int v) { setInt(RetentionDays, v); }
    QString readingStyle() const;
    void setReadingStyle(const QString& v);
    QString readingFont() const { return get("reading/font", QString()).toString(); }
    void setReadingFont(const QString& v);
    int readingFontSize() const { return getInt(FontSize); }
    void setReadingFontSize(int v) { setInt(FontSize, v); }
    // Line spacing in percent of the article font size: reading/lineHeight=160 is 1.6.
    int readingLineHeight() const { return getInt(LineHeight); }
    void setReadingLineHeight(int v) { setInt(LineHeight, v); }
    // Column width in characters per line (60, 72 or 84), 0 for the classic 680 px column or -1 to
    // fill the pane. Any other value reads as the classic column, and setting one does nothing.
    int readingMeasure() const;
    void setReadingMeasure(int v);
    bool readingTypographyIsDefault() const;
    // Article style, font, size, line spacing and column width back to their defaults, as one change.
    Q_INVOKABLE void resetReadingTypography();
    bool storyThumbnails() const { return getBool("reading/storyThumbnails", false); }
    void setStoryThumbnails(bool v) { if (v != storyThumbnails()) set("reading/storyThumbnails", v); }
    bool remoteImages() const { return getBool("reading/remoteImages", true); }
    void setRemoteImages(bool v) { if (v != remoteImages()) set("reading/remoteImages", v); }
    // Keep copies of Read Later pages' images for offline reading (OfflineImageCache). Off unless
    // the file says a positive value, as for remoteImages.
    bool offlineImages() const { return getBool("reading/offlineImages", false); }
    void setOfflineImages(bool v) { if (v != offlineImages()) set("reading/offlineImages", v); }
    // The copies' storage limit in megabytes: 100, 250 (the default), 500 or 1000. Any other value
    // reads as the default, and setting one does nothing.
    int offlineImageLimitMB() const;
    void setOfflineImageLimitMB(int v);
    bool bionic() const { return get("reading/bionic", false).toBool(); }
    void setBionic(bool v) { if (v == bionic()) return; set("reading/bionic", v); }
    bool reduceMotion() const { return get("ui/reduceMotion", false).toBool(); }
    bool compactList() const { return getBool("ui/compactList", false); }
    void setCompactList(bool v) { if (v != compactList()) set("ui/compactList", v); }
    // List and count articles that rules hide, marked as hidden.
    bool showHidden() const { return get("filters/showHidden", false).toBool(); }
    void setShowHidden(bool v) { if (v == showHidden()) return; set("filters/showHidden", v); }
    // Off pauses every notification and leaves the rules that ask for them as they are.
    bool notifications() const { return getBool("notifications/show", true); }
    void setNotifications(bool v) { if (v != notifications()) set("notifications/show", v); }
    void setReduceMotion(bool v) { if (v == reduceMotion()) return; set("ui/reduceMotion", v); }
    // Only for copies that update themselves (Updater).
    bool automaticUpdates() const { return getBool("updates/automatic", true); }
    void setAutomaticUpdates(bool v) { if (v != automaticUpdates()) set("updates/automatic", v); }
    qint64 lastUpdateCheck() const { return get("updates/lastCheck", 0).toLongLong(); }   // seconds since the epoch
    void setLastUpdateCheck(qint64 v) { set("updates/lastCheck", v); }
    // The version that could not be installed, and when.
    QString failedUpdate() const { return get("updates/failed", QString()).toString(); }
    qint64 failedUpdateAt() const { return get("updates/failedAt", 0).toLongLong(); }
    void setFailedUpdate(const QString& v, qint64 at) { set("updates/failed", v); set("updates/failedAt", at); }
    // The version of the window that ran last (WhatsNew).
    QString lastVersion() const { return get("updates/lastVersion", QString()).toString(); }
    void setLastVersion(const QString& v) { set("updates/lastVersion", v); }
    int accountsWidth() const { return getInt(AccountsWidth); }
    void setAccountsWidth(int v) { setInt(AccountsWidth, v); }
    int sidebarWidth() const { return getInt(SidebarWidth); }
    void setSidebarWidth(int v) { setInt(SidebarWidth, v); }
    int listWidth() const { return getInt(ListWidth); }
    void setListWidth(int v) { setInt(ListWidth, v); }
    bool sidebarCollapsed() const { return get("ui/sidebarCollapsed", false).toBool(); }
    void setSidebarCollapsed(bool v) { if (v == sidebarCollapsed()) return; set("ui/sidebarCollapsed", v); }
    int viewMode() const { return getInt(ViewMode); }          // rill::ViewFilter: 0 All, 1 Unread, 2 Starred
    void setViewMode(int v) { setInt(ViewMode, v); }           // AppController::setViewMode only

signals:
    void changed();

private:
    // The file is hand-editable, so integers are clamped on read as well as on write.
    struct IntKey { const char* key; int fallback, min, max; };
    static constexpr IntKey RefreshInterval{"sync/refreshIntervalMinutes", 15, 0, 1440};   // 0 = manual only
    static constexpr IntKey RetentionDays{"sync/retentionDays", 30, 0, 3650};              // 0 = never prune
    static constexpr IntKey FontSize{"reading/fontSize", 17, 10, 40};
    static constexpr IntKey LineHeight{"reading/lineHeight", 160, 120, 200};
    static constexpr const char* MeasureKey = "reading/measure";
    static constexpr IntKey AccountsWidth{"ui/accountsWidth", 180, 140, 260};              // pane ranges: spec §13
    static constexpr IntKey SidebarWidth{"ui/sidebarWidth", 240, 180, 360};
    static constexpr IntKey ListWidth{"ui/listWidth", 320, 260, 480};
    static constexpr IntKey ViewMode{"ui/viewMode", 1, 0, 2};                              // the Starred / Unread / All switch
    void migrate();
    bool getBool(const char* key, bool fallback) const;
    int getInt(const IntKey& k) const;
    void setInt(const IntKey& k, int v);
    QVariant get(const char* key, const QVariant& fallback) const { return m_settings.value(QLatin1String(key), fallback); }
    void set(const char* key, const QVariant& value);
    void restrictPermissions();

    const ReadingDefaults m_defaults;
    QSettings m_settings;
};
