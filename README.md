# SHMEMVV - OpenSHMEM Verification & Validation Suite

A comprehensive testing suite for the [OpenSHMEM v1.5 specification](http://www.openshmem.org/site/sites/default/site_files/OpenSHMEM-1.5.pdf). This suite provides extensive coverage of the OpenSHMEM API across both C and C11 language bindings.

## Overview

SHMEMVV tests the correctness and conformance of OpenSHMEM implementations by systematically exercising all aspects of the v1.5 specification, including:

- Memory management
- Communication contexts
- Remote memory access
- Atomic memory operations
- Team-based operations
- Signaling operations
- Point-to-point synchronization
- Collectives
- Distributed locking
- Thread safety

Tests are implemented in standard C for all categories, with additional C11 variants available for atomic operations, collective operations, point-to-point synchronization, remote memory access, and signaling operations.

## Requirements

- An implementation of OpenSHMEM v1.5
- CMake 3.10 or greater
- C compiler supporting both standard C and C11 standards

## Environment Setup

Before building the test suite, ensure your OpenSHMEM environment is properly configured:

1. **Setting up OpenSHMEM compiler wrappers**:
   - The OpenSHMEM implementation must provide the `oshcc` compiler wrapper
   - This wrapper must be in your PATH
   - Verify with: `which oshcc`

2. **Setting up the OpenSHMEM launcher**:
   - The OpenSHMEM implementation must provide the `oshrun` launcher
   - This launcher must be in your PATH
   - Verify with: `which oshrun`
   - Some implementations may use a different launcher name. In that case, you'll need to specify it with the `--launcher` option when running the tests

3. **OpenSHMEM runtime configuration**:
   - Some OpenSHMEM implementations require additional environment variables
   - Consult your OpenSHMEM implementation's documentation for specific requirements
   - Common variables include:
     - `SHMEM_SYMMETRIC_SIZE`: Size of the symmetric heap
     - `SHMEM_DEBUG`: Enable debugging output

## Building the Test Suite

1. Clone the repository:
   ```bash
   git clone https://github.com/michael-beebe/shmemvv.git
   cd shmemvv
   ```

2. Create a build directory:
   ```bash
   mkdir build
   cd build
   ```

3. Configure with CMake:
   ```bash
   # Basic configuration using the oshcc in your PATH
   cmake ..
   
   # Or explicitly specify the compiler path
   cmake \
    -DCMAKE_C_COMPILER=$(which oshcc) \
    ..
   
   # If your OpenSHMEM implementation's compiler is installed in a non-standard location:
   cmake \
    -DCMAKE_C_COMPILER=/path/to/custom/installation/bin/oshcc \
    ..
   ```

4. Build the test suite:
   ```bash
   make
   ```

### CMake Build Options

You can customize the build using various CMake options:

- `-DDISABLE_ALL_C_TESTS=ON`: Skip building all standard C tests
- `-DDISABLE_ALL_C11_TESTS=ON`: Skip building all C11 tests 
- `-DDISABLE_C_ATOMICS=ON`: Skip building standard C atomic tests
- `-DDISABLE_C11_ATOMICS=ON`: Skip building C11 atomic tests
- `-DCMAKE_INSTALL_PREFIX=/path/to/install`: Specify installation directory

Example with multiple options:
```bash
cmake \
  -DCMAKE_C_COMPILER=$(which oshcc) \
  -DDISABLE_ALL_C11_TESTS=ON        \
  ..
```

For a complete list of build options, refer to the `CMakeLists.txt` file.

### GPU auxiliary host tests (optional)

The default build does not require a GPU SDK or `shmemg.h`. With an OpenSHMEM
1.6 compiler wrapper and [GPU auxiliary draft](https://github.com/openshmem-org/gpu-aux-specification)
v0.2 headers, build the separate C11 host test. Use `HIP` and your ROCm
prefix instead of `CUDA` and `/usr/local/cuda` for AMD.

```bash
cmake -S . -B build-gpu -DCMAKE_C_COMPILER="$(command -v oshcc)" \
  -DSHMEMVV_GPU_RUNTIME=CUDA -DCMAKE_PREFIX_PATH=/usr/local/cuda
cmake --build build-gpu --target c_shmemg_host
timeout 120 oshrun -n 2 build-gpu/bin/shmemg/c_shmemg_host --require-host
```

Run separately from `shmemvv.sh`. Map one visible GPU per PE in your launcher
or pass each process its local `--device N` ordinal (default 0). The test
selects the device **before** OpenSHMEM initialization. Supply at least two
PEs, allow about 1 MiB of each symmetric heap for small jobs and use a
launcher that terminates all PEs on timeout. Without `--require-host`, a
successful initialization without host GPU support reports `SKIPPED` and
returns 77 per PE; launchers may translate exit codes.

| Draft sections | Checks |
| --- | --- |
| 4, 6, 13-14 | Capability agreement, zero sizes, alignment, zero fill, device teams and accessible peer pointers |
| 15.1-15.2 | Private and symmetric GPU buffers, source reuse, context completion, strides, contended atomics and prior values |
| 15.3-15.5 | Masked observation, same-domain ordering, two-domain barrier and payload-before-signal in both directions |
| 5.1, 15; OpenSHMEM 1.6 section 9.10 | Broadcast, variable/fixed collect, contiguous/strided all-to-all, reduction and prefix scans on a reversed team |

These are representative host-side checks, not a certification or a test of
GPU-initiated operations. When resources are unavailable, the test checks
the failure handles and uses the default context or device WORLD instead.

### GPU auxiliary kernel test (optional)

Use CMake 3.21+ and a matching CUDA or HIP compiler. Supply the implementation's
GPU header directory and link libraries to the device compiler. For example:

```bash
cmake -S . -B build-kernel -DSHMEMVV_GPU_RUNTIME=CUDA -DSHMEMVV_GPU_KERNELS=ON \
  -DSHMEMVV_SHMEM_INCLUDE_DIR="$prefix/include" \
  -DSHMEMVV_SHMEM_LIBRARIES="$device_library;$host_library" \
  -DCMAKE_CUDA_ARCHITECTURES=90
cmake --build build-kernel --target c_shmemg_kernel
timeout 120 oshrun -n 2 build-kernel/bin/shmemg/c_shmemg_kernel --require-kernel
```

Set `prefix`, `device_library` and `host_library` to the installation and
library paths, choose the actual GPU architecture, and include any extra
linker flags required by the implementation. For HIP use `HIP` and
`CMAKE_HIP_ARCHITECTURES`. Run separately from the CPU suite with one GPU
per PE as above (`--device N` is supported). Use a launcher that stops all
PEs on timeout. Only `SHMEM_DEVICE_KERNEL_INIT` is requested. Missing support
on any PE returns 77. `--require-kernel` instead fails on missing support
and also requires the reversed team and explicit context.

The test covers GPU draft section 16: PE and pointer queries, team-relative
RMA, atomic return values and contention, payload visibility before signal,
wait/test and team synchronization. It exercises single threads, hardware
groups and blocks. Nonblocking PUT and GET batches target one peer with two
PEs and alternate between two peers with three or more PEs.
Without `--require-kernel`, unavailable team or context
resources are reported separately and the remaining checks use predefined handles.

## Running Tests

The test suite comes with a versatile test runner script that allows you to selectively run different categories of tests:

```bash
./shmemvv.sh --enable_c --enable_c11  # Run both standard C and C11 tests
```

Each run writes per-PE logs to its own `logs/run.*` directory. The runner
returns nonzero for failed assertions, failed launches, missing results,
or an empty selection. An entirely skipped run returns 77.

### Launcher Configuration

By default, the test script uses `oshrun` as the launcher. If your OpenSHMEM implementation uses a different launcher or if the launcher is in a non-standard location:

```bash
# Use a different launcher
./shmemvv.sh --enable_c --launcher mpirun

# Specify the full path to the launcher
./shmemvv.sh --enable_c --launcher /path/to/custom/oshrun 

# Add custom arguments to the launcher
./shmemvv.sh --enable_c --launcher mpirun --launcher_args "--oversubscribe --map-by node"
```

### Test Categories

You can run specific test categories using the following options:

```bash
./shmemvv.sh --enable_c --test_atomics            # Run only atomic tests for standard C
./shmemvv.sh --enable_c11 --test_collectives      # Run only collective tests for C11
./shmemvv.sh --enable_c --test_setup               # Run setup tests (C11 not available for setup)
./shmemvv.sh --enable_c --enable_c11 --test_remote # Run remote memory access tests for both C and C11
```

### Language Selection

- `--enable_c`: Enable standard C tests (available for all test categories)
- `--enable_c11`: Enable C11 tests (available for: atomics, collectives, pt2pt_sync, rma, signaling)

You must enable at least one of these options.

### Process Count Control

You can override the default number of PEs (Processing Elements) for all tests:

```bash
./shmemvv.sh --enable_c --enable_c11 --np 4  # Run all tests with 4 PEs
```

### Excluding Categories

You can exclude specific test categories:

```bash
./shmemvv.sh --enable_c --enable_c11 --exclude_pt2pt_synch  # Run everything except point-to-point sync tests
```

### Full Options List

The complete list of available options for the `shmemvv.sh` script:

```
OpenSHMEM Verification and Validation Test Suite

Usage: ./shmemvv.sh [options]

Options:
  --test_setup            Run setup tests
  --test_threads          Run thread support tests
  --test_mem              Run memory management tests
  --test_teams            Run team management tests
  --test_ctx              Run communication/context management tests
  --test_remote           Run remote memory access tests
  --test_atomics          Run atomic memory operations tests
  --test_signaling        Run signaling operations tests
  --test_collectives      Run collective operations tests
  --test_pt2pt_synch      Run point-to-point synchronization tests
  --test_locking          Run distributed locking tests
  --test_all              (default) Run all tests

  --exclude_setup         Exclude setup tests
  --exclude_threads       Exclude thread support tests
  --exclude_mem           Exclude memory management tests
  --exclude_teams         Exclude team management tests
  --exclude_ctx           Exclude communication/context management tests
  --exclude_remote        Exclude remote memory access tests
  --exclude_atomics       Exclude atomic memory operations tests
  --exclude_signaling     Exclude signaling operations tests
  --exclude_collectives   Exclude collective operations tests
  --exclude_pt2pt_synch   Exclude point-to-point synchronization tests
  --exclude_locking       Exclude distributed locking tests

  --np <N>                (default=varies by test) Override default PE count for all tests
  --launcher <cmd>        (default=/root/sw/linuxkit-aarch64/sos_1.5.2/bin/oshrun) Path to oshrun launcher
  --launcher_args <args>  Add custom arguments to launcher
  --enable_c11            Enable C11 tests (available for: atomics, collectives, pt2pt_sync, rma, signaling)
  --enable_c              Enable C/C++ tests
  --verbose               Enable verbose output
  --no-color              Disable colored output
  --help                  Display this help message

Note: You must enable at least one of --enable_c or --enable_c11
```

## Test Results

Each test reports whether it passed or failed. The script provides a summary at the end of the run. Detailed logs are saved in the `logs/` directory.

## Advanced Usage

### Custom Launcher

You can specify a custom launcher for running MPI processes:

```bash
./shmemvv.sh --enable_c --launcher mpirun --launcher_args "--oversubscribe"
```

### Running Multiple Test Categories

You can combine multiple test categories in a single run:

```bash
./shmemvv.sh --enable_c --test_atomics --test_collectives --test_remote
```

## Interpreting Test Output

The test output provides information about each test run, including:

- Test name and category
- Number of PEs used
- Success or failure status
- Error messages for failed tests

Detailed logs for each test are stored in the logs directory for further analysis.

## Troubleshooting

### Common Issues

1. **Tests taking too long**: Some tests, especially point-to-point synchronization tests, may take longer to run. Use the `--exclude_pt2pt_synch` option if needed.

2. **Build failures**: Ensure your compiler supports C11 features if building C11 tests.

3. **Launcher not found**: Make sure the OpenSHMEM launcher (`oshrun` by default) is in your PATH. Use `which oshrun` to verify, and consult your OpenSHMEM implementation's documentation for launcher setup instructions.

4. **Compilation errors**: Verify that you're using the OpenSHMEM wrapper compiler (`oshcc`) rather than standard compilers. Check with `which oshcc` to ensure it's properly installed and in your PATH.

5. **"Command not found" errors**: If you encounter issues with missing commands, ensure your OpenSHMEM implementation is properly installed and its environment is sourced in your current shell.

## Contributing

Contributions to improve the test suite are welcome. Please submit pull requests with test improvements, bug fixes, or new tests for untested features.

## License
See LICENSE
