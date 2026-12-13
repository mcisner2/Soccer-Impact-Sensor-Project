# Soccer Impact Sensor (CSE 40522, Group 3)

Shin-guard wearable: Adafruit Feather ESP32-S3, ICM-20649 IMU, MTK3339 GPS, 4x AAA NiMH pack.
It detects kicks, passes, traps and hard impacts and streams them over Bluetooth to a laptop dashboard.

| Folder | What it is |
|---|---|
| `firmware/` | Arduino sketch for the ESP32-S3 (`firmware.ino`). Settings in `config.h`, host tests in `firmware/tests/` |
| `dashboard/shot_meter_dashboard/` | Python BLE backend + web dashboard (see its `START_HERE.md`) |
| `backend/` | C++ port of the dashboard's packet parser and session store, with GoogleTest tests |
| `peak_algo/` | Python prototype of calibration and peak detection, plus the parameter sweep |
| `docs/` | Interface spec (v0.2) and the pass/kick results from the 11/22 field runs |

## Run it end to end

1. **Flash the sensor.** Check the `USE_MOCK_*` switches at the top of `firmware/config.h`. In the Arduino IDE open
   `firmware/firmware.ino`, choose board *Adafruit Feather ESP32-S3 2MB PSRAM* and the USB port, and upload.
   Libraries: Adafruit ICM20X, Adafruit BusIO, Adafruit Unified Sensor, NimBLE-Arduino. The Serial Monitor
   (115200) prints `advertising as Group3Sensor`, every command and every event.
2. **Build the front end once.**
   ```
   cd dashboard/shot_meter_dashboard/frontend
   npm install && npm run build
   ```
3. **Start the dashboard.**
   ```
   cd dashboard/shot_meter_dashboard/backend
   python3 -m venv .venv && source .venv/bin/activate
   pip install -r requirements.txt
   python server.py --real            # add --live-test for the event log at /live,
                                      # --raw-log to save every raw IMU sample to backend/raw_logs/
   ```
   Allow Bluetooth for your terminal app when macOS asks. Open http://localhost:8765, press **Calibrate**
   with the sensor completely still (4 s), then **Start session**. Events arrive about 1.25 s after each touch.

No hardware: `python server.py --mock --manual`.

## Tests

```
cd firmware
g++ -std=c++17 -Wall -Wextra -I. detector.cpp tests/detector_host_test.cpp -o det_test && ./det_test
g++ -std=c++17 -Wall -Wextra -I. calibration.cpp tests/calibration_host_test.cpp -o cal_test && ./cal_test
g++ -std=c++17 -Wall -Wextra -I. gpsParser.cpp tests/gps_parser_host_test.cpp -o gps_test && ./gps_test
g++ -std=c++17 -Wall -Wextra -I. tests/player_load_host_test.cpp -o load_test && ./load_test

cd ../dashboard/shot_meter_dashboard/backend && python -m pytest

cd ../../../backend && cmake -B build && cmake --build build && ctest --test-dir build
```
