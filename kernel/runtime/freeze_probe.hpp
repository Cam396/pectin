#pragma once
/* Local bring-up diagnostic, not upstream: a kernel thread that reports timer-wakeup lateness and
 * the GIC-400 / generic-timer state of the CPU it runs on, to explain the desktop freeze that
 * leaves no panic. Read-only: it never writes a GIC or timer register. */

namespace pectin::freeze_probe {

/* Boot-arg pi5_hb: 1 (default) start the thread, 0 do not. Returns false if not started. */
bool start() noexcept;

}  // namespace pectin::freeze_probe
