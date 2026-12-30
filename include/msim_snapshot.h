/* msim_snapshot.h - failure snapshots for C and C++ models called through
 * DPI-C (docs/CHECKPOINT.md). msim and simv take a snapshot of the run every
 * so often and keep the last two; when the run fails, the newest one runs
 * again to the failure with a waveform (msim_fail_<time>.vcd) and a log.
 */
#ifndef MSIM_SNAPSHOT_H
#define MSIM_SNAPSHOT_H
#ifdef __cplusplus
extern "C" {
#endif
/* Take a snapshot at the end of this time slot, whatever the interval: a
 * model calls it at a point worth going back to (a trap, an interrupt). */
void msim_snapshot_now(void);
/* 1 in the run that replays a failure from a snapshot, else 0: a model can
 * then write more detail (the last instructions it compared, say). */
int msim_in_replay(void);
/* End the run as failed, as $fatal does, with this message on stderr. The
 * rest of the time slot runs; the next one does not start. */
void msim_fail(const char* message);
#ifdef __cplusplus
}
#endif
#endif
