#pragma once
#include <QObject>
#include <QVariantList>

class Settings;

// What changed in each version, from CHANGELOG.md, which is built in.
// A list of changes has a map {version, text} for each version, newest first. The text is Markdown.
class WhatsNew : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString version READ version CONSTANT)
    Q_PROPERTY(QVariantList all READ all CONSTANT)
    // Not empty from the first start of a newer version until seen().
    Q_PROPERTY(QVariantList sinceUpdate READ sinceUpdate NOTIFY sinceUpdateChanged)
public:
    explicit WhatsNew(QObject* parent = nullptr);
    WhatsNew(const QString& changelog, const QString& version, QObject* parent = nullptr);

    // The versions after `after` up to `upTo`. Without `after`, from the first one.
    static QVariantList between(const QString& changelog, const QString& after, const QString& upTo);

    QString version() const { return m_version; }
    QVariantList all() const { return between(m_changelog, {}, m_version); }
    QVariantList sinceUpdate() const { return m_sinceUpdate; }

    // For a library that did not exist before. Without a version noted yet, this is a first installation and no update.
    void newLibrary(Settings& settings) const;
    // The window of this version runs. If none is noted yet, it was 0.1.7 or older before.
    void start(Settings& settings);
    Q_INVOKABLE void seen();
    // Of a link in the changes, which may name a file of the project.
    Q_INVOKABLE QString address(const QString& link) const;

signals:
    void sinceUpdateChanged();

private:
    const QString m_changelog, m_version;
    QVariantList m_sinceUpdate;
};
