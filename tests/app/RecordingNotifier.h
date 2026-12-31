#pragma once
#include "Notifier.h"

// Remembers what would have been shown.
class RecordingNotifier final : public Notifier {
public:
    struct Shown { QString title, text; qint64 target = 0; };
    bool up = true;
    QList<Shown> shown;
    bool available() const override { return up; }
    void show(const QString& title, const QString& text, qint64 target) override { shown.append({title, text, target}); }
    void setUp(bool value) { up = value; emit availableChanged(); }
};
