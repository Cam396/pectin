# The Raspberry Pi 5 header on macOS

Use the 40-pin header for GPIO, UART, I²C and SPI. The [shared configuration](../config/config.txt) enables UART0, I²C1 and SPI0 on the standard Pi 5. The separate debug connector carries the console.

**GPIO uses 3.3 V logic.** Power down before changing wiring. Match physical positions against the [Raspberry Pi pinout](https://www.raspberrypi.com/documentation/computers/raspberry-pi.html#gpio). Software uses GPIO numbers.

| Signal | GPIO numbers | Physical pins |
| --- | --- | --- |
| UART0 TX, RX | 14, 15 | 8, 10 |
| I²C1 SDA, SCL | 2, 3 | 3, 5 |
| SPI0 MOSI, MISO, clock | 10, 9, 11 | 19, 21, 23 |
| SPI0 CE0, CE1 | 8, 7 | 24, 26 |
| GPIO17 example | 17 | 11 |

## Controller discovery

On the Pi, use IORegistry to check which controllers are available. System Information can show an empty SPI section even when the controller is active.

```sh
ioreg -r -c PectinRP1 -w0 -d 2 -l
```

| Controller | IOService class | What to check |
| --- | --- | --- |
| GPIO | `PectinRP1GPIO` | `GPIOPinMask`, `ReservedGPIO`, `ConflictGPIO` and `EdgeInterrupts` |
| UART | `PectinRP1Serial` | Enabled ports and their serial device paths |
| I²C1 | `PectinRP1I2C` | `ClockFrequency` in Hz |
| SPI0 | `PectinRP1SPI` | `ChipSelectMask`, with bit 0 for CE0 and bit 1 for CE1 |

If a controller is missing, check the following settings in the target board’s `config.txt`. A value of `off` disables the interface. Changes take effect at startup. Follow the [boot volume procedure](runtime.md#restarting-a-test-board) before restarting.

```ini
dtparam=uart0=on
dtparam=i2c_arm=on
dtparam=spi=on
```

A controller entry confirms availability of the bus. A `PectinRP1Peripheral` entry describes a device declared by the firmware. Neither establishes that a peripheral is connected or responding. Device-specific protocols still need a client or driver.

## Serial

### Choose the port in `BOOT/config.txt`

Open `/dev/cu.uart0` in a macOS serial application for an outgoing connection. The corresponding terminal device is `/dev/tty.uart0`. Use matching settings at both ends. The tested settings are 115200 baud, 8 data bits, no parity and 1 stop bit.

All supported boards default to the dedicated **UART10** debug console at 115200 baud, 8N1. The Pi 5 has a three-pin debug connector. On other boards, check whether the connector is fitted and accessible. The CM5 also exposes the signals on [test points](https://datasheets.raspberrypi.com/cm5/cm5-datasheet.pdf). GPIO14 and GPIO15 carry a separate UART0.

To move diagnostics to the 40-pin header, check that GPIO14 and GPIO15 are free. Uncomment both console settings in your board’s section of `config.txt`. On the standard Pi 5, also comment out `dtparam=uart0=on`. The Pi 500 and 500+ section would look like this.

```ini
[pi500]
enable_rp1_uart=1
dtparam=uart0_console=on
```

The [firmware setting](https://www.raspberrypi.com/documentation/computers/config_txt.html#enable_rp1_uart) initializes UART0. The device tree parameter selects it as the console. With this choice, pectin reserves GPIO14/15 and omits the UART0 serial port from macOS. Enabling the port alone with `dtparam=uart0=on` leaves the console on UART10.

### Choose the messages in `BOOT/cmdline.txt`

Keep the file on one line. Preserve the existing `root=PARTUUID=…` value. New installations use verbose logging.

| Options on the same line as the root selection | Serial output after firmware handoff |
| --- | --- |
| `console=serial0,115200` | Verbose output including the macOS kernel console |
| `console=serial0,115200 quiet` | Brief startup messages and error reports |
| No serial console option | No pectin serial output |

Reboot after editing. You can use the same kernel for all three settings. Verbose output can slow startup because the kernel waits for the UART to transmit each message. This is a diagnostic output channel only. It does not provide a login shell.

Firmware logging is independent. The supplied `config.txt` sets [`uart_2ndstage=1`](https://www.raspberrypi.com/documentation/computers/config_txt.html#uart_2ndstage). Set it to `0` to disable those firmware messages. The EEPROM has a separate `BOOT_UART` setting.

At startup pectin reads the firmware's device tree and the [kernel command line](https://www.raspberrypi.com/documentation/computers/config_txt.html#enable_uart) in `/chosen/bootargs`. It accepts `serial0` or the [name supplied by firmware](https://forums.raspberrypi.com/viewtopic.php?t=361858) for the selected port (`ttyAMA10` or `ttyAMA0`) at 115200 baud. If the selected transmitter is disabled, output stays off. Selecting the GPIO console reserves its pins even with logging off. Remove the two GPIO console settings to use UART0 for applications again.

## GPIO, I²C and SPI

Applications use [RP1IO.h](../drivers/gpio/RP1IO.h) and IOKit. Anyone can query controller inventory. Pin operations and bus transfers require root. Serial ports use ordinary macOS device permissions.

1. Match the desired controller with `IOServiceMatching` using `RP1_GPIO_SERVICE`, `RP1_I2C_SERVICE` or `RP1_SPI_SERVICE`.
2. Open connection type 0 with `IOServiceOpen`. Send a zero-initialized `RP1Request` with `version = RP1Version` using `IOConnectCallStructMethod`. Allow space for a full `RP1Reply`.
3. Call `RP1Inventory` before using the controller. Close the connection when finished. The [sample client](../tests/pi/header_io.c) shows complete calls.

### GPIO and interrupts

GPIO0 and GPIO1 are reserved for identification. Enabled interfaces reserve their pins. In a mask, bit *n* represents GPIO *n*.

Claim a pin with `RP1Claim` as an input with an optional pull or an output with its initial level. Claims are exclusive. Use `RP1Read` and `RP1Write` for pin access. `RP1Release` or closing the connection restores the previous configuration.

For a claimed input, call `RP1Watch` with `level = 1` to enable edge interrupts. `RP1Edges` reads and clears the rising and falling counts. Set `timeoutMs` to zero for an immediate read or 1–1000 to wait. Repeated edges can merge before the hardware acknowledges them. Call `RP1Watch` with `level = 0` to stop.

### Bus transfers

| Operation | Addressing and timing | Transfer limits |
| --- | --- | --- |
| `RP1I2CTransfer` | 7-bit addresses `0x08`–`0x77`, 100 or 400 kHz as configured by firmware | Up to 256 bytes each way. A combined write and read uses a repeated start. An address NACK returns `kIOReturnNoDevice`. |
| `RP1SPITransfer` | CE0 or CE1, modes 0–3. Honor the declared device mode and clock limit. | Equal read and write counts of 1–256 bytes. Chip select stays active throughout the transfer. The reply reports the actual clock. |

See [hardware results](status.md#networking-and-peripherals) for the limits of the UART, I²C and SPI tests. The UART test used internal loopback. The I²C and SPI tests ran without external peripherals.
