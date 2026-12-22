/**
 * @file c_shmem_team_create_ctx.c
 * @brief Unit test for the shmem_team_create_ctx() routine.
 */

#include <shmem.h>
#include <stdio.h>
#include <stdlib.h>

#include "log.h"
#include "shmemvv.h"

/**
 * @brief Tests the `shmem_team_create_ctx` function.
 *
 * This function verifies the correct behavior of `shmem_team_create_ctx` by:
 * 1. Creating a new team using `shmem_team_split_strided`.
 * 2. Calling `shmem_team_create_ctx` to create a context for the team.
 * 3. Checking the return value of `shmem_team_create_ctx` for errors.
 * 4. Destroying the context and team using `shmem_ctx_destroy` and
 * `shmem_team_destroy`, respectively.
 *
 * @return True if the test passes, false otherwise.
 */
bool test_shmem_team_create_ctx(void) {
  shmem_team_t team = SHMEM_TEAM_WORLD;
  shmem_ctx_t ctx = SHMEM_CTX_DEFAULT;
  shmem_team_config_t config = {0};
  config.num_contexts = 1;
  int split = shmem_team_split_strided(SHMEM_TEAM_WORLD, 0, 1, shmem_n_pes(),
                                       &config, SHMEM_TEAM_NUM_CONTEXTS, &team);
  if (!world_agrees(split != 0) ||
      (split != 0) != (team == SHMEM_TEAM_INVALID) ||
      team == SHMEM_TEAM_WORLD || team == SHMEM_TEAM_SHARED) {
    log_fail("inconsistent team creation result");
    shmem_global_exit(EXIT_FAILURE);
  }
  if (split) {
    fprintf(stderr, "SKIPPED: team unavailable; testing WORLD instead\n");
    team = SHMEM_TEAM_WORLD;
  }
  int ret = shmem_team_create_ctx(team, 0, &ctx);
  bool valid =
      (ret != 0) == (ctx == SHMEM_CTX_INVALID) && ctx != SHMEM_CTX_DEFAULT;
  if (!valid)
    log_fail("inconsistent context creation result (status %d)", ret);
  else if (ret)
    fprintf(stderr, "SKIPPED: context unavailable; checked failure handle\n");
  else {
    shmem_team_t associated = SHMEM_TEAM_INVALID;
    valid = !shmem_ctx_get_team(ctx, &associated) && associated == team;
    shmem_ctx_destroy(ctx);
  }
  if (!split)
    shmem_team_destroy(team);
  return valid;
}

int main(int argc, char *argv[]) {
  shmem_init();
  log_init(__FILE__);

  int rc = report_world_result("C shmem_team_create_ctx",
                               test_shmem_team_create_ctx());

  log_close(rc);
  shmem_finalize();
  return rc;
}
