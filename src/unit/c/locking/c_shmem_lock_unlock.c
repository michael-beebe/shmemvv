/* Each holder updates the same protected value on PE 0, not its local copy. */
#include "log.h"
#include "shmemvv.h"

int main(void) {
  shmem_init();
  log_init(__FILE__);
  static long lock, value;
  const int size = shmem_n_pes();
  shmem_barrier_all();
  shmem_set_lock(&lock);
  long prior = shmem_long_g(&value, 0);
  shmem_long_p(&value, prior + 1, 0);
  shmem_clear_lock(&lock);
  // Sync does not supply the completion required of clear_lock.
  shmem_sync_all();
  long observed = shmem_long_g(&value, 0);
  bool passed = prior >= 0 && prior < size && observed == size;
  if (!passed)
    log_fail("counter before update %ld, after all releases %ld, expected %d",
             prior, observed, size);
  int rc = report_world_result("C shmem_set_lock/shmem_clear_lock", passed);
  log_close(rc);
  shmem_finalize();
  return rc;
}
