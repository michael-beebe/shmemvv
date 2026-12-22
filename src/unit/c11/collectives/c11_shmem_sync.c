/* OpenSHMEM 1.5/1.6: team sync publishes stores, not outstanding RMA. */
#define _POSIX_C_SOURCE 200809L
#include "log.h"
#include "shmemvv.h"
#include <time.h>

int main(void) {
  shmem_init();
  log_init(__FILE__);
  const int me = shmem_my_pe(), size = shmem_n_pes();
  shmem_team_t team = SHMEM_TEAM_WORLD;
  int split =
      shmem_team_split_strided(SHMEM_TEAM_WORLD, 0, 1, size, NULL, 0, &team);
  if (!world_agrees(split != 0) ||
      (split != 0) != (team == SHMEM_TEAM_INVALID) ||
      team == SHMEM_TEAM_WORLD || team == SHMEM_TEAM_SHARED)
    shmem_global_exit(EXIT_FAILURE);
  if (split)
    team = SHMEM_TEAM_WORLD;

  static int published;
  bool passed = true;
  int peer = (me + 1) % size;
  for (int round = 0; round < 8; ++round) {
    // Skew the first arrival so a no-op sync exposes the previous value.
    if (round == 0 && me == 0 && size > 1) {
      const struct timespec delay = {0, 100000000};
      nanosleep(&delay, NULL);
    }
    published = round % 2 ? -me - 1 : me + 1;
    if (shmem_sync(team) != 0)
      shmem_global_exit(EXIT_FAILURE);
    int observed = shmem_int_g(&published, peer);
    if (observed != (round % 2 ? -peer - 1 : peer + 1)) {
      log_fail("round %d: incorrect value %d from PE %d", round, observed,
               peer);
      passed = false;
    }
    // Do not overwrite this round's input while another member can read it.
    shmem_sync_all();
  }
  if (!split)
    shmem_team_destroy(team);
  int rc = report_world_result("C11 shmem_sync", passed);
  log_close(rc);
  shmem_finalize();
  return rc;
}
