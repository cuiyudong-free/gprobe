# maca-directly-run-on-gpu

MACA (MetaX) port of `example/gpu/directly_run_on_gpu`: run eBPF programs
directly on the GPU, without an application kernel to instrument. The eBPF
program itself is the GPU workload — `maca_attach_impl` lifts it to MACA GPU
IR, wraps it around an empty stub kernel (`bpf_main`) via
`maca-pipeline-helper`, loads the device object and launches it.

The program names carry the `maca__` prefix (`maca__run`, `maca__vec_add`,
`maca__gemm`) so the agent routes them to the MACA attach backend, and all
programs use `SEC("kprobe/__directly_run")`. No `GPROBE_MACA_SOURCE` and no
baseline GPU binary are needed.

## Build

Requirements: MACA SDK at `/opt/maca` (mxcc), clang with BPF target. gprobe
itself must be configured with `-DGPROBE_ENABLE_MACA_ATTACH=ON
-DBUILD_LLVM_MACA_CLI=ON -DGPROBE_MACA_ROOT=/opt/maca`.

```
make -j8
```

## Run

`LD_LIBRARY_PATH=/opt/maca/lib:/opt/gcc-12/lib64:/opt/llvm-15/lib` is
mandatory for every gprobe binary here (GLIBCXX_3.4.30 from GCC 12).

```
make -j8
build/tools/cli/gprobe load ./maca_directly_run &
build/tools/gprobetool/gprobetool run-on-maca maca__run
```

VecAdd (direct-run) quick start:

```
make -j8
build/tools/cli/gprobe load ./maca_directly_run &
# specify grid/block for N=1024 (4 blocks x 256 threads)
build/tools/gprobetool/gprobetool run-on-maca maca__vec_add 1 4 1 1 256 1 1
```

Expected: the loader prints `VecAdd C[0]=0` and `VecAdd C[1]=3`
(C[i] = A[i] + B[i] = i + 2i).

GEMM (direct-run) quick start:

```
make -j8
build/tools/cli/gprobe load ./maca_directly_run &
# 32x32x32, grid=2x2, block=16x16
build/tools/gprobetool/gprobetool run-on-maca maca__gemm 1 2 2 1 16 16 1
```

Expected: the loader prints `GEMM C[0]=1373634560 (20960.000000)`. Inputs are
Q16.16 fixed point (A=1.0, B=0.01, K=32); like the CUDA example, the product
is accumulated without rescaling, so the printed float is 32*655 = 20960.