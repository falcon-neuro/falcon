# Machine setup

What Falcon changes in Debian to ready the machine for an experiment, and how the UI shows it: the whole state of that work. Every task on machine setup is tracked here. Nothing of it is built. How the machine is set up by hand today, and what the engine expects of it, is **Machine setup** in engine.md.

## Decided
- **The name** is machine setup (the user, 29 November 2026), not "housekeeping", which is already the kernel's word for the cores that aren't isolated, Falcon's OS core.
- **A tab of its own** in the UI, with a blinking warning when the machine isn't set up as it should be, e.g. when the network card still batches its interrupts (the user, 29 November 2026).
- **Machine setup needs root** for every task below. How it gets it: see **Privileges** in security.md.

## Tasks
Moved from tasks A in beyond_prototype.md on 29 November 2026. None is designed further than written here.
- **Isolated cores**: detect the CPU and change GRUB's settings to isolate all cores but one for Falcon. Takes effect at the next restart.
- **UDP receive buffer**: check the limit (`net.core.rmem_max`) at startup. Debian's default (212992) caps socket buffers at ~416 KiB, only a few ms of Neuropixels data, so any short receiver stall makes the kernel drop packets where Falcon can't see them. If it's below 32 MiB, Falcon asks the user, and on approval sets it at once and keeps it in `/etc/sysctl.d/`, so users never set it by hand.
- **Interrupt batching**: turn off interrupt batching (coalescing) on the network card that receives acquisition data. Batching makes packets sent 33 µs apart reach Falcon two or three at a time and adds a delay of its own (e.g. `ethtool -C <nic> adaptive-rx off rx-usecs 0 rx-frames 1`). Until Falcon turns it off itself, the tab's warning shows when batching is on (see **A tab of its own**). That replaces the console message network inputs print when built (`src/core/misc.cpp`, see **Machine setup** in engine.md).
- **Interrupts off the processing cores**: pin the acquisition network card's interrupts (`/proc/irq/<n>/smp_affinity_list`) off the processing cores: every queue's, since which queue gets the data depends on the sender's port (see **Machine setup** in engine.md). Open: OS core or the input's own core. While xipplib receives the packets, an OS core, where its thread runs.
- **Deep idle states**: turn them off (`/sys/devices/system/cpu/cpu<n>/cpuidle/state<k>/disable`) on Falcon cores that block; waking takes tens of µs.
