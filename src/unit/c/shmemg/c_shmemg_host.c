/* OpenSHMEM GPU auxiliary draft v0.2, sections 4-6 and 13-15.
 * This test calls the host API only. It requires no GPU kernel compiler. */
#include <shmem.h>
#include <shmemg.h>
#include "shmemvv.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef SHMEMVV_CUDA
#include <cuda_runtime_api.h>
#define GPU(name) cuda##name
#else
#include <hip/hip_runtime_api.h>
#define GPU(name) hip##name
#endif

static int me, npes, next, prev;

static void check(int ok, const char *message) {
  if (!ok) {
    fprintf(stderr, "FAILED: PE %d: %s\n", me, message);
    fflush(stderr);
    shmem_global_exit(EXIT_FAILURE);
  }
}

#define DEVICE(call) check(GPU(call) == GPU(Success), #call)

static void upload(void *dest, const void *src, size_t bytes) {
  DEVICE(Memcpy(dest, src, bytes, GPU(MemcpyDefault)));
  DEVICE(DeviceSynchronize());
}

static void download(void *dest, const void *src, size_t bytes) {
  DEVICE(DeviceSynchronize());
  DEVICE(Memcpy(dest, src, bytes, GPU(MemcpyDefault)));
}

static void memory_and_teams(void) {
  check(!shmemg_malloc(0), "malloc(0)");
  check(!shmemg_calloc(0, 8) && !shmemg_calloc(8, 0), "zero calloc");
  check(!shmemg_align(256, 0), "zero align");
  shmemg_free(NULL);
  unsigned char *zero = shmemg_calloc(37, 7);
  unsigned char *aligned = shmemg_align(256, 513);
  check(zero && aligned && (uintptr_t)aligned % 256 == 0,
        "allocation/alignment");
  unsigned char copy[37 * 7];
  download(copy, zero, sizeof(copy));
  for (size_t i = 0; i < sizeof(copy); i++)
    check(copy[i] == 0, "calloc did not clear all bits");

  shmem_team_t world = SHMEM_DEVICE_TEAM_WORLD;
  shmem_team_t shared = SHMEM_DEVICE_TEAM_SHARED;
  check(world != SHMEM_TEAM_INVALID && shared != SHMEM_TEAM_INVALID &&
            world != shared && world != SHMEM_TEAM_WORLD &&
            world != SHMEM_TEAM_SHARED && shared != SHMEM_TEAM_WORLD &&
            shared != SHMEM_TEAM_SHARED,
        "device teams must be distinct predefined handles");
  check(shmem_team_n_pes(world) == npes && shmem_team_my_pe(world) == me,
        "device WORLD identity");
  check(shmem_team_translate_pe(shared, shmem_team_my_pe(shared), world) == me,
        "device SHARED self translation");
  check(shmem_pe_accessible(next) && shmem_addr_accessible(aligned + 512, next),
        "remote allocation extent");
  unsigned char tag = (unsigned char)(me + 1);
  upload(aligned + 512, &tag, 1);
  shmem_sync_all();
  for (int i = 0; i < shmem_team_n_pes(shared); i++) {
    int peer = shmem_team_translate_pe(shared, i, world);
    const void *mapped = shmem_team_ptr(shared, aligned + 512, i);
    check(peer >= 0 && peer < npes && mapped && shmem_ptr(aligned + 512, peer),
          "device SHARED lacks a direct pointer");
    download(&tag, mapped, 1);
    check(tag == (unsigned char)(peer + 1), "peer pointer or offset");
  }
  shmem_sync_all();
  shmemg_free(aligned);
  shmemg_free(zero);
}

enum { bytes = 131075 };

static void transfers(void) {
  unsigned char *host = shmem_malloc(bytes);
  unsigned char *device = shmemg_malloc(bytes);
  void *local = NULL;
  DEVICE(Malloc(&local, bytes));
  check(host && device && local, "RMA allocation");
  shmem_ctx_t ctx = SHMEM_CTX_DEFAULT;
  int status = shmem_ctx_create(0, &ctx);
  check((status != 0) == (ctx == SHMEM_CTX_INVALID) && ctx != SHMEM_CTX_DEFAULT,
        "context status/handle");
  if (status) {
    fprintf(stderr, "SKIPPED: PE %d extra context unavailable; using default\n",
            me);
    ctx = SHMEM_CTX_DEFAULT;
  } else {
    shmem_team_t associated = SHMEM_TEAM_INVALID;
    check(!shmem_ctx_get_team(ctx, &associated) &&
              associated == SHMEM_TEAM_WORLD,
          "context belongs to the wrong team");
  }
  for (size_t i = 0; i < bytes; i++)
    host[i] = (unsigned char)(me + 3 * i + (i >> 16));
  upload(local, host, bytes);
  shmem_sync_all();
  shmem_putmem(device, local, bytes, next);
  DEVICE(Memset(local, 0, bytes));
  DEVICE(DeviceSynchronize());
  shmem_quiet();
  shmem_sync_all();
  download(host, device, bytes);
  for (size_t i = 0; i < bytes; i++)
    check(host[i] == (unsigned char)(prev + 3 * i + (i >> 16)),
          "blocking PUT source reuse");
  shmem_ctx_getmem_nbi(ctx, local, device, bytes, next);
  shmem_ctx_quiet(ctx);
  download(host, local, bytes);
  for (size_t i = 0; i < bytes; i++)
    check(host[i] == (unsigned char)(me + 3 * i + (i >> 16)),
          "context GET completion");
  int origin = prev == 0 ? npes - 1 : prev - 1;
  for (size_t i = 0; i < bytes; i++)
    host[i] = (unsigned char)~(origin + 3 * i + (i >> 16));
  shmem_sync_all();
  shmem_ctx_putmem_nbi(ctx, host, device, bytes, next);
  shmem_ctx_pe_quiet(ctx, &next, 1);
  shmem_sync_all();
  for (size_t i = 0; i < bytes; i++)
    check(host[i] == (unsigned char)(origin + 3 * i + (i >> 16)),
          "GPU-to-host NBI PUT");
  shmem_sync_all();
  DEVICE(Memset(local, 0, 32));
  DEVICE(DeviceSynchronize());
  shmem_uchar_iget(local, device, 2, 3, 16, next);
  unsigned char got[32];
  download(got, local, sizeof(got));
  for (int i = 0; i < 16; i++)
    check(got[2 * i] == (unsigned char)(me + 9 * i) && !got[2 * i + 1],
          "strided GET or padding");
  shmem_sync_all();
  if (!status)
    shmem_ctx_destroy(ctx);
  DEVICE(Free(local));
  shmemg_free(device);
  shmem_free(host);
}

static void atomics(void) {
  uint64_t *words = shmemg_calloc(4, sizeof(*words));
  int *tickets = shmem_calloc((size_t)npes, sizeof(int));
  check(words && tickets, "atomic allocation");
  uint64_t ticket = shmem_uint64_atomic_fetch_inc(words, 0);
  check(ticket < (uint64_t)npes, "fetch-inc returned an invalid ticket");
  shmem_int_atomic_inc(tickets + ticket, 0);
  shmem_barrier_all();
  if (me == 0) {
    for (int i = 0; i < npes; i++)
      check(tickets[i] == 1, "duplicate or missing atomic ticket");
    check(shmem_uint64_atomic_fetch(words, 0) == (uint64_t)npes,
          "lost atomic update");
  }
  shmem_uint64_atomic_set(words + 1, 9, next);
  shmem_quiet();
  check(shmem_uint64_atomic_swap(words + 1, 11, next) == 9, "fetching swap");
  check(shmem_uint64_atomic_compare_swap(words + 1, 9, 2, next) == 11 &&
            shmem_uint64_atomic_compare_swap(words + 1, 11, 5, next) == 11,
        "conditional swap success/failure");
  shmem_uint64_atomic_fetch_xor_nbi(words + 3, words + 1, 7, next);
  shmem_quiet();
  uint64_t prior;
  download(&prior, words + 3, sizeof(prior));
  check(prior == 5 && shmem_uint64_atomic_fetch(words + 1, next) == 2,
        "GPU NBI fetch result");
  shmem_uint64_atomic_set(words + 2, 2, me);
  shmem_quiet();
  shmem_sync_all();
  const int mask[] = {1, 0, 1, 0};
  size_t indices[4];
  check(shmem_uint64_test_some(words, 4, indices, mask, SHMEM_CMP_EQ, 2) == 1 &&
            indices[0] == 1,
        "masked test or index");
  shmem_sync_all();
  shmem_free(tickets);
  shmemg_free(words);
}

static void check_payload(const unsigned char *data, int tag,
                          const char *what) {
  for (size_t i = 0; i < bytes; ++i)
    check(data[i] == (unsigned char)tag, what);
}

static void ordering(void) {
  static uint64_t host_signal = 7;
  static unsigned char host[bytes];
  unsigned char *copy = malloc(bytes);
  uint64_t *signal = shmemg_calloc(1, sizeof(uint64_t));
  int *flag = shmemg_calloc(1, sizeof(int));
  unsigned char *device = shmemg_calloc(2, bytes);
  unsigned char *source = shmemg_malloc(bytes);
  check(signal && device && source && flag && copy, "ordering allocation");
  const uint64_t seed = 9;
  upload(signal, &seed, sizeof(seed));
  DEVICE(Memset(source, 1 + me % 127, bytes));
  DEVICE(DeviceSynchronize());
  shmem_putmem_nbi(device, source, bytes, next);
  shmem_putmem_nbi(host, source, bytes, next);
  shmem_barrier_all();
  download(copy, device, bytes);
  check_payload(copy, 1 + prev % 127, "barrier missed GPU memory");
  check_payload(host, 1 + prev % 127, "barrier missed host memory");
  shmem_sync_all();
  // Only the sender calls quiet. No receiver rendezvous can supply the ordering
  // under test.
  if (me == 0) {
    DEVICE(Memset(source, 201, bytes));
    DEVICE(DeviceSynchronize());
    shmem_putmem_nbi(device, source, bytes, 1);
    shmem_fence();
    shmem_int_atomic_set(flag, 1, 1);
    shmem_quiet();
    DEVICE(Memset(source, 202, bytes));
    DEVICE(DeviceSynchronize());
    shmem_putmem_signal_nbi(device + bytes, source, bytes, &host_signal, 1,
                            SHMEM_SIGNAL_SET, 1);
    shmem_quiet();
    DEVICE(Memset(source, 203, bytes));
    DEVICE(DeviceSynchronize());
    shmem_putmem_signal(host, source, bytes, signal, 3, SHMEM_SIGNAL_ADD, 1);
    shmem_quiet();
  } else if (me == 1) {
    shmem_int_wait_until(flag, SHMEM_CMP_EQ, 1);
    download(copy, device, bytes);
    check_payload(copy, 201, "same-domain fence");
    check(shmem_signal_wait_until(&host_signal, SHMEM_CMP_NE, 7) == 1,
          "SET did not replace the signal");
    download(copy, device + bytes, bytes);
    check_payload(copy, 202, "host signal preceded GPU payload");
    check(shmem_signal_wait_until(signal, SHMEM_CMP_NE, seed) == 12,
          "ADD did not increment the signal");
    check_payload(host, 203, "GPU signal preceded host payload");
    check(shmem_signal_fetch(signal) == 12, "GPU signal fetch");
  }
  shmem_sync_all();
  shmemg_free(source);
  shmemg_free(device);
  shmemg_free(flag);
  shmemg_free(signal);
  free(copy);
}

static void prepare_dest(int *dest) {
  DEVICE(Memset(dest, 0, 2 * (size_t)npes * sizeof(int)));
  DEVICE(DeviceSynchronize());
  shmem_sync_all();
}

static void collectives(void) {
  shmem_team_t team = SHMEM_DEVICE_TEAM_WORLD;
  int split = shmem_team_split_strided(SHMEM_DEVICE_TEAM_WORLD, npes - 1, -1,
                                       npes, NULL, 0, &team);
  check(world_agrees(split != 0) &&
            (split != 0) == (team == SHMEM_TEAM_INVALID) &&
            team != SHMEM_DEVICE_TEAM_WORLD &&
            team != SHMEM_DEVICE_TEAM_SHARED && team != SHMEM_TEAM_WORLD &&
            team != SHMEM_TEAM_SHARED,
        "device team status/handle");
  if (split) {
    if (!me)
      fprintf(stderr,
              "SKIPPED: reversed team unavailable; using device WORLD\n");
    team = SHMEM_DEVICE_TEAM_WORLD;
  }
  int rank = shmem_team_my_pe(team);
  check(rank == (split ? me : npes - me - 1), "device team ordering");
  int *source = shmemg_malloc(2 * (size_t)npes * sizeof(int));
  int *dest = shmemg_malloc(2 * (size_t)npes * sizeof(int));
  int *host = shmem_malloc(2 * (size_t)npes * sizeof(int));
  check(source && dest && host, "collective allocation");
  for (int i = 0; i < 2 * npes; i++)
    host[i] = rank + 1 + 3 * i;
  upload(source, host, 2 * (size_t)npes * sizeof(int));
  prepare_dest(dest);
  check(!shmem_int_broadcast(team, dest, source, 1, npes - 1), "broadcast");
  download(host, dest, sizeof(int));
  check(host[0] == npes, "broadcast root or destination");
  memset(host, 0, 2 * (size_t)npes * sizeof(int));
  shmem_sync_all();
  check(!shmem_int_collect(team, host, source, rank % 2 + 1), "collect");
  int pos = 0;
  for (int i = 0; i < npes; i++)
    for (int j = 0; j < i % 2 + 1; j++)
      check(host[pos++] == i + 1 + 3 * j, "collect offsets");
  prepare_dest(dest);
  check(!shmem_int_fcollect(team, dest, source, 1), "fcollect");
  download(host, dest, (size_t)npes * sizeof(int));
  for (int i = 0; i < npes; i++)
    check(host[i] == i + 1, "fcollect team order");
  prepare_dest(dest);
  check(!shmem_int_alltoall(team, dest, source, 1), "alltoall");
  download(host, dest, (size_t)npes * sizeof(int));
  for (int i = 0; i < npes; i++)
    check(host[i] == i + 1 + 3 * rank, "alltoall offsets");
  prepare_dest(dest);
  check(!shmem_int_alltoalls(team, dest, source, 2, 2, 1), "alltoalls");
  download(host, dest, 2 * (size_t)npes * sizeof(int));
  for (int i = 0; i < npes; i++)
    check(host[2 * i] == i + 1 + 6 * rank && host[2 * i + 1] == 0,
          "strided exchange or padding");
  prepare_dest(dest);
  check(!shmem_int_sum_inscan(team, dest, source, 1), "inclusive scan");
  download(host, dest, sizeof(int));
  check(host[0] == (rank + 1) * (rank + 2) / 2, "inclusive prefix");
  host[0] = -1;
  shmem_sync_all();
  check(!shmem_int_sum_exscan(team, host, source, 1) &&
            host[0] == rank * (rank + 1) / 2,
        "exclusive prefix");
  shmem_sync_all();
  check(!shmem_int_sum_reduce(team, source, source, 1), "in-place reduction");
  download(host, source, sizeof(int));
  check(host[0] == npes * (npes + 1) / 2, "reduction result");
  shmem_sync_all();
  if (!split)
    shmem_team_destroy(team);
  shmem_free(host);
  shmemg_free(dest);
  shmemg_free(source);
}

int main(int argc, char **argv) {
  int device = 0, required = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--require-host")) {
      required = 1;
    } else if (!strcmp(argv[i], "--device") && i + 1 < argc) {
      char *end;
      long id = strtol(argv[++i], &end, 10);
      if (!*argv[i] || *end || id < 0 || id > INT_MAX) {
        fprintf(stderr, "Invalid GPU ordinal: %s\n", argv[i]);
        return EXIT_FAILURE;
      }
      device = (int)id;
    } else {
      fprintf(stderr, "usage: %s [--device N] [--require-host]\n", argv[0]);
      return EXIT_FAILURE;
    }
  }
  if (GPU(SetDevice)(device) != GPU(Success)) {
    fprintf(stderr, "Cannot select GPU %d before initialization\n", device);
    return EXIT_FAILURE;
  }
  int provided = -1;
  if (shmem_init_thread(SHMEM_THREAD_SINGLE | SHMEM_DEVICE_HOST_INIT,
                        &provided)) {
    fprintf(stderr, "GPU-aware initialization failed\n");
    return EXIT_FAILURE;
  }
  me = shmem_my_pe();
  npes = shmem_n_pes();
  check(npes >= 2 && npes <= 46339, "requires 2-46339 PEs");
  next = (me + 1) % npes;
  prev = (me + npes - 1) % npes;
  int level = provided & ~SHMEM_DEVICE_HOST_INIT;
  int queried = -1;
  shmem_query_thread(&queried);
  check((level == SHMEM_THREAD_SINGLE || level == SHMEM_THREAD_FUNNELED ||
         level == SHMEM_THREAD_SERIALIZED || level == SHMEM_THREAD_MULTIPLE) &&
            (queried & ~SHMEM_DEVICE_HOST_INIT) == level,
        "invalid thread support");
  int host_capability = provided & SHMEM_DEVICE_HOST_INIT;
  check(world_agrees(host_capability != 0), "inconsistent GPU support");
  if (!host_capability) {
    if (!me)
      fprintf(stderr, "%s: SHMEM_DEVICE_HOST_INIT not provided\n",
              required ? "FAILED" : "SKIPPED");
    shmem_finalize();
    return required ? EXIT_FAILURE : 77;
  }
  printf("PE %d of %d, GPU ordinal %d\n", me, npes, device);
  memory_and_teams();
  transfers();
  atomics();
  ordering();
  collectives();
  shmem_barrier_all();
  if (!me)
    puts("PASSED: GPU auxiliary host operations");
  shmem_finalize();
  return EXIT_SUCCESS;
}
