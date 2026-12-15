NebulaOS retained task identity prototype
========================================

This is a software-only diagnostic prototype for issue #41, not a freeze fix.
``CONFIG_NEBULAOS_TASKREC`` defaults off, is restricted to little-endian 32-bit
XBurst2, and excludes the old event flight recorder. Production configuration
and the firmware shipping pin are unchanged.

Boot contract
-------------

A direct call in ``kernel_init_freeable()``, before pre-SMP initcalls, saves
184 previous bytes and completes invalidation of the old header. It runs even
without arming. A missing, disabled, unreserved, incorrectly located or
unmappable retained page stops this diagnostic kernel before userspace.
An initcall blacklist cannot skip this direct call.
An early FDT hook checks the actual reservation result before metadata is
saved, rejects overlapping reserved-memory regions, and acknowledges success
only for a full page of RAM. A metadata lookup alone is not proof of success:
this tree can save metadata even after the underlying reservation failed.

The board reserves a separate no-map page at ``0x0e251000`` of size ``0x1000``.
This follows the event recorder; it does not share either that recorder's
storage or ramoops. Compiled layout and actual watchdog retention are separate
validation requirements.

Interface
---------

The root-only ``/proc/nebulaos_taskrec_prev`` endpoint reports header/slot
integrity, origin identity, task birth/exec identity and bounded raw words.
It always reports::

  RESET_ASSOCIATION=UNVERIFIED
  CPU0_USER_ASSOCIATION=UNKNOWN

An intact record is not proof that it belongs to the reset being investigated.
There is no runtime switch to promote these results. CPU1's boot reset PC is
not the original watchdog PC.

The root-only ``/proc/nebulaos_taskrec`` endpoint accepts one ``arm <UUID>``
write per boot. The UUID must match the real kernel boot UUID, using the same
storage and locking as the random sysctl. A nonzero 64-hex build identity in
``CONFIG_NEBULAOS_TASKREC_BUILD_ID`` is required. The field must be supplied
from later diagnostic build provenance; an object-test fixture is not a
verified firmware identity. Re-arm is refused; there is no disable/re-arm API.

The kernel-owned ``nebulaos_halley5_v30_taskrec.config`` fragment enables only
this recorder and a ``-taskrec`` release suffix, without the latency tracers.
Firmware must supply the source-composition ID, integrate its existing blackbox
collector and use fixed Hardware Agent profiles. These interfaces are not
permission to bypass the hardware launcher or deliberately reset the printer.

Recording
---------

The outgoing scheduler path invalidates the slot before preparation/mm changes;
the incoming path commits before unlocking the runqueue, including first
scheduling via ``schedule_tail()``. Exec entry invalidates before destructive
changes; success/recoverable failure refresh current identity atomically.
Post-no-return failure remains terminal-ineligible, even after the existing
exec flag clears. Kernel threads are excluded even when borrowing a positive
user mm. Sequence exhaustion stays ineligible instead of wrapping.

Slots are single-authority: no fallback to an older committed task. Aligned
uncached RAM stores use explicit completion boundaries. On this MIPS tree,
even ``__raw_writel`` adds a per-access barrier, so the recorder uses
``WRITE_ONCE`` to reserved RAM, with completion at protocol boundaries instead.
This is not a device-MMIO accessor replacement.

One completed switch writes 56 retained bytes with three explicit completion
barriers, plus any acquire barriers generated for the enable checks. Physical
completion, retention, overhead and observer effects remain unqualified.
Sampled process maps are not a freeze-time memory image.

Validation
----------

Run the host tests with::

  python3 tools/testing/selftests/nebulaos_taskrec/taskrec_test.py

They compile and execute the actual recorder C against a host shim, covering
serialization/CRC, borrowed mm, exec success/terminal failure, arm refusal,
boot failures, previous-record export and the explicit store/barrier budget.
The shim is not a scheduler, MIPS emulator or physical persistence test.
Cross-compile the modified kernel objects with taskrec both enabled and
disabled, inspect the generated MIPS barriers and validate the compiled DTB.

Full firmware composition, shipping pin changes, blackbox/control integration,
hardware watchdog qualification and replay remain separate work.
