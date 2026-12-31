#pragma once
#include <QObject>
#include <functional>
#include <memory>
#include "Notifier.h"
#include "store/Store.h"

class Settings;

// Turns the articles that rules with Notify matched in one refresh into notifications: up to three
// one by one, more as one that sums them up.
class Announcements final : public QObject {
    Q_OBJECT
public:
    static constexpr int kOneByOne = 3;
    Announcements(const rill::Store& store, const Settings& settings, std::unique_ptr<Notifier> notifier,
                  std::function<bool()> windowActive, QObject* parent = nullptr);

    bool available() const { return m_notifier->available(); }
    void announce(const QList<rill::RuleNotice>& notices);

    // One line without control characters or the login of an address, cut to a length any service can show.
    static QString plainLine(const QString& text);

signals:
    void availableChanged();
    void articleChosen(qint64 id);
    void summaryChosen();

private:
    const rill::Store& m_store;
    const Settings& m_settings;
    std::unique_ptr<Notifier> m_notifier;
    std::function<bool()> m_windowActive;
};
