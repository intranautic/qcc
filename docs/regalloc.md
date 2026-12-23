# Virtual-register placement and coalescing

`src/regalloc.c` computes a virtual-register coloring for every LLIR function
and prepares a finalized `RegAllocPlacement` consumed by the QBE emitter.
QBE still performs the actual target register allocation; this pass assigns
non-interfering virtual temporaries shared QBE names and removes coalesced
copies so the emitted QBE IL is smaller and easier for the backend to
allocate.

## Virtual type classes

Temporaries are grouped into four coloring classes
(`regalloc_type_class()`):

| Class | IR types | Emitted prefix |
| --- | --- | --- |
| 0 | `IR_W` | `rw` |
| 1 | `IR_L`, `IR_PTR` | `rl` |
| 2 | `IR_S` | `rs` |
| 3 | `IR_D` | `rd` |

`IR_VOID`/`IR_INVALID` have no class. Unused temporaries use class `0xff`.

## `RegAllocResult`

`regalloc_compute(f, max_regs, &result)` produces:

* `ntemps` — temp count for the function;
* `classes[]` — type class per temp (`0xff` unused);
* `colors[]` — color within its class, or `REGALLOC_NO_COLOR` when uncolored
  (spilled/unbounded-limit case);
* `roots[]` — union-find root after copy coalescing;
* `color_count[4]` — colors used per class;
* `spills`, `coalesced` — statistics.

`max_regs == 0` means unbounded colors; otherwise at most `max_regs` colors per
class are used and remaining live ranges stay uncolored for the backend to
handle.

The algorithm:

1. builds the CFG and per-instruction use/def bitsets;
2. computes liveness (`live_in`/`live_out` via the CFG);
3. builds an interference graph. Parameters, `alloc` results and phi
   destinations/incoming values are pinned so they are not coalesced across
   special roles;
4. coalesces copy-related non-interfering groups (union-find, size biased)
   and records roots;
5. greedily colors roots per class while respecting interference and reserved
   pinned colors; groups that cannot be colored are marked uncolored/spilled.

If the CFG cannot be built or bitset sizing exceeds the memory guard, the
function falls back to an identity result (`roots[i] = i`) so compilation can
continue safely.

## Finalized placement and copy erasure

```c
typedef struct RegAllocPlacement RegAllocPlacement;

int regalloc_finalize(IrModule *module, RegAllocPlacement **out);
void regalloc_placement_free(RegAllocPlacement *placement);
const RegAllocResult *regalloc_placement_for(
    const RegAllocPlacement *placement, const IrFunction *function);
```

`regalloc_finalize()` runs `regalloc_compute()` for each function and, while
iterating its blocks, erases `IR_COPY` instructions whose destination/source
temporaries have the same type and coalesced root, replacing uses of the
destination with the source. The placement stores the finalized results keyed
by function pointer. The emitter queries it with
`regalloc_placement_for(placement, function)` and names colored temps
`<prefix><color>`; uncolored temps keep `t<temp-id>`.

The driver calls `regalloc_finalize()` after `unit_lower()` and passes the
placement to `ir_emit_qbe()`; it frees the placement after emission or on any
failure. This replaces the old `regalloc` optimizer pass.
