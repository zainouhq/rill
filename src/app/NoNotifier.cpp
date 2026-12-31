#include "Notifier.h"

// Rill shows no notifications on this system yet.
std::unique_ptr<Notifier> Notifier::create() { return nullptr; }
