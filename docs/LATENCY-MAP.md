# SP-16 latency map

Baseline [77ad668](https://github.com/labestiaroot/newkernel/commit/77ad668280a000cc41d405482d608a247ab7136c), Linux 6.12.120, 29 December 2026. Patch numbers follow the [applied series](../kernel/patches/series). The ordering below sets investigation priorities. There is no simultaneous on-device trace of these paths on this revision.

## Where the paths meet

Arrows show service dependencies. The two USB connectors use different controllers. A MIDI event can be late at the synthesizer even when its byte arrived on time.

```mermaid
flowchart TD
    A["USB-A host • OTG / EHCI"] --> AM["USB MIDI"]
    A --> Stick["usb-storage • SCSI"]
    Stick --> FS["Filesystem • page cache • writeback"]
    Flash["Internal eMMC • USDHC3"] --> FS
    FS --> Samples["Sample reads and project I/O"]
    Samples --> Render["Application render and queues"]
    DIN["DIN • UART2 PIO"] --> Serial["serdev RT thread • serial-generic"]
    Serial --> MIDI["ALSA rawmidi • reader or sequencer"]
    AM --> MIDI
    B["USB-B device • EIM PIO • one CPU FIFO selection"] --> BM["Gadget MIDI"]
    BM --> MIDI
    MIDI --> Render
    B --> UAC["UAC2 • 125 µs at HS interval 1"]
    B --> Bulk["Bulk • host file traffic"]
    Bulk -. "if backed by files" .-> FS
    UAC -. "if bridged" .-> Render
    Render --> PCM["Five PCM directions • three SSI ports"]
    PCM --> DMA["One SDMA engine • period completion"]
    DMA --> Wake["Wake to run • CPU placement"]
    Wake --> Render
    A -. "completion work" .-> Wake
    B -. "IRQ hold time" .-> Wake
    FS -. "reclaim and CPU contention" .-> Wake
```

The [board wiring](../kernel/dts/imx6q-toraiz-sp16.dts) fixes SSI1 for master playback, SSI2 for headphones and input, and SSI3 for send and return. SSI3 takes its clock from SSI2. The [shared board description](../kernel/dts/imx6q-pioneer-sampler.dtsi) puts internal storage on USDHC3. [DIN THRU](../kernel/dts/imx6q-pioneer-midi.dtsi) can bypass kernel delivery. Verify which USB functions are bound and the actual rate, interval and packet size before interpreting a trace.

## What can run out of time

| Priority | Pressure point | Evidence and competing work | First discriminating measurement |
| --- | --- | --- | --- |
| 1 | Audio period and wakeup | At 44.1 kHz, 64 frames allow 1,451.25 µs. Five streams can complete together. The board DTS records 7 and 4 xruns per 30 seconds with panel SPI on SDMA and zero with PIO in an older board comparison. Keep that separation. | Match SDMA completion to ALSA progress, runnable time, actual dispatch, queue minimum and render end on every stream. Check FIFO faults even when playback survives. |
| 2 | USB-B controller service | One 16-bit external bus and one selected CPU FIFO serve gadget MIDI, audio and bulk. A long PIO copy can delay another endpoint and local interrupt service. Giving back a request drops the lock and can immediately queue another transfer. | Measure IRQ entry to first byte, completion, rearm and exit separately. Record audio gaps, USB slot misses, bulk completion, termination and disconnect time together. |
| 3 | Storage and memory pressure | A USB-A read can cover 120 KiB or 3,840 cache lines at 32 bytes. Patch 0109 shifts eligible single scatter-list unmapping to the waiting task. USB monitoring changes this path. Directory lookup, writeback and reclaim can still stall sample delivery on either medium. | Compare warm and cold file reads, directory walks and concurrent writes by medium. Correlate long waits with queue lows. Keep a run without USB monitoring. |
| 4 | MIDI handoff | On DIN, 31,250 baud at ten bits per byte gives 320 µs per byte or 960 µs for three bytes without running status. UART2 triggers at one byte. A worker, ALSA wake and reader dispatch can each add delay. USB MIDI uses independent packet clocks. | Timestamp final byte or packet, rawmidi publication, wake, read return and application receipt. Split one-byte clock, controller and bursts. Compare blocking, poll and edge-triggered readers. |

### USB-B occupancy estimate

Assume 260 ns per 16-bit access for sensitivity analysis. At 48 kHz, six frames of 34 channels of packed 24-bit data use 612 bytes per high-speed microframe. Even before setup, status, callbacks or CPU work the following transfers compete for the same bus.

| Payload | Word operations | Illustrative bus time | Share of 125 µs |
| --- | ---: | ---: | ---: |
| One USB MIDI event, 4 bytes | 2 | 0.52 µs | 0.4% |
| Bulk packet, 512 bytes | 256 | 66.56 µs | 53.2% |
| Audio packet, 612 bytes | 306 | 79.56 µs | 63.6% |
| Both large packets serialized | 562 | 146.12 µs | 116.9% |

The last row explains why scheduling matters. FIFO capacity and host phase decide whether a deadline is actually missed. Check 220, 260 and 300 ns and vary arrival phase. The access time is a model parameter. Measure read and write costs separately on the board. For a small event, four redundant control accesses alone would cost twice the payload time.

## Controls already in the tree

* The [launcher](../bootmenu-app/launch-kernel.sh) requests threaded interrupts, IRQ affinity and unbound workers on CPUs 0–2. The [common configuration](../kernel/configs/sp16.config) enables idle dynticks, disables full dynticks and disables RCU callback offload. The two CPU 3 boot arguments cannot enable those absent features. Check effective masks and thread locations. [Audio IRQ placement](../initramfs/rt_audio/sp16-audio-irqs) on CPU 1 and direct SSI interrupt service (0096) are separate opt-ins.
* SDMA patches 0046, 0070, 0086 and 0102 address retirement order, late peers and descriptor reads. [Audio snapshots](../initramfs/rt_audio/sp16-audio-snapshot) expose PCM progress and SSI faults. Take before and after deltas outside the callback.
* Serial MIDI uses the dedicated thread (0169). Rawmidi publication, disconnect and ring updates are covered by 0166, 0192, 0193 and 0195. USB host output has direct submission (0172) and active-cable batching (0194). A lower wake count alone cannot establish a MIDI win.
* Gadget serialization, refill before completion, teardown and bus-event checks are in 0173, 0174, 0180 and 0185. The IN writer (0219) reduces loop work while keeping individual word operations. Preserve its behavior on exact multiples, zero-length transfers, odd tails and callback re-entry.
* FAT lookup (0136–0137) and writeback (0138) address separate costs. File throughput on the gadget, host stick and internal storage needs three separate measurements.

## Paired acceptance runs

1. Pin both trees, config, CPU policy, endpoint layout, instrument scene and negotiated periods. Run idle audio, then add DIN and USB clocks, then each storage workload, then concurrent gadget audio and bulk in each direction. Repeat from multiple start phases. Include an all-active run.
2. Use one monotonic timeline. Split exclusive kernel CPU per block, time runnable but waiting, and application DSP as in the [period budget](AUDIO-PERIOD-BUDGET.md). Keep parallel cores separate. Label missing trace events and repeat with tracing off. Timerlat and osnoise are compiled in. PSI needs explicit enablement.
3. Compare matched payloads and completions before timing. Keep the median, p95, p99, p99.9, peak, threshold counts and misses per workload. A faster mean cannot offset a new audio gap, stalled endpoint, late message, missed deadline or slower file. Include simultaneous reset, disable, delayed queue, short packet, full packet and callback resubmission.
4. Use driver replays for ordering and access counts, ARM execution for instruction cost and board runs for elapsed time, real bus contention and audible behavior. Keep each conclusion tied to its evidence.
