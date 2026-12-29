#include "window_layout.h"

#include <QMainWindow>
#include <QSettings>

namespace opentm::tm_ui {

void window_layout::save(const QMainWindow& window) const {
    QSettings s;
    s.setValue(geometry_key, window.saveGeometry());
    s.setValue(panes_key, window.saveState(version));
}

bool window_layout::restore(QMainWindow& window) const {
    const QSettings s;
    window.restoreGeometry(s.value(geometry_key).toByteArray());   // first: the panes share this size
    const auto panes = s.value(panes_key).toByteArray();
    return panes.isEmpty() || window.restoreState(panes, version);
}

} // namespace opentm::tm_ui
