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
It requests **1.8 V only** and requires an active T=0 protocol. There is no automatic
retry at a higher voltage. This combination still needs a physical bench test.

The [SparkFun BOB-00573 schematic](https://cdn.sparkfun.com/datasheets/BreakoutBoards/Sim_Breakout.pdf)
shows a passive socket. The socket alone cannot run this UART probe. Keep raw SIM
contacts off the ESP32 GPIOs. Use the Click's onboard socket for this test.

1. With power off, connect the Click's 3.3 V and 5 V rails and common ground.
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

The probe runs once at boot. It uses 115200 baud, 8N1, bounds the read time to
five seconds, attempts card power-off and holds the reader in reset afterwards.
An access restriction is a terminal result. The probe never submits a PIN.
An absent or unreadable EF.IMSI can also be a card policy or application issue.

## Tests without hardware

Run the four host suites from the repository root. They use synthetic identities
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
| SEC1210 | Card reset data, power sequencing, every truncation of the final identity frame, card changes during waits, stale replies and power-off errors |
| PC/SC | Reader enumeration, protocol selection, exclusive access, disconnect errors and suppression of the identity on both output streams |
| ESP32-S3 | GPIO setup, UART errors, reset and cleanup order, tick counter wraparound, shared timeout and console conflict |

CI runs the normal and sanitizer modes. Coverage mode uses Clang, `llvm-profdata`
and `llvm-cov` and prints the path to an HTML report under `.build/`. The first
summary covers the two core files. The second includes both applications.
The application tests compile the real C sources with fake PC/SC and ESP-IDF
interfaces. The ESP test substitutes the card operation to exercise the UART
callbacks and timing independently. Branch counts include expanded macros.

Bench tests are still needed to check real card compatibility, signal levels,
reset timing and removal during a read. No test in this suite attempts LTE attach.

## Integration boundary

`components/usim` accepts a short APDU transport via `struct usim_reader`. The two
probes share the same directory lookup and identity decoder. Keep blocking card
I/O outside the timing-sensitive LTE task. Further work needs physical timing
measurements, card authentication and explicit provider selection before LTE
attach. Never pass an IMSI with placeholder keys to the SoftSIM loader.

The card exchanges follow [ETSI TS 102 221, sections 11 and 13](https://www.etsi.org/deliver/etsi_ts/102200_102299/102221/17.01.00_60/ts_102221v170100p.pdf)
and [3GPP TS 31.102, sections 4.2.2 and 5.1.1.1](https://www.etsi.org/deliver/etsi_ts/131100_131199/131102/17.07.00_60/ts_131102v170700p.pdf).
The serial transport uses the [MikroE UART framing](https://github.com/MikroElektronika/mikrosdk_click_v2/tree/master/clicks/smartcard2)
with [CCID](https://www.usb.org/sites/default/files/DWG_Smart-Card_CCID_Rev110.pdf)
and the [SEC1210-URT's TPDU exchange mode](https://github.com/LudovicRousseau/CCID/blob/master/src/ccid_serial.c).
