# Physical USIM probe

The probe checks whether a physical card exposes a readable subscriber identity (IMSI).
It selects the first USIM listed in the card directory, reads the identity into RAM,
validates it and clears it. Success prints `USIM identity read OK.` without the digits.
There are no PIN attempts, file updates, authentication commands or radio operations.
Selecting an application can change which USIM the card remembers as last selected.
Use a test card you control.

The existing LTE apps still use SoftSIM. They do not automatically select a reader
or switch identities. A successful probe is only a reader and card check.

## Mac with a PC/SC reader

Use a contact smart-card reader that supports the card's voltage and form factor.
From the repository root, build the command-line probe and list the readers.

```sh
mkdir -p .build
cc -std=c11 -Wall -Wextra -Icomponents/usim/include scripts/usim_probe.c \
  components/usim/usim.c -framework PCSC -o .build/usim_probe
.build/usim_probe --list
.build/usim_probe --reader "exact name from the list"
```

Only `--reader` opens a card. It requests exclusive access for the duration of the
probe. On Linux with pcsc-lite development headers, replace `-framework PCSC` with
`$(pkg-config --cflags --libs libpcsclite)`.

## ESP32-S3 and Smart Card 2 Click

The experimental UART adapter targets the single-slot SEC1210-URT on the
[MikroE Smart Card 2 Click](https://www.mikroe.com/smart-card-2-click).
It requests **1.8 V only**. Before sending any application command, it checks that
the card's answer to reset (ATR) explicitly lists Class C and T=0, and that the
reader reports active T=0 with the matching convention. A missing voltage
declaration, a 3 V-only card or T=1 alone stops the run. There is no retry at a
higher voltage. A PC/SC reader may choose a different voltage or protocol.

The [SparkFun BOB-00573 schematic](https://cdn.sparkfun.com/datasheets/BreakoutBoards/Sim_Breakout.pdf)
shows a passive socket. The socket alone cannot run this UART probe. Keep raw SIM
contacts off the ESP32 GPIOs. Use the Click's onboard **2FF mini-SIM** socket.

1. With power off, connect the Click's 3.3 V and 5 V rails and common ground.
   The PWR LED runs from 3.3 V. Verify the reader's separate 5 V supply.
   Use 3.3 V logic on the ESP32-S3. Follow the
   [board schematic](https://download.mikroe.com/documents/add-on-boards/click/smart_card_2_click/Smart_Card_2_Click_Schematic_v100.pdf).
2. Connect ESP UART1 TX to reader RX, UART1 RX to reader TX and one output GPIO
   to reader RST. Choose free pins for your board, avoiding flash, PSRAM, console
   and strapping pins. Keep the console on UART0 or USB.
3. Use a known 1.8 V-compatible test USIM. With ESP-IDF active, build this app alone.

```sh
cd apps/usim_probe
idf.py set-target esp32s3
idf.py menuconfig
# Set the three GPIOs under Hardware SIM probe. All default to -1 (disabled).
idf.py build
```

The probe runs once at boot using 115200 baud, 8N1. UART transfers share a
five-second budget after the reset delays. Power-off gets a separate 250 ms
budget, even after a timeout. The driver waits for each UART write to drain
and checks the power-off reply. The app attempts to hold the reader in reset
even if shutdown fails. A shutdown failure invalidates an otherwise successful read.
An access restriction is a terminal result. The probe never submits a PIN.
An absent or unreadable EF.IMSI can also be a card policy or application issue.

## Tests without hardware

Run the five host suites from the repository root. They use synthetic identities
and simulated hardware. No card reader, serial port, credentials or ESP-IDF
installation is needed.

```sh
scripts/test_usim.sh
CC=clang scripts/test_usim.sh sanitize
scripts/test_usim.sh coverage
```

| Suite | Checks |
|---|---|
| USIM | Exact command sequences, directory bounds, identity digits and padding, access denial, retry and response-size limits |
| SEC1210 | Voltage and protocol declarations, corrected record lengths, truncated reads, removal, stale replies and complete serial errors through power-off |
| T=0 framing | All short command lengths from 5 to 260 bytes, including 39 bytes, and rejection of malformed and oversized inputs |
| PC/SC | Reader enumeration, protocol selection, exclusive access, disconnect errors and suppression of the identity on both output streams |
| ESP32-S3 | GPIO setup, partial FIFO writes, drain failures, reset order, clock wraparound, both deadlines and console conflict |

CI runs the normal and sanitizer modes. Coverage mode uses Clang, `llvm-profdata`
and `llvm-cov` and prints the path to an HTML report under `.build/`. The first
summary covers the two core files. The second includes both applications.
The application tests compile the real C sources with fake PC/SC and ESP-IDF
interfaces. The ESP test isolates UART timing. The SEC1210 suite also runs the
probe with the real transport and USIM parser connected to a simulated UART.
Branch counts include expanded macros.

## Bench checks still required

1. With the radio off, check card supply, clock, reset and UART timing against the
   board specifications using a known Class C T=0 test USIM.
2. Verify repeated cold starts and identity reads without recording subscriber
   data. Confirm the card supply switches off after each run.
3. Check removal and loss of UART responses during a read. Confirm bounded
   shutdown and verify the reset fallback when the reply never arrives.

No test in this suite attempts LTE attach.

## Integration boundary

`components/usim` accepts a short APDU transport via `struct usim_reader`. The two
probes share the same directory lookup and identity decoder. The UART adapter
frames short T=0 case 2 and 3 commands. The 39-byte regression uses dummy data.
The app still reads identity only and ends its card session. Keep blocking card
I/O outside the timing-sensitive LTE task. Further work needs physical timing
measurements, card authentication and explicit provider selection before LTE
attach. Never pass an IMSI with placeholder keys to the SoftSIM loader.

The card exchanges reference [ETSI TS 102 221, sections 6, 11, 13 and Annex D](https://www.etsi.org/deliver/etsi_ts/102200_102299/102221/17.01.00_60/ts_102221v170100p.pdf)
and [3GPP TS 31.102, sections 4.2.2 and 5.1.1.1](https://www.etsi.org/deliver/etsi_ts/131100_131199/131102/17.07.00_60/ts_131102v170700p.pdf).
The serial transport uses the [MikroE UART framing](https://github.com/MikroElektronika/mikrosdk_click_v2/tree/master/clicks/smartcard2)
with [CCID](https://www.usb.org/sites/default/files/DWG_Smart-Card_CCID_Rev110.pdf)
and the [SEC1210-URT's TPDU exchange mode](https://github.com/LudovicRousseau/CCID/blob/master/src/ccid_serial.c).
