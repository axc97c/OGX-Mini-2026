# RetroAutomation controller bridge (Pico 2 W)

A Pico 2 W that the RetroAutomation launch service drives over Wi-Fi. It is a **virtual controller + button presser**, not a game launcher: the service decides what to press (including the magic launch frame the patched menus look for, RetroAutomation `README.md` §6) and watches for the menu's rumble ack. It also pulses the PC817 opto board (console power/reset buttons) and senses whether N64, PS2 and Dreamcast are powered.

Standalone Pico SDK project inside our fork of OGX-Mini-2026; it doesn't touch OGX's own build.

**Status (16 Dec 2026):** first slice built, **not yet run on hardware**. Working in software: TCP commands, opto lanes 1–8, power-sense, N64 port 4 (standard pad + virtual rumble pak, rumble counter). Not yet: PS2, Dreamcast, Switch.

## Decisions (agreed 16 Dec 2026)

| # | Decision |
|---|---|
| 1 | Lives in our fork of OGX-Mini-2026 ([axc97c/OGX-Mini-2026](https://github.com/axc97c/OGX-Mini-2026)) so its PS2, Dreamcast and Switch Pro drivers can be reused for the later consoles. The N64 joybus code is new: OGX's bit-bangs reception and ignores rumble-pak reads/writes, which the ack needs. |
| 2 | Board: **Pico 2 W** (RP2350, `PICO_BOARD=pico2_w`): 3 PIO blocks (96 instructions). A Pico W (64) can't hold Wi-Fi + the Dreamcast programs. |
| 3 | Interface: plain-text lines over TCP, **controller-level** commands ("on N64 press these buttons for X ms"), named-button and raw-byte forms. |
| 4 | **One controller at a time, enabled on command.** All consoles stay wired; a press loads that console's PIO program and the port answers polls; when the press ends the program is unloaded and the pins go high-Z (the console sees an empty port). All three resident at once doesn't fit: N64 15 + PS2 18 + DC 58 (two programs of 29, each needing most of a 32-instruction block) + Wi-Fi ~10 ≈ 100 instructions vs 96, and OGX's drivers each own core 1. Opto lanes, Wi-Fi and USB don't use console PIO and are always available. |
| 5 | **Power-sense** (controller-port supply pin → GPIO) on N64, PS2 and Dreamcast: shown in `status` and used as a guard (no press on a powered-off console; a press ends if the console turns off). Other consoles' state comes from LAN checks. |
| 6 | All 8 opto lanes driven directly from GPIO. |
| 7 | Switch (later): the Pico appears as a **wired Pro Controller** on the dock's USB only long enough to wake the Switch, then soft-disconnects. Whether that wakes a sleeping docked Switch is still to test. |
| 8 | Hardware on **stripboard**: Pico in header sockets, one JST-XH connector per cable with a unique pin count (N64 3, Dreamcast 4, PS2 7, opto 10, power 2) so cables can't be swapped. |

## Commands

TCP port **4380**, one command per line, one reply line: `ok`, `pong`, `ok …` for status, or `err <reason>`. LAN only, no auth. One client at a time: a new connection replaces the old one. Names are case-insensitive.

| Command | Meaning |
|---|---|
| `ping` | → `pong` |
| `status` | → `ok active=n64 rumble=n64:3,ps2:0,dc:0 power=n64:on,ps2:off,dc:off opto=1` |
| `press <console> [buttons…] [axis=N…] [ms=N]` | Answer that console's polls with these held for `ms` (default 100, max 60000), then go silent. A new press replaces the current one (on any console). `press n64 ms=5000` = neutral pad plugged in for 5 s. |
| `raw <console> <hex> [ms=N]` | Same, with the exact poll-reply bytes: N64 4 bytes, PS2 6, DC 8 (layouts below). |
| `release <console>` | End the press now. |
| `pulse <lane 1–8> <ms>` | Opto pulse, max 2000 ms. Lanes can overlap. |

Errors include `console off` (power-sense low), `not implemented yet` (PS2/DC for now), `unknown button`, `axis out of range`, `bad ms`.

**Buttons and axes**

| Console | Buttons | Axes | Raw bytes |
|---|---|---|---|
| `n64` | `A B Z START DU DD DL DR L R CU CD CL CR` | `x y` −128..127 | buttons1, buttons2, x, y |
| `ps2` | `SELECT L3 R3 START UP RIGHT DOWN LEFT L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE` | `lx ly rx ry` −128..127 (0 = centre) | buttons ×2 (active low), RX, RY, LX, LY |
| `dc` | `A B C D X Y Z START UP DOWN LEFT RIGHT` | `x y x2 y2` −128..127, `lt rt` 0..255 | buttons ×2 (LE, active low), RT, LT, X, Y, X2, Y2 |

**Rumble counter**: counts rumble-on writes since boot (N64: rumble-pak write of nonzero data to 0xC000). The service reads `status` before and after a launch frame; an increase is the menu's ack. The N64 port reports a pak inserted, and pak reads at 0x8000 return the rumble-pak ID (0x80).

Example launch from the service (frame bits illustrative; the service computes them per RetroAutomation §6):
```
status                                          -> note rumble n64 count
press n64 DU DD DL DR A L CL B x=37 y=16 ms=10000
status                                          -> repeat until the count goes up, or give up at 10 s
release n64
```

## Pinout (Pico 2 W)

GP23/24/25/29 belong to the Wi-Fi chip. Power-sense inputs need an **external 100 kΩ pull-down** (the RP2350's internal pull-down can latch an input at ~2 V, erratum E9).

| GPIO | Use | Connector |
|---|---|---|
| GP0 / GP1 | UART debug TX / RX (115200) | header |
| GP2 | N64 data (port 4), direct, no pull-up (console has it) | N64, 3-pin: data, 3.3 V sense, GND |
| GP3 | N64 power-sense: port 3.3 V → 1 kΩ → GP3, 100 kΩ to GND | N64 |
| GP4–GP8 | PS2 port 2: DAT, CMD, SEL(ATT), CLK, ACK (later) | PS2, 7-pin: DAT, CMD, SEL, CLK, ACK, 3.3 V sense, GND |
| GP9 | PS2 power-sense: **3.3 V pin 5** → 1 kΩ, 100 kΩ to GND. **Never** pin 3 (~7.6 V motor). | PS2 |
| GP10 / GP11 | Dreamcast port D: SDCKA / SDCKB (later; must be consecutive) | DC, 4-pin: A, B, 5 V sense, GND |
| GP12 | DC power-sense: 5 V → 10 kΩ → GP12, 20 kΩ to GND (divider, ~3.3 V) | DC |
| GP16–GP22, GP26 | Opto lanes 1–8: 1 N64 reset, 2 PS2 power, 3 OG Xbox power, 4 Wii, 5 Wii U, 6 Retro PC, 7–8 spare | Opto, 10-pin: lanes 1–8, VCC, GND |
| GP13–15, 27, 28 | Spare | |
| VSYS / GND | 5 V from the always-on USB PSU (check the Pico 2 W datasheet's recommended diode for a VSYS supply) | Power, 2-pin |
| USB | Kept free for the Switch dock (stdio is on UART) | |

Opto polarity defaults to active-high (GPIO high = button pressed). If the board's inputs turn out active-low, build with `-DOPTO_ACTIVE_HIGH=0` (add to `target_compile_definitions`).

## Build and test

Everything runs in Docker (`Dockerfile`: Ubuntu 24.04, ARM GCC 13, Pico SDK 2.1.0, picotool). From `Firmware/RP2040/bridge` in PowerShell:

```powershell
docker build -t retro-bridge-build .
docker run --rm -v "${PWD}:/src" retro-bridge-build sh test/run.sh
docker run --rm -v "${PWD}:/src" retro-bridge-build sh -c 'cmake -S . -B build -G Ninja -DWIFI_SSID="<ssid>" -DWIFI_PASSWORD="<password>" && cmake --build build'
```

The second command runs the host unit tests (parser, button/axis bytes, N64 pak CRC and rumble detection). The third gives `build/retro_bridge.uf2`. The Wi-Fi password ends up in `build/` (git-ignored); don't commit it. From Git Bash, prefix `docker run` with `MSYS_NO_PATHCONV=1` and use `$PWD`.

Code: `src/command.c` (parser, pad layouts, host-tested), `src/n64_pak.c` (pak CRC/ID/rumble, host-tested), `src/joybus.pio` + `src/n64_port.c` (N64 port on core 1, hardware only), `src/main.c` (Wi-Fi, TCP, opto, power-sense).

## Hardware test checklist (N64 slice)

Don't connect a console until steps 1–4 pass. Nothing here writes to the console or the SD card.

1. **Flash**: hold BOOTSEL, plug the Pico into the PC, copy `retro_bridge.uf2` to the `RP2350` drive. Unplug.
2. **Power and Wi-Fi**: power from the PSU into VSYS only. The onboard LED comes on when Wi-Fi is up. Find the IP in the router's DHCP list (hostname `retro-bridge`) and reserve it, or read the UART log on GP0 (`wifi: link 3 ip …`).
3. **Commands**: from PowerShell:
   ```powershell
   $c = [Net.Sockets.TcpClient]::new('<pico ip>', 4380); $s = $c.GetStream(); $w = [IO.StreamWriter]::new($s); $r = [IO.StreamReader]::new($s); $w.AutoFlush = $true
   $w.WriteLine('ping'); $r.ReadLine()      # pong
   $w.WriteLine('status'); $r.ReadLine()    # power=n64:off,... opto=none
   ```
4. **Opto lane 1** (board connected, nothing across its output yet): `pulse 1 500` → lane 1's LED lights for 0.5 s and the output conducts (multimeter continuity). If it's on when idle and off during the pulse, rebuild with `OPTO_ACTIVE_HIGH=0`. Repeat for lanes 2–8.
5. **N64 cable**: on a cut extension cable, identify ground, data and 3.3 V with a multimeter (console on, plug end: 3.3 V between supply and ground). Wire data → GP2, 3.3 V → 1 kΩ → GP3 (100 kΩ GP3→GND), ground → GND. Plug into **port 4**.
6. **Power-sense**: N64 off → `status` shows `n64:off` and `press n64 A` replies `err console off`. N64 on → `n64:on`.
7. **Joybus** with the current Altra64 test build (port-4 launcher, `n64/README.md`), on the file list:
   - `press n64 L R Z x=127 y=-128 ms=5000` → the raw stick display shows `P4 X: 127 Y: -128`. Also try `x=-128 y=127`. This proves the poll reply and answers the open stick-range question.
   - `press n64 L R Z A ms=1000` → boots game 1 (the existing button table), proving a blind launch end to end.
   - After release, a game ignores port 4 (empty port).
8. **Rumble ack**: needs the Altra64 frame decoder + rumble write (not written yet). Then `status` rumble `n64:` goes up after a launch frame.
9. **Reset**: wire opto lane 1 across the N64 reset switch (TRS socket), `pulse 1 200` → console resets. Blocked until the dead reset switch is diagnosed (RetroAutomation §9).

If step 7 shows nothing: check the UART log, check the ground, and probe GP2 with a scope/logic analyser if available (console polls are 4 µs/bit, the reply should follow ~2 µs after the console's stop bit).

## Next

1. Altra64: decode the §6 frame on port 4 and write the rumble ack.
2. PS2 port 2 using OGX's `PS1PS2` driver (pins moved to GP4–8), rumble counter from the motor bytes.
3. Dreamcast port D using OGX's Maple driver (moved off the PIO block Wi-Fi uses), vibration counter.
4. Switch Pro Controller on USB with `usb on` / `usb off`.
