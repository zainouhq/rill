#pragma once
#include <QString>
#ifdef Q_OS_WIN
#include <QFile>
#endif

class SingleInstance;

// Keep this alive until the SQLite connection and its journal cleanup have
// finished. Hard links have one file ID but different "-wal" file names.
class LibraryPath {
public:
#ifdef Q_OS_WIN
    explicit LibraryPath(const QString& path, const SingleInstance* writer = nullptr, const QString& requested = {});
    ~LibraryPath();
    static void setRootForTesting(const QString& path);
#else
    explicit LibraryPath(const QString& path, const SingleInstance* = nullptr, const QString& = {}) : m_path(path) {}
#endif
    QString path() const { return m_path; }
    QString errorString() const { return m_error; }

private:
#ifdef Q_OS_WIN
    QFile m_database, m_record;
#endif
    QString m_path, m_error;
};
