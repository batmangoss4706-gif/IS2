// Crash and session logs kept in the app's own Documents folder
// (Files app > On My iPhone > PS2 Mobile > CrashLogs), so nothing has to be
// pulled out of the system's analytics.
#pragma once
#ifdef __cplusplus
extern "C" {
#endif

// Call once at launch: creates the folder and installs the crash handlers.
void CrashLogInstall(void);
// Adds a line to the in-memory ring of recent log lines (written into a crash file).
void CrashLogNote(const char *line);
// Replaces the current emulator status (frame, pc, video/DMA state...).
void CrashLogSetStatus(const char *status);
// Rewrites last-session.txt with the status and recent lines (for freezes and
// memory kills, which leave no crash signal). Cheap enough to call every few seconds.
void CrashLogWriteSession(void);

// The full log of this run: every emulator log line plus a status line each
// second, in Documents/Logs/session-<time>.txt (the newest 6 runs are kept).
void CrashLogAppend(const char *text);
// Path of this run's session log, for the in-app Share button.
const char *CrashLogSessionPath(void);

#ifdef __cplusplus
}
#endif
