#pragma once

namespace cpdm {

/* Configures the global spdlog logger. Safe to call more than once. */
void init_logging(bool debug = false);

} // namespace cpdm
