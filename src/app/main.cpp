#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include "Version.h"

int main(int argc, char* argv[]) {
    QGuiApplication app(argc, argv);
    QCoreApplication::setApplicationName("rill");
    QCoreApplication::setApplicationVersion(rill::version());
    QQmlApplicationEngine engine;
    engine.loadFromModule("Rill", "Main");
    if (engine.rootObjects().isEmpty()) return 1;
    return app.exec();
}
