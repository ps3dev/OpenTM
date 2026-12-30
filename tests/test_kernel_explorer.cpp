#include "qt_app.h"

#include <tm_app/panels/kernel_explorer_panel.h>

#include <catch2/catch_test_macros.hpp>

#include <QAbstractItemModel>
#include <QItemSelectionModel>
#include <QPushButton>
#include <QTreeView>

using opentm::tm_ui::kernel_explorer_panel;
using summary = opentm::tm_ui::session_api::process_summary;

namespace {

summary process(std::uint32_t pid, const char* path, std::uint32_t memory = 0) {
    summary s;
    s.pid = pid;
    s.info.self_path = path;
    s.memory.local_memory = memory;
    return s;
}

} // namespace

TEST_CASE("the kernel explorer keeps its tree while the same programs run", "[kernel_explorer]") {
    ensure_app();
    kernel_explorer_panel panel;
    int asked = 0;
    QObject::connect(&panel, &kernel_explorer_panel::threads_requested, [&] { ++asked; });
    auto* tree = panel.findChild<QTreeView*>();
    REQUIRE(tree);

    panel.on_process_list_ready({process(0x1000500, "/app_home/a.self")});
    CHECK(asked == 1);
    const QPersistentModelIndex chosen = tree->model()->index(1, 0, tree->model()->index(0, 0));
    REQUIRE(chosen.isValid());
    tree->setCurrentIndex(chosen);
    const auto title = tree->model()->index(0, 0).data().toString();

    panel.on_process_list_ready({process(0x1000500, "/app_home/a.self", 0x4000000)});
    CHECK(asked == 1);
    CHECK(chosen.isValid());
    CHECK(tree->currentIndex() == chosen);
    CHECK(tree->model()->index(0, 0).data().toString() != title);   // the memory is up to date

    SECTION("another program with the same id") {
        panel.on_process_list_ready({process(0x1000500, "/app_home/b.self")});
        CHECK(asked == 2);
    }
    SECTION("asked for by the user") {
        QObject::connect(&panel, &kernel_explorer_panel::refresh_requested, [&] { panel.on_process_list_ready({process(0x1000500, "/app_home/a.self")}); });
        for (auto* b : panel.findChildren<QPushButton*>()) {
            if (b->text() == "&Refresh") b->click();
        }
        CHECK(asked == 2);
    }
    SECTION("it ended and runs again") {
        panel.on_process_list_ready({});
        panel.on_process_list_ready({process(0x1000500, "/app_home/a.self")});
        CHECK(asked == 2);
    }
    SECTION("the connection was lost") {
        panel.clear();
        panel.on_process_list_ready({process(0x1000500, "/app_home/a.self")});
        CHECK(asked == 2);
    }
}
