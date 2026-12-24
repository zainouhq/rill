// Makes and tries the patches that a release offers: scripts/update-patch.sh. Not part of the download.
#include "Patch.h"
#include <QCoreApplication>
#include <QTextStream>

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    const QStringList a = app.arguments();
    const bool make = a.value(1) == u"make";
    if (a.size() != 5 || (!make && a[1] != u"apply")) {
        QTextStream(stderr) << "Usage: rill-patch make OLD NEW PATCH\n       rill-patch apply OLD PATCH NEW\n";
        return 2;
    }
    const QString error = make ? makePatch(a[2], a[3], a[4]) : applyPatch(a[2], a[3], a[4]);
    if (error.isEmpty()) return 0;
    QTextStream(stderr) << "rill-patch: " << error << '\n';
    return 1;
}
