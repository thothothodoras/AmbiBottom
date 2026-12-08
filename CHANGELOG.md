# Changelog

Versions before 0.36 were the Linux bridge only (Mode B). Firmware images are
attached to the GitHub releases, not stored in the repository.

## 0.80
**Start-up effect.** When a Philips Ambilight TV is switched on, its sides play a short start-up
flow while the TV boots, before Ambilight+hue runs. The board gets its power from the TV's USB port,
so on a power-on it now plays its own version on the strip, in step with the TV:
- a dim white from the first second (the TV's own near-black white),
- then the start-up colours (blue on the left half, yellow on the right, mixed in the middle),
- then the white again until the TV's picture arrives (at most 2 minutes after the effect).

Only after a real power-on (never after an update, a restart from the page or a crash) and only with
*Auto Start* on; the TV's stream or lamp commands end it at once. The current limit applies; it is
not counted in the LED use log.
- *Bridge & settings → Device → Start-up effect*: on / off, delay after power-on in tenths of a
  second (default **11.5 s**, measured on a 65OLED707), length 13–20 s (default 16.5 s, only the end
  moves), brightness 50–300 %, and *Play the effect now* to try it with the TV off.
- LED use: below 10 equivalent hours the bars show faint, provisional colours instead of grey.
- Smaller page (texts only the old Linux bridge used are gone).
- Companion page 0.23: lock / start from the ESP page ask for a Cast session first.

## 0.75
**A redesigned ESP page** (the page is now built from its own source; the old Linux page is no longer developed).
- Header: one status chip (all live / sides off / TV off …), a RAM chip, a security chip instead of the banner.
  The connection menu shows each input in one row (rate, latency, 30 s chart) and the last ESP events;
  the lamps menu shows one row per lamp (and the right channel count with 5 lamps).
- Live: the strip card first, LED wear as three numbers, one selector for the bottom view, map settings
  behind ⚙, LED tooltips. When a source stops, its last colours stay, hatched, with their age.
- Bridge & settings: grouped index (Basics · TV connection · Security · Tools) that follows the scroll;
  the tools are folded and ask the ESP nothing while folded. Switches, an unsaved-changes bar, toasts.
- Phone: a compact sticky header and an index of chips. Larger text, better contrast, focus rings.
- Smaller page (unused code removed).

## 0.74.2
Everything since 0.50, grouped (the in-between versions ran only on the author's TV).

**Colour**
- **Colours like the TV's own LEDs** (*Bridge & settings → Strip*): the TV hands its Hue lamps the square root of what it gives its own LEDs and a
  different colour mix; the strip now undoes both (level squared, a colour matrix learned from
  about half an hour of normal TV), with a **gain** to match your strip to the factory sides.
- **Per-hue correction**: hue shift, saturation and brightness for every 30° of hue, as a live
  setting (saturated blue, cyan, green, purple were dull and shifted before).
- **Black**: in a black picture the TV never switches its Hue lamps off (it sends one dim
  white). The strip can show it as sent, switch off, or show a chosen **LED black** with
  decimals (e.g. 1.4 / 1 / 0.85) that is the same in fully and partly black pictures, with a
  smooth way out of black (no blink) and a matching white point for very dark tones.
- **Dithering** in dark tones (spatial, no flicker), off by default.
- **Colour slots** keep the whole colour profile (calibration, internal colours, per-hue table,
  eye trims); the companion phone page can measure, preview and store a correction from the
  ESP page.
- JointSpace corners count less when their sample is old and not at all across a scene cut.
- **A fresh install starts with the author's look** (his TV, a WS2812B 30 LED/m strip, tuned by eye):
  colours like the TV's own LEDs on with gain 4, the per-hue table, the camera calibration matrix
  of that strip, LED black 1.4 / 1 / 0.85, dithering and the dark white point on, zones blend with
  lamp corners. LED count and current limit keep the safe defaults (43 LEDs, 450 mA): set yours.
  **An update from 0.50 keeps your saved settings**; *Strip → Defaults* (then *Save*) gives you
  the new look, and also puts LED count / current back to the defaults, so set those again.
  Your strip may differ: recalibrate with the phone page or adjust by eye.

**The TV link**
- If the TV stops streaming and drives the lamps with single Hue commands instead (it locks
  itself into that mode when a stream is lost, e.g. the board lost power while the TV was
  streaming, until the TV restarts), the strip **follows those commands** at the right
  brightness instead of going dark; the page shows it with an orange dot ("Lamp commands",
  "restart the TV for the stream"). See TROUBLESHOOTING section 3.
- `stream.active` goes back to false after 10 s without a stream session, as on a Hue bridge.
- The "stuck stream" reconnect tried in between is gone (it kept the TV from reconnecting).

**Timing**
- Defaults from a side-by-side eye test: no extra smoothing or rise limit (the TV's Hue data is
  already smooth), 0.8 s fade when the picture goes black.

**Memory and robustness**
- The page asks the ESP nothing while its browser tab is hidden or minimised and refreshes at once
  when you come back; fewer requests at page load (more free memory while the TV streams).
- mbedTLS TLS layer built with a 2 KB outgoing record buffer: about 14 KB less per connection
  (Hue DTLS and JointSpace).
- A request, JointSpace read or Hue frame that cannot get memory answers "busy" / is skipped
  instead of restarting the board; `/state` is built with far fewer JSON nodes.
- Diagnosis: crash-counter reset, what ran at the lowest memory point, packed Hue capture for
  the test tools.

**Security** (from a code review)
- The settings PIN also guards every WLED config URL (`/json/cfg.json` and similar), the
  camera picture and the calibration results; cross-site reads are allowed only for the
  companion page; a calibration upload is stored only after the PIN check.
- Allocation failures are caught at every entry point; a new IP address after a Wi-Fi
  reconnect makes the board restart so the TV finds the bridge again.

**Page**
- Everyday settings first, the rest under *Advanced*; old options removed; a colour-map view
  that shows the bottom on the same scale as the sides; a security banner while the settings
  PIN or the OTA lock is off; **LED usage** (equivalent hours per LED and colour) instead of
  "wear".

## 0.50
- **Calibration slots**: keep up to three named white balances on the board (e.g. day / night)
  and load one with a click (Settings → Camera calibration → Slots).
- **WLED's Maximum current** follows the limiter's own formula (the strip's share = the page's
  limit minus the board's share), so a page limit below 50 mA is no longer raised to 50 in WLED.
  The value also includes WLED's `MA_FOR_ESP` (0 in our builds, `-D MA_FOR_ESP=0`; 120 mA in a
  build without the flag), and is never below `MA_FOR_ESP` + 1 (0 = WLED's limiter off).
- WLED's Maximum current set by hand above the ceiling is corrected back in WLED, not just adopted
  on the page; WLED's power warning counts the board's share. Saving the Usermods page updates
  WLED's value too.
- Diagnosis compares WLED with the value the page gives it (no false "page limit ≠ WLED" warning
  that led to raising the limit); the power meter's budget is the strip's share.
- Live camera calibration only steps on a new frame (not while the tab is hidden or the video is
  frozen) and stops after 40 steps; a stuck state request no longer stops polling (3 s timeout).

## 0.49.1
- Camera calibration fixes: one step at a time (a slow save could let a second step reuse the
  same photo and push the white balance much too far); each photo is used once; smaller, damped
  steps (a channel drops by at most a third per step); a warning when a channel reaches the 0.2
  floor; **Undo** (back to the white balance before the calibration); with a photo the button no
  longer stays on "Pause" while waiting - it says what is missing (e.g. tick "The TV shows
  white / grey" when JointSpace is off); the White balance fields show the new values.

## 0.49
- **Camera calibration** (Settings): point a phone at the wall, drag two boxes onto the side and
  the bottom glow, and the page corrects the white balance until they match (live camera over
  https, or a photo).
- White balance **keeps pure colours** (a pure blue is no longer dimmed by it).
- **Shared USB port**: the board's own current can be counted against the strip's limit.
- Greek page as a small patch on the English one (~44 KB less flash); phone header fixed; the
  output row shows the chip and device name; the page stops polling while its tab is hidden.
- Fixed: JointSpace could stay off after one low-memory moment; the settings index hid the
  Settings tab.

## 0.48
- **Black box** for crashes: a record that survives a reset (failed memory requests with their
  size and code addresses, the lowest free memory and what was going on), shown in Diagnosis;
  the page's API answers "busy" below a memory floor instead of pushing the board over.
- The TV remote and the IR test are **removed** again (opening a TLS connection per key press
  could hang the TV's API until a power cycle).
- **Use JointSpace** switch (off = no connection to the TV, ~45 KB more free memory).
- **White balance** (R / G / B gains) in the strip settings: the WS2812's white is cold next to
  the TV's own LEDs.
- The PIN dialog opens from every tab.
- Live tab: current first, then the wear bar, then the strip card; details behind arrows.
- A **classic ESP32 4 MB** build (English page only).
- JointSpace waits until the Hue stream has settled and only connects with enough free memory.

## 0.46
- **Remote** card on the page: power (on / standby), arrows, OK, back, home, settings, options,
  exit, volume, mute, Ambilight - over JointSpace (the same credentials). **IR** mode (test): the
  AtomS3 Lite's IR LED sends Philips RC6 codes, e.g. to switch the TV on from deep standby.
- An **Ambi** button in WLED's own top bar (`install16.sh` adds it to WLED's UI at build time).
- Settings tab: a side column (bridge card + an index of the cards) and one column of full-width
  cards, so the cards always line up.
- The strip's brightness slider is always visible on the Live tab.
- `tools/jointspace_pair.py` and [docs/JOINTSPACE.md](docs/JOINTSPACE.md): three ways to get the
  JointSpace credentials (the page, Home Assistant, the script).

## 0.45 (first public package)
- **JointSpace pairing from the page**: "Pair with the TV", the TV shows a PIN, type it,
  done (the credentials are saved on the board). Typing existing credentials still works.
- The ESP page is in **English**, with a Greek version (`/ambi/el`; the language button
  switches and the browser remembers it).
- Release package: firmware + bootloader / partitions / boot_app0 for a USB install,
  INSTALL guide, licence (EUPL-1.2 for the whole project).
- Default device name *AmbiBottom* and time zone UTC on a fresh install; all of WLED's
  time zones on the page.

## 0.44
- **Diagnosis** (read-only, 12 checks, copyable report without secrets); **Hue capture**
  (raw TV frames to CSV) for testing TV modes.
- Watchdog on (10 s); WLED's `/json/cfg` needs the settings PIN (CVE-2026-71264 guard).
- Adaptive smoothing of small changes (`smooth_ms`), so the strip moves as calmly as the
  factory Ambilight while scene cuts still pass at once.
- Night limit; PIN dialog; the LED wear log folded under the technical data.

## 0.43
- The Demo exists only when enabled, and switches itself off when the TV streams.
- 🔒 PIN button on the page.

## 0.42
- Soft start (`fade_in_ms`) and soft fade to black (`fade_out_ms`); Start / Stop fade.
- Security card (PIN, OTA lock, AP password, "Hue only from the TV").
- JointSpace paused during a firmware update (more free memory for the upload).

## 0.41
- LED wear log on the ESP (saved to WLED's filesystem), "since the strip was mounted".
- Atom button: pairing or WLED; bridge name; time zone / NTP.

## 0.40
- The page takes over WLED's strip settings: total LEDs, data pin, lamps 3 / 5,
  auto Start, forget TV, restart, event log; current limit kept in step with WLED's.
- Unused WLED features left out of the build (smaller firmware).

## 0.39
- mDNS like a real bridge: the TV finds the board again within ~11 s after a restart.
- Memory and flash shown on the page.

## 0.38
- Links between WLED's page and the Ambi page.

## 0.37
- The page on the ESP (`/ambi`), Start / Stop, Demo, JointSpace on the ESP, the TV is
  asked to reconnect by itself after the board restarts mid-stream.

## 0.36
- First build of WLED 16 with the usermod for the M5Stack AtomS3 Lite.
