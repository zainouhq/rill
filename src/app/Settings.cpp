#include "Settings.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <algorithm>

Settings::Settings(const QString& path, QObject* parent)
    : QObject(parent), m_settings(path, QSettings::IniFormat) {
    QDir().mkpath(QFileInfo(path).absolutePath());
}

QString Settings::defaultPath() {
    return QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) + "/rill.conf";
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

void Settings::set(const char* key, const QVariant& value) {
    m_settings.setValue(QLatin1String(key), value);
    m_settings.sync();
    restrictPermissions();
    emit changed();
}

void Settings::restrictPermissions() {
    QFile::setPermissions(m_settings.fileName(), QFileDevice::ReadOwner | QFileDevice::WriteOwner);
}
