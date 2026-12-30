#include "window_layout.h"

#include <QDataStream>
#include <QDockWidget>
#include <QEvent>
#include <QGuiApplication>
#include <QMainWindow>
#include <QScreen>
#include <QSettings>
#include <QTimer>
#include <QWindow>

#include <algorithm>

namespace opentm::tm_ui {

namespace {

// Qt 6.2 on X11 does not tell the window manager that a new window is maximized: it comes up in its
// normal size, whatever isMaximized() says. So open it that way, and maximize it when it is on the
// screen: a request before that is lost, or the title bar is missing from the normal size later.
class maximize_when_open : public QObject {
public:
    explicit maximize_when_open(QMainWindow& window) : QObject(&window), window_(window) {
        window.setWindowState(Qt::WindowNoState);
        window.installEventFilter(this);
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        auto* handle = window_.windowHandle();
        if (watched == &window_ && event->type() == QEvent::Show && handle) {
            window_.removeEventFilter(this);
            handle->installEventFilter(this);   // only this one hears of Expose
        } else if (watched == handle && (event->type() == QEvent::Expose || event->type() == QEvent::WindowStateChange)) {
            QTimer::singleShot(0, this, [this] { maximize(); });   // after the event itself is handled
        }
        return QObject::eventFilter(watched, event);
    }

private:
    void maximize() {
        auto* handle = window_.windowHandle();
        // it can count as minimized for a moment while it opens
        if (done_ || !handle || !handle->isExposed() || window_.isMinimized()) return;
        done_ = true;
        handle->removeEventFilter(this);
        window_.setWindowState(window_.windowState() | Qt::WindowMaximized);
        deleteLater();
    }

    QMainWindow& window_;
    bool         done_ = false;
};

} // namespace

QByteArray panes_onto_screens(QByteArray panes, const QStringList& names, const QList<QRect>& screens, QPoint instead) {
    // from QDockAreaLayoutInfo::saveState(): a marker, the name, the flags, and the geometry if it floats
    constexpr uchar widget_marker = 0xfb, floating = 0x02;
    for (const auto& name : names) {
        QByteArray start;
        {
            QDataStream out(&start, QIODevice::WriteOnly);
            out.setVersion(QDataStream::Qt_5_0);
            out << widget_marker << name;
        }
        const auto at = panes.indexOf(start);
        const auto flags = at + start.size(), position = flags + 1;
        if (name.isEmpty() || at < 0 || position + 8 > panes.size() || !(static_cast<uchar>(panes[flags]) & floating)) continue;

        qint32 x = 0, y = 0;
        QDataStream(panes.mid(position, 8)) >> x >> y;
        if (std::any_of(screens.cbegin(), screens.cend(), [&](const QRect& s) { return s.contains(x, y); })) continue;
        QByteArray moved;
        QDataStream(&moved, QIODevice::WriteOnly) << qint32(instead.x()) << qint32(instead.y());
        panes.replace(position, 8, moved);
    }
    return panes;
}

void window_layout::save(const QMainWindow& window) const {
    QSettings s;
    s.setValue(geometry_key, window.saveGeometry());
    s.setValue(panes_key, window.saveState(version));
}

bool window_layout::restore(QMainWindow& window) const {
    const QSettings s;
    window.restoreGeometry(s.value(geometry_key).toByteArray());   // first: the panes share this size
    if (window.isMaximized() && QGuiApplication::platformName() == QLatin1String("xcb")) new maximize_when_open(window);
    auto panes = s.value(panes_key).toByteArray();
    if (panes.isEmpty()) return true;

    // Qt 6.2 crashes if there are several screens and a floating pane was on none of them
    QStringList names;
    for (const auto* pane : window.findChildren<QDockWidget*>()) names << pane->objectName();
    QList<QRect> screens;
    for (const auto* screen : QGuiApplication::screens()) screens << screen->geometry();
    if (const auto* main = QGuiApplication::primaryScreen()) {
        panes = panes_onto_screens(panes, names, screens, main->availableGeometry().topLeft() + QPoint(40, 40));
    }
    return window.restoreState(panes, version);
}

} // namespace opentm::tm_ui
