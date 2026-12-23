/* GPU auxiliary draft sections 7, 13 and 16. No host GPU capability required.
 */
#ifdef SHMEMVV_CUDA
#include <cuda_runtime.h>
#define GPU(name) cuda##name
#else
#include <hip/hip_runtime.h>
#define GPU(name) hip##name
#endif
#include <shmemg.h>
#include "shmemvv.h"

#include <cerrno>
#include <climits>

namespace {
constexpr int threads = 128;
constexpr int bytes = 1031;
constexpr int batch = 16;
// Both additions carry from the low word into the high word.
constexpr uint64_t signal_start = 0x12345678fffffffeULL;
constexpr uint64_t increment = 0x8000000100000007ULL;
// Spread each four-bit pattern asymmetrically so byte/word swaps are visible.
constexpr uint64_t nibbles = 0x1010011101011011ULL;

SHMEMG_DEVICE uint64_t atomic_start(int pe) {
  return 0x23456789fffffffdULL ^ (uint64_t(pe) << 32);
}

SHMEMG_DEVICE uint64_t tag(int pe) {
  uint64_t value = 0xf1e2d3c4b5a69788ULL ^ (pe / 2);
  return pe % 2 ? value ^ 0x8080808080808080ULL : value;
}

// Guard both PUT destinations against stores wider than one element.
template <typename T> struct Scalars {
  T left, plain, middle, context, right;

  SHMEMG_DEVICE void init(int prev) {
    *this = {1, T(~tag(prev)), 2, T(tag(prev)), 3};
  }

  SHMEMG_DEVICE bool received(int prev) const {
    return left == 1 && middle == 2 && right == 3 && plain == T(tag(prev)) &&
           context == T(~tag(prev));
  }
};

struct State {
  unsigned char source[bytes], target[bytes], result[bytes], payload[bytes];
  unsigned char group_payload[17];
  int scalar, flag, group_flag, thread_flag, exchanged, old_value;
  int initial, group_store, team_store, final_store;
  Scalars<uint8_t> u8;
  Scalars<uint16_t> u16;
  Scalars<uint32_t> u32;
  Scalars<uint64_t> u64;
  uint64_t outgoing[batch], incoming[batch];
  uint64_t signal, additions, counter, prior, bits, tickets;
  unsigned seen[threads];
  unsigned errors[threads];
};

SHMEMG_DEVICE unsigned char pattern(int pe, int i) {
  return static_cast<unsigned char>(17u * pe + 3u * i + 1u);
}

SHMEMG_DEVICE uint64_t item(int pe, int i) {
  return tag(pe) ^ (uint64_t(i) << 32);
}

SHMEMG_DEVICE unsigned batched_rma(State *s, int me, int prev, int next) {
  // Alternate neighbors; with two PEs both directions reach the same peer.
  for (int i = 0; i < batch; ++i) {
    s->outgoing[i] = item(me, i);
    shmemg_putmem_nbi(&s->incoming[i], &s->outgoing[i], sizeof(uint64_t),
                      i % 2 ? prev : next);
  }
  shmemg_quiet();

  // Reuse PUT sources immediately, then publish the new values for GET.
  for (int i = 0; i < batch; ++i)
    s->outgoing[i] = ~item(me, i);
  unsigned error = shmemg_sync_all() ? 64 : 0;
  for (int i = 0; i < batch; ++i)
    if (s->incoming[i] != item(i % 2 ? next : prev, i))
      error |= 1024;

  for (int i = 0; i < batch; ++i)
    shmemg_getmem_nbi(&s->incoming[i], &s->outgoing[i], sizeof(uint64_t),
                      i % 2 ? prev : next);
  shmemg_quiet();
  for (int i = 0; i < batch; ++i)
    if (s->incoming[i] != ~item(i % 2 ? prev : next, i))
      error |= 2048;
  return error;
}

__global__ void exercise(State *s, int me, int size, int shared_peer,
                         shmem_team_t team, shmem_ctx_t ctx, int target) {
  int id = threadIdx.x, next = (me + 1) % size, prev = me ? me - 1 : size - 1;
  // Exercise both halves of 64-bit comparisons even with just two PEs.
  uint64_t mismatch_bit = me % 2 ? 2 : 1ULL << 63;
  unsigned error = 0;
  if (shmemg_my_pe() != me || shmemg_n_pes() != size)
    error |= 1;
  for (int i = id; i < bytes; i += threads)
    s->source[i] = pattern(me, i);
  if (!id) {
    s->prior = UINT64_MAX;
    s->old_value = 17;
    s->bits = atomic_start(me);
    s->exchanged = 7;
    s->signal = ~tag(prev);
    s->additions = signal_start;
    s->initial = me + 1;
    s->u8.init(prev);
    s->u16.init(prev);
    s->u32.init(prev);
    s->u64.init(prev);
  }
  __syncthreads();
  if (shmemg_sync_all_tg())
    error |= 2;
  auto *mapped = static_cast<const int *>(shmemg_ptr(&s->initial, shared_peer));
  auto *self = static_cast<const int *>(shmemg_ptr(&s->initial, me));
  if (!self || *self != me + 1)
    error |= 1;
  if (!mapped || *mapped != shared_peer + 1)
    error |= 1;
  if (!id && shmemg_int_g(&s->initial, next) != next + 1)
    error |= 2;

  if (id == 0) {
    shmemg_int_p(&s->scalar, -1, next);
    shmemg_fence();
    shmemg_int_p(&s->scalar, me + 1, next);
    shmemg_quiet();
    if (shmemg_int_g(&s->scalar, next) != me + 1)
      error |= 4;

    uint64_t value = tag(me);
    shmemg_ctx_uint8_p(ctx, &s->u8.context, uint8_t(~value), target);
    shmemg_ctx_uint16_p(ctx, &s->u16.context, uint16_t(~value), target);
    shmemg_ctx_uint32_p(ctx, &s->u32.context, uint32_t(~value), target);
    shmemg_ctx_uint64_p(ctx, &s->u64.context, ~value, target);
    shmemg_ctx_quiet(ctx);
    if (shmemg_uint8_g(&s->u8.context, next) != uint8_t(~value) ||
        shmemg_uint16_g(&s->u16.context, next) != uint16_t(~value) ||
        shmemg_uint32_g(&s->u32.context, next) != uint32_t(~value) ||
        shmemg_uint64_g(&s->u64.context, next) != ~value)
      error |= 4;

    shmemg_uint8_p(&s->u8.plain, uint8_t(value), next);
    shmemg_uint16_p(&s->u16.plain, uint16_t(value), next);
    shmemg_uint32_p(&s->u32.plain, uint32_t(value), next);
    shmemg_uint64_p(&s->u64.plain, value, next);
    shmemg_quiet();
    if (shmemg_ctx_uint8_g(ctx, &s->u8.plain, target) != uint8_t(value) ||
        shmemg_ctx_uint16_g(ctx, &s->u16.plain, target) != uint16_t(value) ||
        shmemg_ctx_uint32_g(ctx, &s->u32.plain, target) != uint32_t(value) ||
        shmemg_ctx_uint64_g(ctx, &s->u64.plain, target) != value)
      error |= 4;

    shmemg_putmem(s->target, s->source, 7, next);
    shmemg_quiet();
    shmemg_getmem_nbi(s->result, s->target, 7, next);
    shmemg_quiet();
    error |= batched_rma(s, me, prev, next);
  }
  if (id < warpSize) {
    shmemg_putmem_nbi_htg(s->target + 7, s->source + 7, 123, next);
    shmemg_quiet_htg();
    shmemg_getmem_htg(s->result + 7, s->target + 7, 123, next);
  }
  shmemg_ctx_putmem_nbi_tg(ctx, s->target + 130, s->source + 130, bytes - 130,
                           target);
  shmemg_ctx_quiet_tg(ctx);
  shmemg_ctx_getmem_tg(ctx, s->result + 130, s->target + 130, bytes - 130,
                       target);
  __syncthreads();
  for (int i = id; i < bytes; i += threads)
    if (s->result[i] != pattern(me, i))
      error |= 8;

  // Observe delivery before quiet, a barrier or kernel exit can mask it.
  shmemg_ctx_putmem_signal_nbi_tg(ctx, s->payload, s->source, bytes, &s->signal,
                                  tag(me), SHMEM_SIGNAL_SET, target);
  uint64_t received =
      shmemg_signal_wait_until_tg(&s->signal, SHMEM_CMP_NE, ~tag(prev));
  if (received != tag(prev))
    error |= 16;
  for (int i = id; i < bytes; i += threads)
    if (s->payload[i] != pattern(prev, i))
      error |= 16;
  shmemg_ctx_quiet_tg(ctx);
  // No further SET can repair a wrong value. Keep both groups uniform.
  bool valid_set = __syncthreads_and(received == tag(prev));
  uint64_t mismatch = tag(prev) ^ mismatch_bit;
  if (valid_set) {
    if (shmemg_signal_wait_until_tg(&s->signal, SHMEM_CMP_EQ, tag(prev)) !=
        tag(prev))
      error |= 16;
    if (shmemg_signal_wait_until_tg(&s->signal, SHMEM_CMP_NE, mismatch) !=
        tag(prev))
      error |= 16;
  }
  if (id < warpSize) {
    shmemg_putmem_signal_htg(s->group_payload, s->source,
                             sizeof(s->group_payload), &s->additions, increment,
                             SHMEM_SIGNAL_ADD, next);
    if (shmemg_signal_wait_until_htg(&s->additions, SHMEM_CMP_NE,
                                     signal_start) != signal_start + increment)
      error |= 32;
    if (id < int(sizeof(s->group_payload)) &&
        s->group_payload[id] != pattern(prev, id))
      error |= 32;
    shmemg_quiet_htg();
    if (valid_set) {
      if (shmemg_signal_wait_until_htg(&s->signal, SHMEM_CMP_EQ, tag(prev)) !=
          tag(prev))
        error |= 16;
      if (shmemg_signal_wait_until_htg(&s->signal, SHMEM_CMP_NE, mismatch) !=
          tag(prev))
        error |= 16;
    }
    if (!id)
      s->group_store = me + 1;
    if (shmemg_team_sync_htg(SHMEM_DEVICE_TEAM_SHARED))
      error |= 64;
    if (!id && shmemg_int_g(&s->group_store, shared_peer) != shared_peer + 1)
      error |= 64;
  }
  if (!id)
    s->team_store = me + 1;
  __syncthreads();
  if (shmemg_team_sync_tg(team))
    error |= 64;
  if (!id && shmemg_int_g(&s->team_store, next) != next + 1)
    error |= 64;
  if (shmemg_signal_fetch(&s->additions) != signal_start + increment)
    error |= 32;
  if (id == 0) {
    if (shmemg_signal_fetch(&s->signal) != tag(prev))
      error |= 16;
    shmemg_int_atomic_set(&s->flag, me + 1, next);
    shmemg_quiet();
  }
  shmemg_int_wait_until_tg(&s->flag, SHMEM_CMP_GT, 0);
  if (shmemg_int_test_tg(&s->flag, SHMEM_CMP_EQ, prev + 1) != 1)
    error |= 128;
  if (shmemg_int_test_tg(&s->flag, SHMEM_CMP_NE, 0) != 1)
    error |= 128;
  if (shmemg_int_test_tg(&s->flag, SHMEM_CMP_EQ, 0) != 0)
    error |= 128;
  if (shmemg_int_test_tg(&s->flag, SHMEM_CMP_NE, prev + 1) != 0)
    error |= 128;
  if (shmemg_int_test_tg(&s->flag, SHMEM_CMP_GE, prev + 1) != 1)
    error |= 128;
  if (shmemg_int_test_tg(&s->flag, SHMEM_CMP_GE, prev + 2) != 0)
    error |= 128;
  if (id < warpSize) {
    if (!id) {
      shmemg_int_atomic_set(&s->group_flag, me + 1, next);
      shmemg_quiet();
    }
    shmemg_int_wait_until_htg(&s->group_flag, SHMEM_CMP_GE, prev + 1);
    if (shmemg_int_test_htg(&s->group_flag, SHMEM_CMP_LE, prev + 2) != 1)
      error |= 128;
    if (shmemg_int_test_htg(&s->group_flag, SHMEM_CMP_LT, prev) != 0)
      error |= 128;
    if (shmemg_int_test_htg(&s->group_flag, SHMEM_CMP_LE, prev + 1) != 1)
      error |= 128;
    if (shmemg_int_test_htg(&s->group_flag, SHMEM_CMP_LE, prev) != 0)
      error |= 128;
    if (shmemg_int_test_htg(&s->group_flag, SHMEM_CMP_LT, prev + 1) != 0)
      error |= 128;
    if (shmemg_int_test_htg(&s->group_flag, SHMEM_CMP_LT, prev + 2) != 1)
      error |= 128;
  }
  if (id == 0) {
    shmemg_int_atomic_set(&s->thread_flag, me + 1, next);
    shmemg_quiet();
    shmemg_int_wait_until(&s->thread_flag, SHMEM_CMP_NE, 0);
    if (shmemg_int_test(&s->thread_flag, SHMEM_CMP_EQ, prev + 1) != 1 ||
        shmemg_int_test(&s->thread_flag, SHMEM_CMP_GT, prev + 1) != 0 ||
        shmemg_int_test(&s->thread_flag, SHMEM_CMP_GT, prev) != 1 ||
        shmemg_int_test(&s->thread_flag, SHMEM_CMP_GT, prev + 2) != 0)
      error |= 128;
    shmemg_ctx_uint64_atomic_fetch_add_nbi(ctx, &s->prior, &s->bits, increment,
                                           target);
    shmemg_ctx_quiet(ctx);
    if (s->prior != atomic_start(next))
      error |= 256;

    uint64_t sum = atomic_start(next) + increment;
    shmemg_uint64_atomic_compare_swap_nbi(&s->prior, &s->bits,
                                          sum ^ mismatch_bit, 9, next);
    shmemg_quiet();
    if (s->prior != sum)
      error |= 256;
    s->prior = 0;
    shmemg_uint64_atomic_compare_swap_nbi(&s->prior, &s->bits, sum, tag(me),
                                          next);
    shmemg_quiet();
    if (s->prior != sum)
      error |= 256;

    if (shmemg_uint64_atomic_compare_swap(&s->bits, tag(me), 7 * nibbles,
                                          next) != tag(me))
      error |= 256;
    if (shmemg_uint64_atomic_compare_swap(
            &s->bits, (7 * nibbles) ^ mismatch_bit, 9, next) != 7 * nibbles)
      error |= 256;
    if (shmemg_uint64_atomic_fetch_and(&s->bits, 11 * nibbles, next) !=
        7 * nibbles)
      error |= 256;
    if (shmemg_uint64_atomic_fetch_or(&s->bits, 9 * nibbles, next) !=
        3 * nibbles)
      error |= 256;
    if (shmemg_uint64_atomic_fetch_xor(&s->bits, 6 * nibbles, next) !=
        11 * nibbles)
      error |= 256;
    shmemg_int_atomic_swap_nbi(&s->old_value, &s->exchanged, -2, next);
    shmemg_quiet();
    if (s->old_value != 7 || shmemg_int_atomic_fetch(&s->exchanged, next) != -2)
      error |= 256;
  }
  // A unique prior value must identify exactly one slot across the whole job.
  uint64_t ticket = shmemg_uint64_atomic_fetch_inc(&s->tickets, 0);
  if (ticket >= uint64_t(size) * threads ||
      shmemg_uint_atomic_fetch_inc(&s->seen[ticket % threads],
                                   int(ticket / threads)) != 0)
    error |= 512;
  shmemg_uint64_atomic_inc(&s->counter, 0);
  shmemg_quiet();
  __syncthreads();
  if (!id) {
    s->final_store = me + 1;
    if (shmemg_sync_all() || shmemg_int_g(&s->final_store, prev) != prev + 1)
      error |= 64;

    if (!s->u8.received(prev) || !s->u16.received(prev) ||
        !s->u32.received(prev) || !s->u64.received(prev))
      error |= 4;
  }
  __syncthreads();
  if (shmemg_uint64_atomic_fetch(&s->bits, me) != 13 * nibbles)
    error |= 256;
  uint64_t expected = me == 0 ? uint64_t(size) * threads : 0;
  if (shmemg_uint64_atomic_fetch(&s->counter, 0) != uint64_t(size) * threads ||
      shmemg_uint64_atomic_fetch(&s->counter, me) != expected ||
      shmemg_uint64_atomic_fetch(&s->tickets, me) != expected ||
      shmemg_uint_atomic_fetch(&s->seen[id], me) != 1)
    error |= 512;
  for (int i = id; i < bytes; i += threads)
    if (s->target[i] != pattern(prev, i))
      error |= 8;
  if (s->scalar != prev + 1)
    error |= 4;
  // A zero-initialized slot must fail if its thread never reported.
  s->errors[id] = ~error;
}

void check(bool ok, const char *message) {
  if (!ok) {
    fprintf(stderr, "FAILED: PE %d: %s\n", shmem_my_pe(), message);
    shmem_global_exit(EXIT_FAILURE);
  }
}
} // namespace

int main(int argc, char **argv) {
  bool required = false;
  int device = 0;
  for (int i = 1; i < argc; ++i) {
    if (!strcmp(argv[i], "--require-kernel")) {
      required = true;
    } else if (!strcmp(argv[i], "--device") && i + 1 < argc) {
      char *end;
      errno = 0;
      long value = strtol(argv[++i], &end, 10);
      if (errno || !*argv[i] || *end || value < 0 || value > INT_MAX) {
        fprintf(stderr, "Invalid GPU ordinal: %s\n", argv[i]);
        return EXIT_FAILURE;
      }
      device = static_cast<int>(value);
    } else {
      fprintf(stderr, "usage: %s [--device N] [--require-kernel]\n", argv[0]);
      return EXIT_FAILURE;
    }
  }
  int provided = -1;
  if (GPU(SetDevice)(device) != GPU(Success) ||
      shmem_init_thread(SHMEM_THREAD_SINGLE | SHMEM_DEVICE_KERNEL_INIT,
                        &provided)) {
    fprintf(stderr, "FAILED: GPU selection or kernel initialization\n");
    return EXIT_FAILURE;
  }
  int me = shmem_my_pe(), size = shmem_n_pes();
  check(size >= 2 && size < INT_MAX,
        "requires 2 to INT_MAX-1 PEs for comparison bounds");
  static int local_support, supported;
  local_support = (provided & SHMEM_DEVICE_KERNEL_INIT) != 0;
  shmem_sync_all();
  check(!shmem_int_min_reduce(SHMEM_TEAM_WORLD, &supported, &local_support, 1),
        "kernel capability agreement");
  if (!supported) {
    if (!local_support)
      fprintf(stderr, "%s: PE %d: SHMEM_DEVICE_KERNEL_INIT not provided\n",
              required ? "FAILED" : "SKIPPED", me);
    shmem_finalize();
    return required ? EXIT_FAILURE : 77;
  }
  auto *s = static_cast<State *>(shmemg_calloc(1, sizeof(State)));
  check(s != nullptr, "GPU symmetric allocation");
  shmem_team_t world = SHMEM_DEVICE_TEAM_WORLD, team = world;
  shmem_team_config_t config{};
  config.num_contexts = 1;
  int split = shmem_team_split_strided(world, size - 1, -1, size, &config,
                                       SHMEM_TEAM_NUM_CONTEXTS, &team);
  check(world_agrees(split == 0) &&
            (split != 0) == (team == SHMEM_TEAM_INVALID) && team != world &&
            team != SHMEM_TEAM_WORLD && team != SHMEM_TEAM_SHARED &&
            team != SHMEM_DEVICE_TEAM_SHARED,
        "inconsistent device team creation");
  if (split) {
    check(!required, "required reversed device team unavailable");
    if (!me)
      fprintf(stderr, "SKIPPED: reversed device team unavailable\n");
    team = world;
  }
  shmem_ctx_t ctx = SHMEM_CTX_DEFAULT;
  int status = shmem_team_create_ctx(team, SHMEM_DEVICE_CTX, &ctx);
  check((status != 0) == (ctx == SHMEM_CTX_INVALID) &&
            ctx != SHMEM_DEVICE_CTX_DEFAULT && ctx != SHMEM_CTX_DEFAULT,
        "device context creation status/handle");
  int next = (me + 1) % size;
  int target = next;
  if (status) {
    check(!required, "required device context unavailable");
    fprintf(stderr, "SKIPPED: PE %d explicit device context unavailable\n", me);
    ctx = SHMEM_DEVICE_CTX_DEFAULT;
  } else {
    shmem_team_t associated = SHMEM_TEAM_INVALID;
    check(!shmem_ctx_get_team(ctx, &associated) && associated == team,
          "device context team");
    target = split ? next : size - 1 - next;
  }
  shmem_team_t shared = SHMEM_DEVICE_TEAM_SHARED;
  int local = shmem_team_my_pe(shared), count = shmem_team_n_pes(shared);
  check(local >= 0 && local < count && count <= size, "device SHARED rank");
  int peer = shmem_team_translate_pe(shared, (local + 1) % count, world);
  check(peer >= 0 && peer < size && (count == 1) == (peer == me),
        "device SHARED translation");
  exercise<<<1, threads>>>(s, me, size, peer, team, ctx, target);
  check(GPU(GetLastError)() == GPU(Success), "kernel launch");
  check(GPU(DeviceSynchronize)() == GPU(Success), "device execution");
  unsigned errors[threads], mask = 0;
  check(GPU(Memcpy)(errors, s->errors, sizeof(errors),
                    GPU(MemcpyDeviceToHost)) == GPU(Success),
        "result download");
  for (auto error : errors)
    mask |= ~error;
  const char *checks[] = {
      "queries",           "initial sync",       "scalar RMA",
      "bulk RMA",          "payload visibility", "signal add",
      "team sync",         "wait/test",          "atomic returns",
      "atomic contention", "NBI PUT batch",      "NBI GET batch"};
  for (unsigned i = 0; i < sizeof(checks) / sizeof(*checks); ++i)
    if (mask & (1u << i))
      fprintf(stderr, "FAILED: PE %d: %s\n", me, checks[i]);
  if (!status)
    shmem_ctx_destroy(ctx);
  if (!split)
    shmem_team_destroy(team);
  shmemg_free(s);
  int result =
      report_world_result("GPU auxiliary device operations", mask == 0);
  shmem_finalize();
  return result;
}
