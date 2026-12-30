#pragma once

#include <QString>

namespace opentm::tm_launch { class single_instance; }

namespace opentm::tm_ui {

enum class start_result { start, shown, cancelled };

// Only one window of the target manager runs. If there is one already, it is shown instead. If that one does not
// respond, this asks whether to end it.
start_result ask_running_window(opentm::tm_launch::single_instance& instance, const QString& key, int wait_ms = 3000);

} // namespace opentm::tm_ui
