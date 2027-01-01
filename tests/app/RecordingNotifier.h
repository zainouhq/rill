#pragma once
#include "Notifier.h"

// Remembers what would have been shown.
class RecordingNotifier final : public Notifier {
public:
    struct Shown { QString title, text; qint64 target = 0; };
    State now = State::Available;
    int asked = 0, opened = 0;
    QList<Shown> shown;
    State state() const override { return now; }
    void show(const QString& title, const QString& text, qint64 target) override { shown.append({title, text, target}); }
    void askPermission() override { ++asked; }
    void openSettings() override { ++opened; }
    void set(State state) { now = state; emit stateChanged(); }
};
