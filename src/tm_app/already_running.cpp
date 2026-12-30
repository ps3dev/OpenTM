#include "already_running.h"

#include <tm_launch/single_instance.h>

#include <QMessageBox>
#include <QPushButton>

namespace opentm::tm_ui {

using opentm::tm_launch::single_instance;

start_result ask_running_window(single_instance& instance, const QString& key, int wait_ms) {
    bool failed = false;
    for (;;) {
        if (instance.acquire(key)) return start_result::start;
        if (!single_instance::request(key, "raise", wait_ms).isEmpty()) return start_result::shown;
        if (!single_instance::is_taken(key)) {
            // it has just ended, or the socket cannot be made, which is no reason not to start
            if (failed) return start_result::start;
            failed = true;
            continue;
        }

        QMessageBox box(QMessageBox::Question, QObject::tr("OpenTM"), QObject::tr("OpenTM is already running, but its window does not respond."), QMessageBox::Cancel);
        box.setInformativeText(QObject::tr("It may be busy, or still starting. Ending it loses what is not saved there. Consoles that are connected through the tray stay connected."));
        auto* again = box.addButton(QObject::tr("Try Again"), QMessageBox::AcceptRole);
        auto* end   = box.addButton(QObject::tr("End It and Start Again"), QMessageBox::DestructiveRole);
        box.setDefaultButton(again);
        box.exec();
        if (box.clickedButton() == end) {
            // it can have recovered while the question was open, or be another one by now
            if (!single_instance::request(key, "raise", 1000).isEmpty()) return start_result::shown;
            if (!single_instance::end_owner(key)) {
                QMessageBox::warning(nullptr, QObject::tr("OpenTM"), QObject::tr("The running OpenTM could not be ended. End opentm_app yourself, and start it again."));
                return start_result::cancelled;
            }
        } else if (box.clickedButton() != again) {
            return start_result::cancelled;
        }
    }
}

} // namespace opentm::tm_ui
