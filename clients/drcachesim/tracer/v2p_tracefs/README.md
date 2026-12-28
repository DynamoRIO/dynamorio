# Tracefs Virtual-to-Physical Page-Table Tracker (`v2p_tracefs`)

`v2p_tracefs` captures a process's virtual-to-physical (V2P) address mappings during `drmemtrace` `-offline` tracing by hooking Linux `tracefs` events to track all kernel updates to the page table. The tracker applies these transitions to an in-memory shadow page table (seeded from an initial `/proc/<pid>/pagemap` snapshot) and records timestamped mapping changes so post-processing can reconstruct the active mappings throughout the trace. It requires 64-bit Linux (`x86_64` or `aarch64`), a BTF-enabled Linux 6.8+ kernel, and root privileges. Base page sizes are detected dynamically, though live tracing has only been tested on 4 KB kernels.

> Note: `v2p_tracefs` is landing incrementally. The CLI flag and some modules and hooks listed below are not yet checked in.

## Usage and Integration with `drmemtrace`

`-enable_v2p_tracefs` applies only to `drmemtrace` `-offline` mode:

```bash
# 1. Raw trace collection (-offline mode):
bin64/drrun -t drmemtrace -offline -enable_v2p_tracefs -- /path/to/app <args>

# 2. Post-processing:
clients/bin64/drraw2trace -indir drmemtrace.app.pid.xxxx.dir/
```

Data flow from trace collection through post-processing:
1. **Raw Trace Collection (`tracer.cpp`):** Starts the page-table tracker alongside raw instruction tracing to write timestamped mapping updates into `raw/v2p.bin` using the same clock as the raw trace, draining any buffered events on exit.
2. **Post-Processing (`raw2trace_directory.cpp`, `raw2trace.cpp`):** Reads `raw/v2p.bin` from the trace directory, aligns the mapping updates with the timestamps in each thread's raw trace, and emits standard `drmemtrace` physical-address markers into `trace/` whenever a thread accesses a newly touched or remapped page (or marks the physical address unavailable if unmapped).

## Modules

- **`v2p_tracker.{h,cpp}`:** Manages the per-process `tracefs` instance and background event-reader thread, snapshots `/proc/<pid>/pagemap`, maintains the shadow page table, and writes `raw/v2p.bin`.
- **`v2p_check_kernel_support.{h,cpp}`:** Inspects kernel BTF and `tracefs` event metadata at startup to verify compatibility, select compatible kernel hooks for the running kernel, and resolve struct field offsets and enum values at runtime.
- **`v2p_tracefs_hooks.{h,cpp}`:** Parses kernel tracepoint and kprobe events (pairing function entry and return events when needed) and translates them into shadow page-table updates.

## Tracked Page-Table Transitions

After seeding the shadow page table from `/proc/<pid>/pagemap` at startup (and after `fork`), the tracker monitors runtime updates to base pages, transparent hugepages (THP, up to PMD size), and `hugetlbfs` hugepages across seven categories:

1. **Address-Space Replacement:** Replacing the process image on `execve`, which clears all mappings from the previous address space and takes a fresh `/proc/<pid>/pagemap` snapshot of the new executable.
2. **Page-Table Installation:** Mapping virtual pages or transparent hugepages to physical memory—covering anonymous page faults, Copy-on-Write, THP allocation, anonymous hugepage collapse (`khugepaged` and `MADV_COLLAPSE`), KSM page merges, `uprobe` page replacement, anonymous `userfaultfd` insertion, and file-backed page-cache mappings (base pages and PMD-sized file/shared-memory hugepages).
3. **Physical Page Migration:** Moving a mapped page or hugepage to a new physical address while keeping its virtual address unchanged (compaction, NUMA balancing, `move_pages`, and memory tiering).
4. **Virtual Address Relocation:** Moving existing mappings from an old virtual address range to a new virtual address range while keeping their physical addresses (`mremap`).
5. **Mapping Invalidation:** Unmapping standard and THP pages—covering both explicit unmapping (`munmap`, `MADV_DONTNEED`, `MAP_FIXED` overwrites, and file truncation or hole-punching) and kernel reclaim or eviction (page-cache eviction, `MADV_FREE`, `MADV_PAGEOUT`, and hardware memory-error unmapping).
6. **Hugepage Split:** Splitting a PMD-sized transparent hugepage—converting an anonymous PMD hugepage in place into individual base-page mappings, or clearing a file/shared-memory PMD hugepage mapping so individual base pages fault back in on demand.
7. **Explicit Hugepage Pools (`hugetlbfs`):** Allocating, sharing, Copy-on-Write unsharing, and unmapping `hugetlbfs` pages (`MAP_HUGETLB`, `SHM_HUGETLB`, and `hugetlbfs` files, such as 2 MB and 1 GB on 4 KB kernels).

Permission-only page-table updates (`mprotect`, accessed/dirty bit updates, and NUMA hint faults) do not change the underlying physical address and emit no `v2p.bin` records. Cases where permission updates split a hugepage can be tracked by directly hooking `__split_huge_pmd` or `split_huge_pmd_locked` instead.

## Mapping Changes that are Currently Out-of-Scope

The following memory mappings and operations are not tracked:

- **Anonymous swap:** Swap-in, swap-out, and `swapoff`. We assume no anonymous swapping occurs while tracing for now.
- **Shared zero-page read faults:** Reads of untouched anonymous pages before their first write. They only matter for workloads that heavily scan never-written memory and would add disproportionate probe complexity, so we omit them unless traced workloads show they are significant.
- **Device memory, persistent memory (DAX), and kernel ring buffers:** Memory-mapped hardware registers (MMIO), direct-access persistent memory (DAX), and kernel-managed ring or zero-copy buffers (`io_uring`, eBPF `ringbuf`, `perf_event` and packet-socket rings, and `TCP_ZEROCOPY_RECEIVE`).
- **GPU and accelerator memory migration:** Unified-memory pages migrated by drivers between host RAM and private GPU or accelerator memory (`HMM`).
- **Certain `userfaultfd` operations:** Zero-page insertion (`UFFDIO_ZEROPAGE`), page moves (`UFFDIO_MOVE`), shared-memory fault continuation (`UFFDIO_CONTINUE`), and copying into `MAP_SHARED` regions (`UFFDIO_COPY`).
- **KSM zero-page mode and `uprobe` detach:** Kernel Samepage Merging with optional zero-page deduplication enabled (`use_zero_pages=1`), and detaching an active dynamic user-space probe (`uprobe`).
- **Multi-process `hugetlbfs` page-table sharing:** Kernel sharing of page-table directories across processes mapping the same PUD-aligned `MAP_SHARED` PMD-sized `hugetlbfs` region.
- **Hardware memory-error unmapping on `hugetlbfs`:** Kernel unmapping of `hugetlbfs` pages after an uncorrected hardware ECC memory error.

## Kernel Maintenance

Because Linux `mm/` internal functions and struct layouts can change across kernel versions, `v2p_check_kernel_support` validates BTF types, function parameters, struct offsets, and tracepoint fields at startup (and can be run directly against an extracted `vmlinux` `.BTF` section). Missing or incompatible hooks report the specific page-table transitions left uncovered and abort startup by default; passing `-v2p_tracefs_ignore_missing_hooks` allows tracing to proceed with warnings as long as foundational BTF layout, `vmemmap` calibration, and anonymous page-installation hooks succeed. Because BTF checks alone cannot detect partial compiler inlining, semantic changes inside a function, or newly introduced `mm/` mapping paths, verify newer kernels using the live regression tests.

## Current Kernel Hooks (Linux 6.8+)

`v2p_check_kernel_support` resolves the active probes for each category from `/sys/kernel/btf/vmlinux`. Explicit hugepage pool hooks are enabled only when the kernel is built with `CONFIG_HUGETLB_PAGE=y`.

| Category | Scope / Kernel Version | Probes |
| :--- | :--- | :--- |
| 1. Address-Space Replacement | All 6.8+ | `sched/sched_process_exec` |
| 2. Page-Table Installation | Anonymous | `folio_add_new_anon_rmap`, `folio_add_anon_rmap_ptes` |
| 2. Page-Table Installation | File-backed base pages and batches | `set_pte_range` |
| 2. Page-Table Installation | File and shared-memory PMDs | `do_set_pmd` |
| 3. Physical Page Migration | All 6.8+ | `remove_migration_ptes` |
| 4. Virtual Address Relocation | All 6.8+ | `move_page_tables` |
| 5. Mapping Invalidation | Explicit unmapping, 6.8–7.0 | `unmap_page_range` |
| 5. Mapping Invalidation | Explicit unmapping, 7.1+ | `unmap_vmas`, `zap_vma_range_batched` |
| 5. Mapping Invalidation | File and shared-memory PMD retraction | `pmdp_collapse_flush` |
| 5. Mapping Invalidation | Reclaim and eviction | `try_to_unmap_one` |
| 6. Hugepage Split | 6.8–6.10 | `__split_huge_pmd` |
| 6. Hugepage Split | 6.11+ | `split_huge_pmd_locked` |
| 7. Explicit Hugepage Pools | Private allocations | `hugetlb_add_new_anon_rmap` |
| 7. Explicit Hugepage Pools | Shared and file faults | `hugetlb_fault`, `make_huge_pte` |
| 7. Explicit Hugepage Pools | Unmapping | `__unmap_hugepage_range` |

Every category above (1–7) can be triggered deterministically in live tests using mechanisms such as `madvise` (`MADV_COLLAPSE` for collapse, `MADV_PAGEOUT` for reclaim, and `MADV_SOFT_OFFLINE` for migration), partial-range `mprotect` for splits, and `move_pages` across NUMA nodes.
