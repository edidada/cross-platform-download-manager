#include "engine/task_state.hpp"
#include "test_framework.hpp"

using namespace cpdm;

TEST(state_machine_documented_paths) {
    CHECK(can_transition(TaskState::Queued, TaskState::Probing));
    CHECK(can_transition(TaskState::Probing, TaskState::Allocating));
    CHECK(can_transition(TaskState::Allocating, TaskState::Running));
    CHECK(can_transition(TaskState::Running, TaskState::Pausing));
    CHECK(can_transition(TaskState::Pausing, TaskState::Paused));
    CHECK(can_transition(TaskState::Paused, TaskState::Queued));
    CHECK(can_transition(TaskState::Running, TaskState::RetryWait));
    CHECK(can_transition(TaskState::RetryWait, TaskState::Queued));
    CHECK(can_transition(TaskState::Running, TaskState::Verifying));
    CHECK(can_transition(TaskState::Verifying, TaskState::Finalizing));
    CHECK(can_transition(TaskState::Finalizing, TaskState::Completed));
    CHECK(can_transition(TaskState::Running, TaskState::Canceling));
    CHECK(can_transition(TaskState::Canceling, TaskState::Canceled));
    CHECK(can_transition(TaskState::Running, TaskState::Failed));
    CHECK(can_transition(TaskState::Verifying, TaskState::Failed));
}

TEST(state_machine_rejects_illegal_transitions) {
    CHECK(!can_transition(TaskState::Queued, TaskState::Completed));
    CHECK(!can_transition(TaskState::Completed, TaskState::Queued));
    CHECK(!can_transition(TaskState::Paused, TaskState::Running));
    CHECK(!can_transition(TaskState::Finalizing, TaskState::Canceling));
    CHECK(!can_transition(TaskState::Running, TaskState::Running));
    CHECK(!can_transition(TaskState::Canceled, TaskState::Failed));
}

TEST(state_machine_names_round_trip) {
    const TaskState states[] = {
        TaskState::Queued,     TaskState::Probing,   TaskState::Allocating,
        TaskState::Running,    TaskState::Pausing,   TaskState::Paused,
        TaskState::RetryWait,  TaskState::Verifying, TaskState::Finalizing,
        TaskState::Completed,  TaskState::Canceling, TaskState::Canceled,
        TaskState::Failed};
    for (TaskState state : states) {
        auto parsed = parse_state(to_string(state));
        CHECK(parsed.has_value());
        CHECK(parsed.value() == state);
    }
    CHECK(!parse_state("nonsense").has_value());
    CHECK(parse_state("running").has_value());
}

TEST(state_machine_classification) {
    CHECK(is_terminal(TaskState::Completed));
    CHECK(is_terminal(TaskState::Canceled));
    CHECK(is_terminal(TaskState::Failed));
    CHECK(!is_terminal(TaskState::Paused));
    CHECK(is_active(TaskState::Running));
    CHECK(is_active(TaskState::Verifying));
    CHECK(!is_active(TaskState::Queued));
    CHECK(!is_active(TaskState::Paused));
}
