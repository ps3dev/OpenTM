#include "qt_app.h"

#include <tm_ui/window_layout.h>

#include <catch2/catch_test_macros.hpp>

#include <QDockWidget>
#include <QGuiApplication>
#include <QMainWindow>
#include <QScreen>
#include <QSettings>

using namespace opentm::tm_ui;

namespace {

struct window : QMainWindow {
    QDockWidget *targets, *log, *tty;
    window() {
        resize(700, 500);
        setCentralWidget(new QWidget);
        targets = add("TargetsDock", Qt::LeftDockWidgetArea);
        log     = add("WireLogDock", Qt::BottomDockWidgetArea);
        tty     = add("ConsoleDock", Qt::BottomDockWidgetArea);
        show();
        QCoreApplication::processEvents();
    }
    QDockWidget* add(const char* name, Qt::DockWidgetArea area) {
        auto* d = new QDockWidget(QLatin1String(name), this);
        d->setObjectName(QLatin1String(name));
        d->setWidget(new QWidget);
        addDockWidget(area, d);
        return d;
    }
    void lift(QDockWidget* d, QPoint to) {
        d->setFloating(true);
        d->resize(200, 150);
        d->move(to);
        QCoreApplication::processEvents();
    }
};

const QStringList names{"TargetsDock", "WireLogDock", "ConsoleDock"};
const QList<QRect> two_screens{{0, 0, 800, 600}, {800, 0, 800, 600}};

} // namespace

TEST_CASE("floating panes that are on no screen are moved onto one", "[window_layout]") {
    ensure_app();
    window saved;
    saved.lift(saved.targets, {-500, -400});
    saved.lift(saved.tty, {120, 90});
    const auto panes = saved.saveState();
    const auto moved = panes_onto_screens(panes, names, two_screens, {40, 50});
    CHECK(moved.size() == panes.size());
    CHECK(moved != panes);

    window restored;
    REQUIRE(restored.restoreState(moved));
    CHECK(restored.targets->isFloating());
    CHECK(restored.targets->geometry().topLeft() == QPoint(40, 50));   // without the frame, as it is saved
    CHECK(restored.targets->size() == QSize(200, 150));
    CHECK(restored.tty->isFloating());
    CHECK(restored.tty->geometry() == saved.tty->geometry());   // that one was on a screen
    CHECK_FALSE(restored.log->isFloating());
}

TEST_CASE("a layout is not changed without need", "[window_layout]") {
    ensure_app();
    window w;
    CHECK(panes_onto_screens(w.saveState(), names, two_screens, {40, 50}) == w.saveState());   // nothing floats
    w.lift(w.targets, {900, 100});   // on the second screen
    CHECK(panes_onto_screens(w.saveState(), names, two_screens, {40, 50}) == w.saveState());
    CHECK(panes_onto_screens(w.saveState(), names, {two_screens[0]}, {40, 50}) != w.saveState());   // which is gone now
    CHECK(panes_onto_screens(w.saveState().left(60), names, {}, {40, 50}).size() == 60);   // damaged
    CHECK(panes_onto_screens({}, names, {}, {40, 50}).isEmpty());
}

TEST_CASE("a saved layout comes back with a floating pane on the screen", "[window_layout]") {
    ensure_app();
    const window_layout layout{QStringLiteral("test_layout/geometry"), QStringLiteral("test_layout/panes"), 1};
    {
        window w;
        w.lift(w.targets, {-5000, -4000});
        layout.save(w);
    }
    window w;
    CHECK(layout.restore(w));
    CHECK(w.targets->isFloating());
    CHECK(QGuiApplication::screenAt(w.targets->pos()) != nullptr);
    CHECK_FALSE(w.tty->isFloating());
    QSettings().remove(QStringLiteral("test_layout"));
}
