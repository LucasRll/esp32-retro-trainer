# ESP32 Retro Trainer

Turns an **ESP32-S3** into a standalone smart-trainer computer with **virtual shifting** for FTMS trainers such as the **Van Rysel D500 with Zwift Cog**. The ESP32 talks Bluetooth to the trainer and serves a retro, green-on-black web app (vector 3D view, elevation profile, workouts) that runs in any browser – including Safari on iPhone and iPad.

![Ride view on iPad](docs/ride-ipad.png)

## Features

- **Virtual shifting (24 gears)** for single-cog setups (Zwift Cog). Works without the Zwift app or Zwift protocol – only the open Bluetooth FTMS standard is used.
- **Real routes**: enter start/destination (OpenStreetMap routing + elevation data) or import a **GPX** file. Routes are stored on the ESP32.
- **Standard routes**: flat loop, rolling hills, alpine pass with switchbacks, wall sprints.
- **Structured workouts** in ERG mode: warm-up, endurance, sweet spot, threshold, VO2max, pyramid, sprints, ramp test (relative to your FTP), intensity adjustable ±5 % steps.
- **Free ride** with adjustable gradient.
- **Ride recording and FIT export** – every ride is recorded on the ESP32 and can be downloaded as a FIT file for Strava, Garmin Connect, intervals.icu or TrainingPeaks. Always uploaded as a *virtual ride*; routes built from real GPS data include the map.
- **Direct Strava upload** – after each ride the ESP32 uploads the activity as *Virtual Ride* in the background (official Strava API, needs a Strava subscription for API access).
- **Zwift Click as handlebar shifter** (Click v1, Click v2, Zwift Ride) – connected directly to the ESP32, no Zwift app needed.
- **Retro vector 3D chase view** (wireframe terrain, glowing route, rider dot), elevation profile, minimap, HUD.
- **Wi-Fi setup hotspot** (`Trainer-Setup`), reachable at `http://trainer.local`, firmware updates over Wi-Fi.
- Everything runs on the ESP32 – no cloud, no app store.

## How virtual shifting works

The trainer is driven in ERG mode (FTMS *Set Target Power*). Four times per second the firmware:

1. computes the virtual bike speed from cadence × gear ratio × wheel circumference,
2. computes the power needed at that speed on the current gradient (rolling resistance, climbing, aerodynamic drag – using rider + bike weight),
3. sends that power to the trainer as target (low-pass filtered).

When you stop pedalling (or pedal slower than the bike is rolling) the bike freewheels and coasts realistically – downhill you speed up, uphill you slow down. A *difficulty* setting (0–100 %) scales the gradient like "trainer difficulty" in other apps.

If a trainer does not support ERG but supports FTMS simulation, the firmware falls back to plain simulation mode (no virtual gears).

## Hardware

- ESP32-S3 dev board. Default build: **ESP32-S3 N16R8** (16 MB flash, 8 MB PSRAM). For other boards with ≥ 4 MB flash use the `esp32s3-4mb` environment.
- A FTMS smart trainer (Van Rysel D500, also most Wahoo, Elite, Tacx, JetBlack, … trainers)
- USB-C cable for the first flash and a computer with Chrome or Edge

## Flash the firmware

No toolchain needed – the firmware is flashed from the browser with Espressif's official web flasher [esptool-js](https://espressif.github.io/esptool-js/) (Chrome or Edge on a computer; Safari does not support Web Serial).

1. **Download the firmware** from the latest [release](https://github.com/LucasRll/esp32-retro-trainer/releases/latest):
   - `firmware-full.bin` – complete image for flashing over USB
   - `firmware.bin` – app only, for updates over Wi-Fi

   For boards with 4 MB flash use `firmware-4mb-full.bin` / `firmware-4mb.bin`. Builds of every commit are also available as artifacts under [Actions](https://github.com/LucasRll/esp32-retro-trainer/actions).
2. **Connect the board:** plug the ESP32-S3 in via USB, open [espressif.github.io/esptool-js](https://espressif.github.io/esptool-js/), choose baud rate 921600 and click *Connect*. If the board is not detected: hold **BOOT**, press **RESET**, release **BOOT** and connect again.
3. **First flash only:** click *Erase Flash* (the partition layout is new). Skip this for later flashes, otherwise the Wi-Fi settings, routes and rides are erased.
4. **Flash:** set *Flash Address* to `0x0`, select `firmware-full.bin`, click *Program*.
5. Press **RESET**. To see the log, open the *Console* tab of esptool-js (115200 baud) and press RESET again.

**Updates over Wi-Fi** (after the first flash): open *Setup → Firmware* in the web app and upload `firmware.bin`. Changing the partition layout always needs a flash over USB.

Every push to `main` builds the firmware with GitHub Actions and attaches the binaries to the workflow run. When `FW_VERSION` in `platformio.ini` is raised, the workflow also publishes a release `v<version>` with these files:

- `firmware.bin` / `firmware-full.bin` – N16R8 (16 MB)
- `firmware-4mb.bin` / `firmware-4mb-full.bin` – generic 4 MB boards (without the direct Strava upload – no room for TLS; FIT export works)

**Partition layout (N16R8):** two 4 MB app slots for OTA updates and ~7.9 MB LittleFS for routes and up to 100 recorded rides (`partitions_16MB.csv`). Changing the partition layout requires one flash over USB; OTA cannot change it, and stored routes/rides are lost when switching.

### Building it yourself (optional)

For development you can build with [PlatformIO](https://platformio.org/) (`pio run -e esp32s3`, `-t upload` to flash over USB, environment `esp32s3-ota` to upload to `trainer.local`). The web app in `web/` is gzip-embedded into the firmware at build time (`scripts/embed_web.py`). On recent macOS versions the PlatformIO toolchain installation may be stopped by the "Malicious script blocked" protection; the browser flasher above avoids installing a toolchain.

## First start

1. Power the ESP32. It opens the Wi-Fi hotspot **`Trainer-Setup`**.
2. Join it with your phone/iPad – the setup page opens (otherwise go to `http://192.168.4.1`).
3. *Setup → Wi-Fi*: choose your network, enter the password, *Connect & restart*.
4. Open **`http://trainer.local`** (or the IP shown in your router). On iPad/iPhone: *Share → Add to Home Screen* for a full-screen app.
5. Pedal briefly to wake up the trainer. Close the Zwift app (a trainer accepts only one controlling app). The ESP32 connects to the first FTMS trainer it finds and remembers it. Use *Setup → Search* to pick a specific trainer.
6. In *Setup* enter your weight, bike weight and FTP.

## Ride recording & export

Every ride (route, workout, free ride) is recorded at 1 Hz on the ESP32 (`/rides/<start>.bin`, ~86 KB per hour). Rides shorter than 30 s are discarded; the oldest rides are deleted automatically when storage runs low (max. 100 rides on N16R8, 30 on 4 MB boards).

*Menu → Rides* lists all recordings; **FIT** downloads a FIT activity file, generated in the browser. After a ride, the summary screen offers the export directly.

- Sport `cycling`, sub sport `virtual_activity` → Strava shows a **Virtual Ride** and does not count it as an outdoor activity.
- Routes created from start/destination or GPX contain GPS coordinates → the activity gets a map. Workouts, free rides and the made-up standard routes have no map.
- Routes saved with firmware < 0.2 have no geo reference; import them again to get a map.

Upload to Strava: open strava.com in Safari → *Upload* → *File* (the Strava app cannot import files).

The start time comes from the browser when the ride is started (works in hotspot mode too) or from NTP.

## Strava upload

The ESP32 uploads rides directly via the official Strava API. Since June 2026 Strava requires an active **Strava subscription** for "Standard Tier" API access; the account that owns the API application needs one.

1. Open [strava.com/settings/api](https://www.strava.com/settings/api) and create an application (any name/website). Set **Authorization Callback Domain** to the host you use for the web app, e.g. `trainer.local` (without `http://`).
2. In the web app: *Setup → Strava*, enter **Client ID** and **Client Secret**, *Save*.
3. *Connect with Strava*: Safari opens Strava, you allow "upload activities", Strava redirects back to `http://trainer.local/strava/callback` and the ESP32 stores the tokens.
4. Done. With *auto upload* enabled, every ride recorded from now on is uploaded right after it ends. The *Rides* screen shows the status per ride and has a **STRAVA** button for manual (re-)uploads.

Details:
- The ESP32 builds the FIT file itself (`src/fit_encoder.cpp`, same output as the browser export) and uploads it with `sport_type=VirtualRide`, `trainer=1` in a background task, so the iPad can be closed.
- No Wi-Fi/internet → the upload is retried every 10 minutes. Results are stored as `/rides/<id>.st`.
- HTTPS is verified against bundled public root CAs (`src/strava_ca.h`, generated by `scripts/make_ca_bundle.py`).
- Tokens and the client secret stay on the ESP32 (NVS). *Disconnect* deletes them; revoke the app on strava.com/settings/apps as well.
- Strava's new API host (`api-v3.strava.com`, available from 2027-01-04, mandatory from 2027-06-01) is used automatically once available, with a fallback to the old host.
- If Strava does not accept `trainer.local` as callback domain: set it to `localhost`, use *Connect via localhost* under "Redirect not working?", and paste the address of the (blank) page Strava redirects to.

## Zwift Click

*Setup → Zwift Click → Pair*, then press a button on each Click until its LED blinks. Up to two controllers are remembered and reconnected automatically (press a button to wake a sleeping Click).

| Controller | Harder | Easier | Pause |
| --- | --- | --- | --- |
| Click v1 | `+` | `−` | – |
| Click v2 / Zwift Ride | right `+`/shift, `A` | left `−`/shift, `Z` | `Y` |

Holding a shift button repeats the shift. In ERG workouts the shifters change the intensity (±5 % steps).

The Zwift controller protocol is proprietary. This firmware uses the unencrypted mode documented by community reverse engineering (handshake `RideOn` on the sync RX characteristic, button state as protobuf on the async characteristic). Known limitation: on recent firmware Zwift locks the **left Click v2 puck** to its own app. If it does not respond, the right puck alone covers both directions (`+`/`A` harder, `Z` easier). A Zwift firmware update may change the protocol at any time; the on-screen buttons always work.

## Using it

| Screen | What it does |
| --- | --- |
| Routes | Ride a saved or standard route, create a route from start/destination, import GPX |
| Training | Structured ERG workouts based on your FTP |
| Free ride | Ride with a gradient you set yourself (`STEIGUNG +/-`) |
| Ride view | `−`/`+` shift gears (keyboard: arrow keys), pause, end. In workouts `−`/`+` change the intensity |

Route creation needs internet on the device running the browser (the ESP32 itself never goes online). It uses:

- [Nominatim](https://nominatim.org/) for geocoding,
- [FOSSGIS OSRM bike routing](https://routing.openstreetmap.de/) for the route,
- [Open-Meteo Elevation API](https://open-meteo.com/en/docs/elevation-api) for elevation data (skipped if the GPX file already contains elevations).

Please respect the usage policies of these free services (occasional personal use is fine).

**Keeping the iPad awake:** browsers only allow the Wake Lock API over HTTPS. The app falls back to a tiny muted looping video, which works on iOS. If the screen still turns off, set *Settings → Display → Auto-Lock → Never* while riding.

## Project layout

```
src/
  main.cpp           setup/loop, command dispatch
  ftms_client.*      BLE FTMS client (NimBLE): scan, connect, indoor bike data, control point
  zwift_click.*      Zwift Click / Ride controllers as shifters
  ride_engine.*      virtual gears, physics, routes, workouts, status JSON
  ride_recorder.*    1 Hz ride recording to LittleFS
  fit_encoder.*      ride -> FIT activity (platform independent, unit-tested on the host)
  strava.*           OAuth, token refresh and background upload to Strava
  route_profile.*    stream parser for stored routes (elevation profile)
  web_server.*       REST API, WebSocket, OTA, embedded web app
  wifi_setup.*       station mode, setup hotspot + captive portal, mDNS
  settings.*         persistent settings (NVS)
  commands.*         queue from the web server task to the main loop
web/                 the web app (vanilla JS, no build step)
scripts/embed_web.py embeds web/ into the firmware
tools/mock_server.mjs  mock ESP32 for UI development
test/                FIT encoder host test (runs in CI, validated with Garmin's FIT SDK)
```

### API (short)

| Method | Path | Description |
| --- | --- | --- |
| GET | `/api/status` | live status (same JSON as the WebSocket) |
| WS | `/ws` | live status 4×/s; commands `{"c":"shift","d":1}`, `{"c":"grade","d":0.5}`, `{"c":"bias","d":1}`, `{"c":"pause"}`, `{"c":"stop"}` |
| GET/POST | `/api/settings` | rider/bike weight, FTP, wheel size, difficulty, start gear |
| POST | `/api/trainer/scan`, `/api/trainer/connect`, `/api/trainer/forget` | trainer pairing |
| GET | `/api/trainer/devices` | scan results |
| GET/POST/DELETE | `/api/routes[?id=]` | list / upload / delete routes; files at `/routes/<id>.json` |
| POST | `/api/ride/start` | `{"type":"free"}`, `{"type":"route","id":"…"}`, `{"type":"workout","name":"…","steps":[[sec,from%,to%],…]}` |
| POST | `/api/ride/stop`, `/api/ride/pause` | |
| POST | `/api/click/pair`, `/api/click/forget` | Zwift Click pairing |
| GET/DELETE | `/api/rides[?id=]` | list / delete recorded rides; raw files at `/rides/<id>.bin` |
| GET | `/api/strava` | Strava connection state |
| POST | `/api/strava/config`, `/api/strava/code`, `/api/strava/disconnect`, `/api/strava/upload?id=` | Strava setup and manual upload |
| GET | `/strava/callback` | OAuth redirect target |
| GET/POST | `/api/wifi/scan`, `/api/wifi`, `/api/wifi/reset` | Wi-Fi setup |
| POST | `/update` | firmware upload (multipart) |

Route file format (`pts` must be the last key, x/y in metres east/north, e = elevation):

```json
{"v":1,"name":"MY ROUTE","src":"gpx","len":12345,"asc":321,"lat0":52.12,"lon0":11.62,"pts":[[0,0,210.5],[24.8,3.1,210.9]]}
```

## UI development without hardware

```bash
cd tools
npm install
npm run mock          # http://localhost:8080, simulated rider
npm run mock:fast     # 10x speed
```

## Roadmap

- Zwift Play controllers
- Home Assistant integration via MQTT
- Heart-rate strap support

## Disclaimer

Not affiliated with Zwift, Decathlon/Van Rysel or any trainer manufacturer. Use at your own risk.
