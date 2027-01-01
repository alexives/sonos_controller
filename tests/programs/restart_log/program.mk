# The list of restarts on the settings page. One thread: nothing for tsan to find.
restart_log_MODES := asan coverage
restart_log_REAL := panel_settings/restart_log.cpp
