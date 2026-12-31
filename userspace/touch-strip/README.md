# touch-strip: the touch strip without polling

On Linux 6.12 the kernel hands an app the raw registers of the strip's chip, an AD7147, on `/dev/spidev2.0`. Stock's `/dev/cdc_spi2.0`, which reported positions, is gone. This library (`touch-strip.c`, `touch-strip.h`) gives the same status word. It has no dependency but libc and needs no new kernel driver.

**Not run on an SP-16 yet.** It is checked against a model of the chip only (below).

## How it reads

The chip scans its eight pads in 6.144 ms (datasheet, table 10) and pulls INT low after the last one. Stock looks at that line every 3 ms, reads the pads' status in one step and their values in the next, and so reports 3 to 6 ms after the scan.

1. The reader sleeps on a falling edge of INT (GPIO4_IO28), through the kernel's GPIO character device. The kernel stamps the edge, so a report carries the time at which its scan ended.
2. It reads `0x0A`, which lets INT rise again, then `0x08` (pads below their limit) and `0x09` (above it). In that order a scan that ends during the read is seen: it pulls INT low again. The other way round it would be lost until the next one.
3. Only while something touches the strip, it reads the eight results. At the contact it reads the eight values without a finger with them, later when the report is out, for the next scan. So the reports of a moving finger do not wait for them, and none uses a value from before the last look.

Reports of a scan stay coherent because the results are read in the order in which the next scan replaces them. Pad 0 is replaced 0.77 ms after INT, each further one 0.77 ms later.

An edge that nobody answers is the last one, because INT stays low until `0x0A` is read. So after 10 ms without an edge (`wait_ns`) the reader looks at the chip anyway. A lost edge costs one such wait, and with a dead INT line the strip still works, a little later. `unsignalled` counts these looks. A thread that runs late still finds the signal waiting, and its report has the time of that scan.

The library never resets, configures or powers the chip. It takes over what stock's kernel left, and `touch_strip_open()` refuses a chip that is not set up like that. The one register it writes is the one stock also writes: a new calibration, when pads stay below their idle value in three scans with no finger on the strip. After that it reports the strip as untouched if it was not, because nothing is reported while a pad stays low. A chip that stops scanning is reported (`-ETIMEDOUT` after a second), not restarted.

## Transfers

Each register needs its own 32-bit word with its own chip select (SPI mode 3, 1.5 MHz). The library sends all words of a group in one transfer with `SPI_CS_WORD`:

- With the chip select on a GPIO, as in the SP-16 tree now, the kernel splits the transfer into words and raises the GPIO between them, with a 10 us pause.
- With the controller's own select (`ECSPI3_SS0`, as stock and the DJS-1000 tree have it), the controller does that itself and a group is one FIFO fill.

The program is the same for both. In the emulator (below) the second way did less than a quarter of the work. With the GPIO, one message for each register would do 13 % less than the group, because it has no pause.

## Use

```c
struct touch_strip strip;
struct touch_strip_report report;

if (touch_strip_open(&strip, "/dev/spidev2.0") < 0)
	return;
for (;;) {
	int n = touch_strip_read(&strip, &report, 100);         /* sleeps */

	if (n > 0)
		use(report.status, report.time_ns);             /* it has changed */
	else if (n < 0)
		break;                                          /* lift the finger in the app, then try again later */
}
touch_strip_close(&strip);
```

`touch-strip.h` describes the calls and the status bits. Give it a thread of its own, away from the audio thread, and keep the interrupt of `2010000.spi` and the kernel threads of that interrupt and of `touch-strip` on the same core as it. An app that waits for a lift to settle passes the time left as `timeout_ms`. Build it with `-D_GNU_SOURCE`.

For a reader on a timer, close `strip.signal`, set it to -1 and set `wait_ns` to the period.

## Tests

On any Linux computer, against a model of the chip, its INT line and spidev:

```sh
python3 -m unittest tests/test_touch_strip.py
```

On a unit under 6.12, with no app running, `strip-watch` prints the reports of some seconds and what they cost:

```sh
arm-linux-gnueabihf-gcc -static -O2 -mcpu=cortex-a9 -D_GNU_SOURCE -o strip-watch strip-watch.c
```

| Command | Reads |
| :--- | :--- |
| `strip-watch signal 20` | On INT, as the library does |
| `strip-watch timed 20` | Every 3 ms. INT is only noted, for the age of each report |
| `strip-watch blind 20` | Every 3 ms without INT, to compare the CPU time |
| `strip-watch latch 20` | `0x09` twice per scan, for the first question below. Touch and lift some times |

## In an emulator

Linux 6.12 from this repository (`main` at 61883e1e) in QEMU, with a timed model of the SPI controller and of the chip, one core and the other work of a strip thread's core: a panel reader, a worker and a 60 Hz screen thread. Twelve runs of 10 seconds each, 276 contacts, jumps and lifts. **QEMU has no caches and no real strip, so this compares readers and says nothing about times on a unit.**

Median / 95 % / 99 %, in milliseconds. The first column is for a moving finger:

| Reader | Report after its scan | Contact | Jump, until the position is right | Lift |
| :--- | :--- | :--- | :--- | :--- |
| Stock's steps, every 3 ms | 5.27 / 6.67 / 6.81 | 10.7 / 15.6 / 17.2 | 10.5 / 19.9 / 22.1 | 20.0 / 23.9 / 24.9 |
| Timer, 3 ms | 2.40 / 3.77 / 3.90 | 6.5 / 11.2 / 12.2 | 10.4 / 15.1 / 15.5 | 10.5 / 14.5 / 15.0 |
| Timer, 1 ms | 1.41 / 1.86 / 1.93 | 6.8 / 10.7 / 12.1 | 9.4 / 12.9 / 13.8 | 8.3 / 11.9 / 12.9 |
| INT | 0.54 / 0.64 / 0.65 | 6.3 / 10.5 / 11.6 | 8.7 / 17.0 / 18.3 | 13.1 / 17.0 / 17.8 |
| INT, controller's own select | 0.31 / 0.40 / 0.42 | 5.9 / 10.1 / 11.1 | 8.5 / 16.8 / 18.1 | 13.1 / 17.0 / 17.7 |

What each adds per second, with a finger on the strip most of the time:

| Reader | Threads woken | Interrupts | Million instructions | The same, untouched |
| :--- | ---: | ---: | ---: | ---: |
| Stock's steps, every 3 ms | 8,424 | 5,536 | 39.9 | 6.7 |
| Timer, 3 ms | 9,799 | 6,401 | 53.8 | 18.9 |
| Timer, 1 ms | 16,994 | 10,959 | 90.8 | 56.3 |
| INT | 8,311 | 5,255 | 45.0 | 10.2 |
| INT, controller's own select | 2,155 | 990 | 10.0 | 4.8 |

- **INT woke the reader for each of 19,536 scans.** No scan was missed and no result came from the next one. Stock's steps missed 6 % of the scans.
- **Most of the time from a contact to its report is the scan itself**, so INT gains little there against a timer. It gains a steady age and less work.
- **Lifts and jumps depend on the first question below.** The table is for a chip that keeps a pad's bit until it is read. A timer reads the bits more often and so sees a lift sooner, but it also lost light touches for one scan (3 ms: in 2 of 59 strokes, 1 ms: in 11, INT: in none). If the chip does not keep them, a lift takes 7.0 ms with INT and 7.9 ms with the 3 ms timer.
- **With lost edges, a line that stays low, a dead line, a chip that pauses and a core that is busy for 15 ms** the reader went on by itself. With a dead line a report is 3.6 ms old (99 %: 6.7 ms).

## Open until it has run on the chip

- **Lifts.** The datasheet does not say whether `0x09` shows the last scan or keeps a pad's bit until it is read. In the second case a reader that looks once per scan, as this one and stock's do, sees a lift one scan (6 ms) late, and a light touch holds better. Reading `0x09` twice in one transfer would then show the lift 6 ms sooner (13.1 to 7.0 ms in the emulator), but light touches would break off for one scan as with a timer.
- **The values without a finger.** The datasheet says that the chip leaves them alone while something is near, but calibrates itself anew if that lasts. The first scan after that is read with the values from before.
- **INT on 6.12.** Stock uses the line as a level. Its edges as interrupts have not been seen on a unit.
- **Speed of the scan.** The chip's clock may be off by 4 %.

## Sources

Registers, setup, the position arithmetic and the calibration rule come from the AD7147 datasheet (Rev. D) and stock's published driver (`cdc_spi.c`, GPL-2.0). [Field notes, section 5](../../docs/sp16-field-notes/panel-and-touch-strip.md) has the wiring.
