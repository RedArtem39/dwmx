// SPDX-License-Identifier: GPL-2.0-or-later
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQuickWindow>

int main(int argc, char** argv) {
    QQuickWindow::setDefaultAlphaBuffer(true);   // before the first window
    QGuiApplication app(argc, argv);
    QQmlApplicationEngine engine;
    engine.loadFromModule("KawaseDemo", "Main");
    return engine.rootObjects().isEmpty() ? 1 : app.exec();
}
