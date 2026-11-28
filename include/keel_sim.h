/* In-memory file system that simulates power loss.
 *
 * Each file keeps a durable image (contents as of its last sync) and the list of
 * writes since then. keel_sim_crash() rebuilds the durable image from a random
 * subset of those pending writes at 512-byte sector granularity, so a crash can
 * drop, keep, reorder, or tear any unsynced write. Deterministic for a given seed.
 */
#ifndef KEEL_SIM_H
#define KEEL_SIM_H

#include "keel.h"

keel_vfs *keel_sim_new(void);
void     keel_sim_free(keel_vfs *vfs);
void     keel_sim_crash_after(keel_vfs *vfs, uint64_t nops); /* fail every I/O from the nth from now; 0 = never */
uint64_t keel_sim_ops(keel_vfs *vfs);                        /* writes + syncs + truncates so far */
size_t   keel_sim_truncates(keel_vfs *vfs, uint64_t *out, size_t max); /* op index of each truncate so far; returns the count */
int      keel_sim_crashed(keel_vfs *vfs);
void     keel_sim_crash(keel_vfs *vfs, uint64_t seed);       /* "reboot": decide what survived */

#endif
