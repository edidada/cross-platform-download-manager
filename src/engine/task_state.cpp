#include "engine/task_state.hpp"

#include <algorithm>
#include <cctype>
#include <string>

namespace cpdm {
namespace {

std::string upper(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::toupper(c));
    });
    return out;
}

} // namespace

const char *to_string(TaskState state) {
    switch (state) {
    case TaskState::Queued:
        return "QUEUED";
    case TaskState::Probing:
        return "PROBING";
    case TaskState::Allocating:
        return "ALLOCATING";
    case TaskState::Running:
        return "RUNNING";
    case TaskState::Pausing:
        return "PAUSING";
    case TaskState::Paused:
        return "PAUSED";
    case TaskState::RetryWait:
        return "RETRY_WAIT";
    case TaskState::Verifying:
        return "VERIFYING";
    case TaskState::Finalizing:
        return "FINALIZING";
    case TaskState::Completed:
        return "COMPLETED";
    case TaskState::Canceling:
        return "CANCELING";
    case TaskState::Canceled:
        return "CANCELED";
    case TaskState::Failed:
        return "FAILED";
    }
    return "UNKNOWN";
}

std::optional<TaskState> parse_state(std::string_view text) {
    std::string normalized = upper(text);
    static const TaskState states[] = {
        TaskState::Queued,     TaskState::Probing,   TaskState::Allocating,
        TaskState::Running,    TaskState::Pausing,   TaskState::Paused,
        TaskState::RetryWait,  TaskState::Verifying, TaskState::Finalizing,
        TaskState::Completed,  TaskState::Canceling, TaskState::Canceled,
        TaskState::Failed};
    for (TaskState state : states) {
        if (normalized == to_string(state)) {
            return state;
        }
    }
    return std::nullopt;
}

bool is_terminal(TaskState state) {
    return state == TaskState::Completed || state == TaskState::Canceled ||
           state == TaskState::Failed;
}

bool is_active(TaskState state) {
    switch (state) {
    case TaskState::Probing:
    case TaskState::Allocating:
    case TaskState::Running:
    case TaskState::Pausing:
    case TaskState::Verifying:
    case TaskState::Finalizing:
    case TaskState::Canceling:
        return true;
    default:
        return false;
    }
}

bool can_transition(TaskState from, TaskState to) {
    if (from == to) {
        return false;
    }
    switch (from) {
    case TaskState::Queued:
        return to == TaskState::Probing || to == TaskState::Pausing ||
               to == TaskState::Canceling;
    case TaskState::Probing:
        return to == TaskState::Allocating || to == TaskState::Pausing ||
               to == TaskState::RetryWait || to == TaskState::Failed ||
               to == TaskState::Canceling;
    case TaskState::Allocating:
        return to == TaskState::Running || to == TaskState::Pausing ||
               to == TaskState::RetryWait || to == TaskState::Failed ||
               to == TaskState::Canceling;
    case TaskState::Running:
        return to == TaskState::Pausing || to == TaskState::RetryWait ||
               to == TaskState::Verifying || to == TaskState::Failed ||
               to == TaskState::Canceling;
    case TaskState::Pausing:
        return to == TaskState::Paused || to == TaskState::Canceling;
    case TaskState::Paused:
        return to == TaskState::Queued || to == TaskState::Canceling;
    case TaskState::RetryWait:
        return to == TaskState::Queued || to == TaskState::Failed ||
               to == TaskState::Canceling || to == TaskState::Pausing;
    case TaskState::Verifying:
        return to == TaskState::Finalizing || to == TaskState::Failed ||
               to == TaskState::Canceling;
    case TaskState::Finalizing:
        return to == TaskState::Completed || to == TaskState::Failed;
    case TaskState::Canceling:
        return to == TaskState::Canceled;
    case TaskState::Failed:
        return to == TaskState::Queued || to == TaskState::Canceling;
    case TaskState::Completed:
    case TaskState::Canceled:
        return false;
    }
    return false;
}

} // namespace cpdm
