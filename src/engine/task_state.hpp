#pragma once

#include <optional>
#include <string_view>

namespace cpdm {

enum class TaskState {
    Queued,
    Probing,
    Allocating,
    Running,
    Pausing,
    Paused,
    RetryWait,
    Verifying,
    Finalizing,
    Completed,
    Canceling,
    Canceled,
    Failed
};

bool is_terminal(TaskState state);
bool is_active(TaskState state);
const char *to_string(TaskState state);
std::optional<TaskState> parse_state(std::string_view text);

/* Implements the state machine from docs/high-level-design.md section 4.
 * Repeated pause/resume requests are handled idempotently by the engine; this
 * function only answers whether a transition itself is legal. */
bool can_transition(TaskState from, TaskState to);

} // namespace cpdm
