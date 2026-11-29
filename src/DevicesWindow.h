#pragma once
// The Device Manager as a window of its own: it floats above the application's window (a tool window), opens from the Window menu, and
// keeps its place and size between launches. One instance; showing it again raises it.
#include <QWidget>

class DevicesWindow : public QWidget
{
public:
    // `content`: what the window shows (the devices, the DMX outputs). It is owned by the window
    DevicesWindow(QWidget *owner, QWidget *content);

    void openWindow(); // shown, raised, and focused

protected:
    void closeEvent(QCloseEvent *event) override; // hides, and keeps its geometry
};
