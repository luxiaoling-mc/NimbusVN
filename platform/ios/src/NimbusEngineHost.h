#pragma once
// Single iOS entry point for all linked engines. Dispatches through the
// shared EngineHost table to the platform host run_engine() loop.
#ifdef __cplusplus
extern "C" {
#endif

// engine: "krkr" | "artemis" | "onscripter"
int nimbus_ios_run_engine(const char* engine, const char* path, const char* save_dir,
                          const char* args);
void nimbus_ios_stop_engine(void);

#ifdef __cplusplus
}
#endif
