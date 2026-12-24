// Makes and tries the patches that a release offers, and checks what is published: scripts/update-patch.sh. Not part
// of the download.
#include "Patch.h"
#include "Signature.h"
#include <QCoreApplication>
#include <QFile>
#include <QTextStream>

namespace {
QByteArray read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QString verify(const QString& pem, const QString& file, const QString& signature) {
    QByteArray key;
    for (const QByteArray& line : read(pem).split('\n'))
        if (!line.startsWith("-----")) key += line;
    return isSigned(read(file), read(signature), key) ? QString() : QStringLiteral("not signed with this key: ") + file;
}
}

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments();
    const QString command = a.size() == 5 ? a[1] : QString();
    QString error;
    if (command == u"make") error = makePatch(a[2], a[3], a[4]);
    else if (command == u"apply") error = applyPatch(a[2], a[3], a[4]);
    else if (command == u"verify") error = verify(a[2], a[3], a[4]);
    else {
        QTextStream(stderr) << "Usage: rill-patch make OLD NEW PATCH\n       rill-patch apply OLD PATCH NEW\n"
                               "       rill-patch verify PUBLIC_KEY FILE SIGNATURE\n";
        return 2;
    }
    if (error.isEmpty()) return 0;
    QTextStream(stderr) << "rill-patch: " << error << '\n';
    return 1;
}
