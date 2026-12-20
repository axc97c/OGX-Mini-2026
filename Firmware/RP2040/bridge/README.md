# RetroAutomation controller bridge (Pico 2 W)

A Pico 2 W that the RetroAutomation launch service drives over Wi-Fi. It is a **virtual controller + button presser**, not a game launcher: the service decides what to press (including the magic launch frame the patched menus look for, RetroAutomation `README.md` §6) and watches for the menu's rumble ack. It also pulses the PC817 opto board (console power/reset buttons), senses whether N64, PS2, Dreamcast and the OG Xbox are powered, and can appear as a wired Switch Pro Controller to wake a docked Switch.

Standalone Pico SDK project inside our fork of OGX-Mini-2026; it doesn't change OGX's own build (the only shared-file edit is a backwards-compatible tweak to `MapleBus`, below).

**Status (16 Dec 2026): built, not yet run on hardware.** All four controllers, 8 opto lanes, power-sense and the TCP interface are in this first slice:

| Output | Port | Code | Ack counter |
|---|---|---|---|
| N64 | port 4 | new joybus PIO + standard pad + virtual rumble pak | rumble-pak write |
| PS2 | port 2 | OGX's PS1PS2 driver (DualShock, analog) | motor on (after the console maps motors with 0x4D) |
| Dreamcast | port D | OGX's MapleBus + controller + virtual vibration pack | vibration command |
| Switch | Pico USB → dock | OGX's Pro Controller emulation (C port, no IMU/HD rumble) | – (wake only) |

## Decisions (agreed 16 Dec 2026)

| # | Decision |
|---|---|
| 1 | Lives in our fork of OGX-Mini-2026 ([axc97c/OGX-Mini-2026](https://github.com/axc97c/OGX-Mini-2026)), reusing its PS2, Dreamcast and Switch Pro drivers. The N64 joybus code is new: OGX's bit-bangs reception and ignores rumble-pak reads/writes, which the ack needs. |
| 2 | Board: **Pico 2 W** (RP2350, `PICO_BOARD=pico2_w`): 3 PIO blocks (96 instructions). A Pico W (64) can't hold Wi-Fi + the Dreamcast programs. |
| 3 | Interface: plain-text lines over TCP, **controller-level** commands ("on N64 press these buttons for X ms"), named-button and raw-byte forms. |
| 4 | **One wired controller at a time, enabled on command.** N64, PS2 and Dreamcast stay wired; a press loads that console's PIO program and the port answers polls; when the press ends the port goes silent and the pins go high-Z (the console sees an empty port). All three can't be resident at once (N64 14 + PS2 14 + Dreamcast 58 + Wi-Fi ≤7 instructions, and each driver owns core 1). The Switch pad, opto lanes and Wi-Fi don't use console PIO and are always available. |
| 5 | **Power-sense** (controller-port supply pin → GPIO) on N64, PS2 and Dreamcast: shown in `status` and used as a guard (no press on a powered-off console; a press ends if the console turns off). The OG Xbox has a status-only sense line (`xbox:on/off`, GP13). Other consoles' state comes from LAN checks. |
| 6 | All 8 opto lanes driven directly from GPIO. |
| 7 | Switch: the Pico appears as a **wired Pro Controller** on the dock's USB only while needed (`usb on` … `usb off`, a software detach). A press while the host is suspended sends a USB remote wakeup; whether that wakes a sleeping docked Switch is the thing to test. |
| 8 | Hardware on **stripboard**: Pico in header sockets, one JST-XH connector per cable with a unique pin count (ESP32 power 2, N64 3, Dreamcast 4, OG Xbox 5, PS2 7, opto 9) so cables can't be swapped; 5 V in is a screw terminal. |

## Commands

**Source of truth:** RetroAutomation `README.md` §6 ("Pico bridge interface"), which also defines the launch frame, the launch handshake and the opto lane assignments. This section is a copy for working on the firmware: change the interface there first, then here.

TCP port **4380**, one command per line, one reply line: `ok`, `pong`, `ok …` for status, or `err <reason>`. LAN only, no auth. Up to 4 clients at once, each with its own line buffer; a fifth connection replaces the one idle longest. Names are case-insensitive.

| Command | Meaning |
|---|---|
| `ping` | → `pong` |
| `status` | → `ok active=n64 rumble=n64:3,ps2:0,dc:0 power=n64:on,ps2:off,dc:off,xbox:off usb=mounted opto=1` |
| `press <console> [buttons…] [axis=N…] [ms=N]` | Hold these for `ms` (default 100, max 60000), then release. Wired consoles (`n64`, `ps2`, `dc`): the port answers polls only during the press, and a press on another wired console replaces it. `switch`: needs `usb on`; the pad returns to neutral but stays attached. `press n64 ms=5000` = neutral pad plugged in for 5 s. **PS2:** the console only finds a newly plugged pad after ~0.75 s and polls it from ~1 s (measured 19 Dec 2026), so a short press from an idle port is never seen: hold a neutral pad first (`press ps2 ms=3000`, wait ≥ 1.5 s), then send the buttons while it is still active, or make a cold press ≥ 1.5 s. |
| `raw <console> <hex> [ms=N]` | Same, with the exact report bytes (layouts below). |
| `release <console>` | End the press now. |
| `usb on` / `usb off` | Attach / detach the Switch Pro Controller on the Pico's USB port. |
| `pulse <lane 1–8> <ms>` | Opto pulse, max 2000 ms. Lanes can overlap. |

`status` fields: `active` = wired port answering (or `none`); `rumble` = ack counters since boot; `power` = power-sense (`xbox` is status only: no guard, the Xbox has no wired port); `usb` = `off`, `on` (attached, not configured yet), `mounted` or `suspended` (host asleep), plus `,pressing`; `opto` = lanes currently pulsing; `n64io` = N64 joybus diagnostics since boot: data line level now (`hi` idle; stuck `lo` = a reply hung), commands received by type (`info`, `poll`, `pak`, `other` with the last unknown byte), `nostop` = stop bit not found, `tx` = replies sent (should equal info + poll + pak); `dcio` = Dreamcast Maple diagnostics since boot: SDCKA/SDCKB levels now (`a`, `b`; `hi` idle), good reads (`rx`), failed reads by reason (`crc`, `miss`, `tmo`), frames not answered (`other`), the last frame's command and recipient (`last:09>E0` = get condition to port D's controller), replies sent (`tx`, should equal `rx` − `other`) and refused (`txfail`, a line wasn't idle); `ps2io` = PS2 diagnostics since boot: SEL/CLK/CMD levels now (`hi` idle), transactions seen (`edges`, SEL rising), restarts that came after SEL had already dropped again (`late`, should stay 0), transactions addressed to the pad (`hdr`, first byte 0x01) or to something else (`other`, with the last such byte), the last command byte (`last`, 42 = poll), polls answered (`polls`) and the longest main-loop gap while the port was active (`gap`). `fw` = firmware version (build time, `yyddd.hhmm`).

Errors include `console off` (power-sense low), `usb off`, `updating` (a Wi-Fi firmware upload is being written), `unknown button`, `axis out of range`, `bad ms`.

**Buttons and axes**

| Console | Buttons | Axes | Raw bytes |
|---|---|---|---|
| `n64` | `A B Z START DU DD DL DR L R CU CD CL CR` | `x y` −128..127 | buttons1, buttons2, x, y |
| `ps2` | `SELECT L3 R3 START UP RIGHT DOWN LEFT L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE` | `lx ly rx ry` −128..127 (0 = centre) | buttons ×2 (active low), RX, RY, LX, LY |
| `dc` | `A B C D X Y Z START UP DOWN LEFT RIGHT` | `x y x2 y2` −128..127, `lt rt` 0..255 | buttons ×2 (LE, active low), RT, LT, X, Y, X2, Y2 |
| `switch` | `A B X Y L R ZL ZR MINUS PLUS HOME CAPTURE L3 R3 UP DOWN LEFT RIGHT` | `lx ly rx ry` −128..127 (12-bit, 0x800 + v×16) | buttons ×3, left stick ×3, right stick ×3 |

**Rumble counters** (the patched menus' launch ack): N64 counts rumble-pak writes of nonzero data to 0xC000 (the port reports a pak inserted; reads at 0x8000 return the rumble-pak ID 0x80). PS2 counts a motor turning on (off → on) in the poll command bytes, using the motor map the console set with command 0x4D, so the OPL patch must enable the actuators (libpad `padSetActAlign`). Dreamcast counts vibration-pack SET_CONDITION commands with a nonzero effect; the port reports a vibration pack as sub-peripheral 1 (its device-info values are unverified against a real pack). The service reads `status` before and after a launch frame; an increase is the ack.

Example launch from the service (frame bits illustrative; the service computes them per RetroAutomation §6):
```
status                                          -> note rumble n64 count
press n64 DU DD DL DR A L CL B x=37 y=16 ms=10000
status                                          -> repeat until the count goes up, or give up at 10 s
release n64
```

Example Switch wake: `usb on`, wait for `usb=mounted` or `usb=suspended`, `press switch HOME ms=300`, check the TV/HA, then `usb off`.

## Pinout (Pico 2 W)

GP23/24/25/29 belong to the Wi-Fi chip. Power-sense inputs need an **external 100 kΩ pull-down** (the RP2350's internal pull-down can latch an input at ~2 V, erratum E9). Data lines need no extra resistors (OGX wires them direct). Plug pin numbers are from OGX's [GPIO pinout doc](../docs/GPIO_Output_Pinout_and_Mappings.md); confirm with a multimeter on each cut cable. **N64 checked 18 Dec 2026** on our extension cable, facing the console port: left = GND (black), centre = data (white), right = 3.3 V (red).

| GPIO | Use | Plug pin | Connector |
|---|---|---|---|
| GP0 / GP1 | UART debug TX / RX (115200) | | header |
| GP2 | N64 data (port 4) | 2 (centre; white on our extension cable) | N64, 3-pin: data, 3.3 V sense, GND |
| GP3 | N64 power-sense: 3.3 V → 1 kΩ → GP3, 100 kΩ to GND | 1 (3.3 V, right; red), GND = 3 (left; black) | N64 |
| GP4 | PS2 DAT | 1 | PS2, 7-pin, top to bottom on the board (J3): DAT, CMD, GND, SEL, CLK, ACK, 3.3 V sense |
| GP5 | PS2 CMD | 2 | PS2 |
| GP6 | PS2 SEL (ATT) | 6 | PS2 |
| GP7 | PS2 CLK | 7 | PS2 |
| GP8 | PS2 ACK | 9 | PS2 |
| GP9 | PS2 power-sense: 3.3 V → 1 kΩ, 100 kΩ to GND. **Never** pin 3 (~7.6 V motor). | 5 (3.3 V), GND = 4 | PS2 |
| GP10 / GP11 | Dreamcast SDCKA / SDCKB (port D, must be consecutive) | 1 / 5 | DC, 4-pin: A, B, 5 V sense, GND |
| GP12 | DC power-sense: 5 V → 10 kΩ → GP12, 22 kΩ to GND (divider, ~3.4 V; 20 kΩ also fine) | 2 (5 V), GND = 3 | DC |
| GP13 | OG Xbox power-sense: a 5 V rail live only while running → 10 kΩ → GP13, 22 kΩ to GND (as DC) | TRS ring at the Xbox, GND = sleeve | Xbox, 5-pin: 5 V sense, GND, (empty), button E, button C |
| GP16–GP22, GP26 | Opto lanes 1–8 in this order: 1 OG Xbox power (GP16; output terminals wired on to the Xbox 5-pin), 2 N64 reset (GP17), 3–7 spare, 8 PS2 power (GP26; 500 ms toggles on and standby) | | Opto, 9-pin: lanes 1–8, GND |
| GP14, 15, 27, 28 | Spare | | |
| VSYS / GND | 5 V in through a Schottky diode, ORed with the dock's USB VBUS by the Pico's own diode | | Power in, screw terminal |
| VSYS / GND | Out to the Bluetooth wake ESP32, so it runs from either source (470–1000 µF at the ESP32 end) | | ESP32, 2-pin |
| USB | Switch dock (Pro Controller). Debug log is on UART. | | micro-USB cable |

PIO use: Wi-Fi claims **PIO2** at boot (6 instructions; the SDK searches from the highest block down); N64 (14) or PS2 (14), one at a time, also land in PIO2's free slots; Dreamcast's Maple programs (29 + 29) are pinned to PIO0/PIO1 and stay loaded after first use (IRQs on core 0). Pinning Maple to PIO2 (as first built) put its input program on top of Wi-Fi's, and start sequences were never detected. Opto polarity defaults to active-high (GPIO high = button pressed); if the board's inputs are active-low, build with `-DOPTO_ACTIVE_HIGH=0` (add to `target_compile_definitions`).

## Build and test

Everything runs in Docker (`Dockerfile`: Ubuntu 24.04, ARM GCC 13, Pico SDK 2.1.0, picotool). The firmware build also compiles OGX's `MapleBus`, so mount `Firmware/RP2040`. From `Firmware/RP2040/bridge` in PowerShell:

```powershell
docker build -t retro-bridge-build .
docker run --rm -v "${PWD}:/src" retro-bridge-build sh test/run.sh
docker run --rm -v "${PWD}/..:/src" -w /src/bridge retro-bridge-build sh -c 'cmake -S . -B build -G Ninja -DWIFI_SSID="<ssid>" -DWIFI_PASSWORD="<password>" && cmake --build build'
```

To make the partition table UF2 (needed once, see "Wi-Fi updates"):

```powershell
docker run --rm -v "${PWD}:/src" -w /src retro-bridge-build /opt/picotool/picotool/picotool partition create pt.json build/pt.uf2
```

The second command runs the host unit tests (parser and report bytes for all four pads, N64 pak CRC/ID/rumble, PS2 motor detection). The third gives `build/retro_bridge.uf2`. The Wi-Fi password ends up in `build/` (git-ignored); don't commit it. From Git Bash, prefix `docker run` with `MSYS_NO_PATHCONV=1` and use `$PWD`.

Code:
- Host-tested: `src/command.c` (parser, pad layouts), `src/n64_pak.c`, `src/ps2_rumble.c`.
- Hardware only: `src/joybus.pio` + `src/n64_port.c` (N64), `src/ps2/` (PS2: copy of OGX's PS1PS2 driver, pins moved to GP4–8, PIO claimed dynamically, start/stop, rumble counter, `ps2io` diagnostics, controller state initialised once instead of on every per-transaction restart so the motor map survives), `src/dc_port.cpp` (Dreamcast, using OGX's `src/USBHost/GPIOHost/dreamcast_host/MapleBus.cpp`), `src/switch_usb.c` (Switch, TinyUSB), `src/main.c` (Wi-Fi, TCP, opto, power-sense).
- Shared-file edit: `MapleBus` gained `stop()`, overridable `MAPLE_OUT_PIO`/`MAPLE_IN_PIO` and IRQ numbers derived from them (OGX's defaults unchanged), and enables/clears the IRQ flag its own state machine raises (`irq 0 rel` = flag 0 + SM index; it used to enable flag 0 and clear flag 1, which works only on SM0).
- Wi-Fi updates: `src/ota.c`, adapted from pico-examples `pico_w/wifi/ota_update` (BSD-3-Clause); `tools/ota_update.py` is that example's sender, unchanged.
- Licence: the PS2 driver is GPL-3.0 (from PicoGamepadConverter), so the bridge firmware is GPL-3.0 as a whole; the rest of OGX is MIT.

## Wi-Fi updates

The standard RP2350 A/B scheme from pico-examples `pico_w/wifi/ota_update`: `pt.json` splits the flash into two 2000 KB partitions, Bridge A and Bridge B, linked as an A/B pair. An upload to TCP port **4242** goes into the one not running, then the Pico reboots into it (`release` of any wired port first; presses during the upload get `err updating`).

- **Version:** each build is versioned by its build time (`yyddd.hhmm`, shown as `fw=` in `status`); the bootrom boots the higher-versioned of the two partitions, so the newest build stays chosen across power cycles.
- **Try Before You Buy:** builds are TBYB images. After an update the new image must call `rom_explicit_buy` within ~16 s; it does so once Wi-Fi is up. If it crashes or can't join Wi-Fi, the bootrom goes back to the previous image on the next boot (a watchdog reboot after the timeout).
- **First install (once, over USB):** BOOTSEL, copy `build/pt.uf2` (the partition table; with no app in either partition yet, the drive comes back), then copy `retro_bridge.uf2`. After that, no more BOOTSEL.
- **Update:** build as above, then from `Firmware/RP2040/bridge`:
  ```powershell
  docker run --rm -v "${PWD}:/src" -w /src retro-bridge-build timeout 120 python3 tools/ota_update.py <pico ip> build/retro_bridge.uf2
  ```
  `timeout` because the script waits forever if the Pico drops the upload. It prints `upload completed` (about 5 s); ~10 s later `status` shows the new `fw=`. An image built for the wrong board or bigger than a partition is refused.
- No auth, like the command port: anything on the LAN can upload firmware.

## Hardware test checklist

Nothing here writes to a console, SD card or HDD. Don't connect a console until steps 1–4 pass. Connect one console cable at a time at first.

**Bench (no consoles)**
1. **Flash**: hold BOOTSEL, plug the Pico into the PC, copy `retro_bridge.uf2` to the `RP2350` drive. Unplug.
2. **Power and Wi-Fi**: power from the PSU into VSYS only. The onboard LED comes on when Wi-Fi is up. Find the IP in the router's DHCP list (hostname `retro-bridge`) and reserve it, or read the UART log on GP0 (`wifi: link 3 ip …`).
3. **Commands**: from PowerShell:
   ```powershell
   $c = [Net.Sockets.TcpClient]::new('<pico ip>', 4380); $s = $c.GetStream(); $w = [IO.StreamWriter]::new($s); $r = [IO.StreamReader]::new($s); $w.AutoFlush = $true
   $w.WriteLine('ping'); $r.ReadLine()      # pong
   $w.WriteLine('status'); $r.ReadLine()    # power=n64:off,ps2:off,dc:off,xbox:off usb=off opto=none
   ```
4. **Opto lanes**: board connected, nothing across its outputs. `pulse 1 500` → lane 1's LED lights for 0.5 s and the output conducts (multimeter continuity). If it's on when idle and off during the pulse, rebuild with `OPTO_ACTIVE_HIGH=0`. Repeat for lanes 2–8, then try two at once (`pulse 1 2000`, `pulse 8 2000`).

**N64 (port 4, Altra64 frame build from RetroAutomation `n64/README.md`; steps 5–8 passed 19 Dec 2026)**

5. Wire the cut cable (table above), plug into **port 4**. N64 off → `status` `n64:off`, `press n64 A` → `err console off`. On → `n64:on`.
6. On the file list: `raw n64 AF200020 ms=5000` (ping) → Altra64's debug box shows `MC` and `cmd2 … ping acked`, `rumble=n64:` goes up once (by 3) for the whole hold, and `n64io` shows `poll` = `tx` with `line:hi` afterwards. Proves the poll reply, the frame decoder and the ack.
7. `raw n64 6F1A0210 ms=15000` (launch line 2, toggle 1; other lines: RetroAutomation §6) → ack within ~0.5 s, then `release n64` → the game boots and sees an empty port 4. Line 1000 (`CF12E813`) acks in ~1.5 s (the menu reads `launch.idx` line by line).
8. Refusals: one CRC bit flipped (`raw n64 8F1E2510`) → debug box `M-` / `no frame`; a missing line (`raw n64 2F05A01F` = line 4000) → `no line 4000 in launch.idx`. Neither changes `rumble=`.
9. Reset: opto lane 2 across the N64 reset switch, `pulse 2 200` → resets. ✅ 20 Dec 2026, after adding a 1 kΩ in parallel with the lane's 3 kΩ input resistor: the HY-M158 board doesn't switch from 3.3 V as built (RetroAutomation §6).

**PS2 (port 2, stock OPL is fine for these)**

10. Wire the cable, plug into **port 2**. Power-sense as step 5 (`ps2:on/off`). Our extension cable (checked 19 Dec 2026 by meter, console on): Brown = DAT (1), Orange = CMD (2), Grey = motor (3, read 8 V: insulated, not connected), Black = GND (4), Red = 3.3 V (5), Yellow = SEL (6), Blue = CLK (7), Green = ACK (9); pin 8 has no wire. J3 top to bottom: Brown, Orange, Black, Yellow, Blue, Green, Red.
11. In a game that reads player 2 (OPL's own menu may only read port 1): `press ps2 ms=3000`, then within it `press ps2 DOWN ms=300` moves the selection (see the PS2 note under `press`); `press ps2 CROSS ms=200` selects. Try `press ps2 lx=-128 ms=1000` in a game with analog control. **Done 19 Dec 2026** in port 1 on the FMCB menu (it reads only port 1): with a neutral pad held first, 3 × `UP ms=300` gave 3 moves, and a cold `press ps2 UP ms=1500` moved once. `ps2io` showed ~50 polls/s, `late:0`, `gap` ≤ 1 ms. The earlier cold 0.3 s presses did nothing (pad not yet found).
12. Rumble: in a game with vibration on and the Pico as the only pad, `status` `rumble=ps2:` should go up when it rumbles.

**Dreamcast (port D)**

13. Wire the cable, plug into **port D**. Power-sense (`dc:on/off`). Console socket face: top row pins 1 3 5 (SDCKA, GND, SDCKB), bottom row 2 4 (+5 V, GND); there is no sense pin. Our extension cable (checked 19 Dec 2026): White = SDCKA, Blue = SDCKB, Yellow = +5 V, Red and Green = GND, Black = shield (joined to GND). J4 top to bottom: GND, White, Blue, Yellow.
14. Port D is player 4: in the BIOS/openMenu or a 4-player game, `press dc START ms=200` / `press dc DOWN ms=300` should register. `dcio` should show `rx` and `tx` climbing together and `last:09>E0`. If `rx` stays 0: check the lines and wiring; try port A to rule out addressing. **Done 19 Dec 2026:** D-pad presses move the BIOS menu cursor from port D.
15. Rumble: in a game that supports a vibration pack on that controller, `rumble=dc:` should go up. If the game doesn't see a vibration pack, the device-info values in `dc_port.cpp` need adjusting.

**Switch (dock USB)**

16. Micro-USB from the Pico to a dock USB-A port. `usb on` → `usb=mounted` within a few seconds; the Switch shows a Pro Controller (Controllers menu). `press switch A ms=200` / `press switch HOME ms=300` work in the menu. `usb off` → controller disappears.
17. Wake test: put the Switch to sleep, `usb on`, check `status` (`usb=suspended` expected), `press switch HOME ms=300` → does the Switch wake and the TV switch over? Also try with the Pico left attached before sleep. Record the result in RetroAutomation §9.

If a port shows nothing: check the UART log and ground, and probe the data pin with a scope/logic analyser if available.

## Next

1. ~~Altra64: decode the §6 frame on port 4 and write the rumble ack~~ (done 19 Dec 2026); the same for OPL (port 2, motor ack) and openMenu (port D, vibration ack).
2. Hardware test results back into this README.
