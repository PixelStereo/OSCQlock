#include "DevicesWindow.h"

#include <QCloseEvent>
#include <QSettings>
#include <QVBoxLayout>

namespace {
const char *kGeometry = "devicesWindowGeometry";
}

DevicesWindow::DevicesWindow(QWidget *owner, QWidget *content) : QWidget(owner, Qt::Window | Qt::Tool)
{
    setWindowTitle(QStringLiteral("Device Manager"));
    setObjectName(QStringLiteral("deviceManagerWindow"));
    resize(1040, 680);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(10, 10, 10, 10);
    layout->addWidget(content);
    QSettings settings;
    restoreGeometry(settings.value(QLatin1String(kGeometry)).toByteArray());
}

void DevicesWindow::openWindow()
{
    show();
    raise();
    activateWindow();
}

void DevicesWindow::closeEvent(QCloseEvent *event)
{
    QSettings settings;
    settings.setValue(QLatin1String(kGeometry), saveGeometry());
    event->accept();
}
