#pragma once
#include <QString>
#include <atomic>

// The difference between two versions of a file or of a folder such as Rill.app, compressed with the old
// version as the dictionary. Both functions return an error, or an empty string.
//
// A patch does not know which version it fits, and applying it to another one can produce rubbish: check the
// result's checksum or signature.
QString makePatch(const QString& from, const QString& to, const QString& patch);
QString applyPatch(const QString& from, const QString& patch, const QString& to, const std::atomic<bool>* cancelled = nullptr);
