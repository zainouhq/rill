#include "Settings.h"
#include "FilePermissions.h"
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <algorithm>

Settings::Settings(const QString& path, QObject* parent, ReadingDefaults defaults)
    : QObject(parent), m_defaults(defaults), m_settings(path, QSettings::IniFormat) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    migrate();
}

// "Open on" (ui/startView: 0 Unread, 1 Starred, 2 Read Later, 3 All) became the view mode, which
// is also what Rill opens in: Unread and Starred carry over, Read Later and All open on All. The
// accounts pane (ui/accountsVisible) stopped being remembered: it opens on Left from the sidebar.
void Settings::migrate() {
    const QString startView = QStringLiteral("ui/startView");
    const QString accountsVisible = QStringLiteral("ui/accountsVisible");
    if (!m_settings.contains(startView) && !m_settings.contains(accountsVisible)) return;
    bool ok = false;
    const int v = m_settings.value(startView).toInt(&ok);   // false when the key is absent
    if (ok && !m_settings.contains(QLatin1String(ViewMode.key)))
        m_settings.setValue(QLatin1String(ViewMode.key), v <= 0 ? 1 : v == 1 ? 2 : 0);
    m_settings.remove(startView);
    m_settings.remove(accountsVisible);
    m_settings.sync();
    restrictPermissions();
}

QString Settings::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + "/rill.conf";
}

bool Settings::getBool(const char* key, bool fallback) const {
    // QVariant::toBool treats even "off" as true. Require a positive value when present.
    const auto value = get(key, fallback).toString().trimmed().toLower();
    return value == u"true" || value == u"1" || value == u"yes" || value == u"on";
}

int Settings::getInt(const IntKey& k) const {
    bool ok = false;
    const int v = get(k.key, k.fallback).toInt(&ok);
    return ok ? std::clamp(v, k.min, k.max) : k.fallback;
}

void Settings::setInt(const IntKey& k, int v) {
    v = std::clamp(v, k.min, k.max);
    if (v != getInt(k)) set(k.key, v);
}

QString Settings::readingStyle() const {
    // Before presets, an explicitly empty family meant system sans. Keep that
    // fallback for saved families too, including when a font is unavailable.
    const auto style = get("reading/style", {});
    if ((!style.isValid() && (m_defaults == ReadingDefaults::Mac || m_settings.contains(QStringLiteral("reading/font")))) || style.toString() == u"classic")
        return QStringLiteral("classic");
    return QStringLiteral("editorial");
}

void Settings::setReadingStyle(const QString& v) {
    if ((v == u"editorial" || v == u"classic") && v != readingStyle()) set("reading/style", v);
}

void Settings::setReadingFont(const QString& v) {
    if (v == readingFont()) return;
    // Remember the current preset alongside a new override, even on first use.
    m_settings.setValue(QStringLiteral("reading/style"), readingStyle());
    set("reading/font", v);
}

namespace {
constexpr int kMeasures[] = {0, 60, 72, 84, -1};
bool offeredMeasure(int v) { return std::find(std::begin(kMeasures), std::end(kMeasures), v) != std::end(kMeasures); }
}

int Settings::readingMeasure() const {
    bool ok = false;
    const int v = get(MeasureKey, m_defaults == ReadingDefaults::Mac ? 60 : 0).toInt(&ok);
    return ok && offeredMeasure(v) ? v : 0;
}

void Settings::setReadingMeasure(int v) {
    if (offeredMeasure(v) && v != readingMeasure()) set(MeasureKey, v);
}

namespace {
constexpr int kOfflineLimits[] = {100, 250, 500, 1000};
bool offeredLimit(int v) { return std::find(std::begin(kOfflineLimits), std::end(kOfflineLimits), v) != std::end(kOfflineLimits); }
}

int Settings::offlineImageLimitMB() const {
    bool ok = false;
    const int v = get("reading/offlineImageLimit", 250).toInt(&ok);
    return ok && offeredLimit(v) ? v : 250;
}

void Settings::setOfflineImageLimitMB(int v) {
    if (offeredLimit(v) && v != offlineImageLimitMB()) set("reading/offlineImageLimit", v);
}

bool Settings::readingTypographyIsDefault() const {
    const bool mac = m_defaults == ReadingDefaults::Mac;
    return readingStyle() == (mac ? u"classic" : u"editorial") && readingFont().isEmpty() && readingFontSize() == FontSize.fallback
        && readingLineHeight() == LineHeight.fallback && readingMeasure() == (mac ? 60 : 0);
}

void Settings::resetReadingTypography() {
    if (readingTypographyIsDefault()) return;
    for (const char* key : {"reading/style", "reading/font", FontSize.key, LineHeight.key, MeasureKey}) m_settings.remove(QLatin1String(key));
    m_settings.sync();
    restrictPermissions();
    emit changed();
}

void Settings::set(const char* key, const QVariant& value) {
    m_settings.setValue(QLatin1String(key), value);
    m_settings.sync();
    restrictPermissions();
    emit changed();
}

void Settings::restrictPermissions() {
    rill::restrictToOwner(m_settings.fileName());
}
