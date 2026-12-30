#pragma once

#include <QByteArray>
#include <QList>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>

class QMainWindow;

namespace opentm::tm_ui {

// Size, position, maximized or not, and the panes of a window, kept in the settings of the program.
struct window_layout {
    QString geometry_key;
    QString panes_key;
    int     version = 0;   // of the panes; another one is not restored

    void save(const QMainWindow& window) const;
    bool restore(QMainWindow& window) const;   // false if there are panes, but they do not fit
};

// What QMainWindow::saveState() gave, with the floating panes of these names that are on none of the screens moved to
// "instead".
QByteArray panes_onto_screens(QByteArray panes, const QStringList& names, const QList<QRect>& screens, QPoint instead);

} // namespace opentm::tm_ui
