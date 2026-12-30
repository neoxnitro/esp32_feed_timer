# 🐟 ESP32-C Fish Feeder Notifier

An **ESP32-C3 project** that blinks an LED at **7:00 AM** as a friendly reminder to feed my little fish.

## 🧰 Features

- 🔔 One reminder a day, at 7:00 AM: the LED blinks until the button is pressed
- 🔘 Button to acknowledge feeding
- 🌐 Time sync with `pool.ntp.org` over Wi-Fi, including on every button press
- 📶 Two Wi-Fi networks: a preferred one and a backup
- 🕓 Early feeding: a press between 4:00 and 7:00 AM skips that morning's reminder
- 🔋 Low battery warning below 3.5 V
- 😴 Deep sleep and light sleep to preserve the battery
- ⚠️ If Wi-Fi or NTP fails, the internal clock keeps the schedule going

## 🔌 Hardware

| Signal | Pin | Notes |
|---|---|---|
| Battery voltage | GPIO0 (ADC) | TP4056 output through a divider: 85 kΩ (top) / 100 kΩ (bottom) |
| Feed button | GPIO3 | `LOW` at rest, `HIGH` when pressed, external resistor |
| LED | GPIO4 | Active `HIGH` |

The battery voltage is read with the factory ADC calibration (`analogReadMilliVolts`), averaged over 16 samples. In one comparison it read 4.27 V where a multimeter showed 4.12 V (about 4 % high), so treat the 3.5 V threshold as approximate. The firmware does not detect whether the charger is plugged in.

## 💡 What the LED tells you

| LED | Meaning | Ends when |
|---|---|---|
| Off | Sleeping, or a background time check | |
| 1 Hz (500 ms on / 500 ms off) | Syncing the time after power-on, reset or a button press (at least 5 s) | Sync is over |
| 1 Hz, with no time limit | The button is held, or stuck, at `HIGH` | The button goes back to `LOW` |
| 0.5 Hz (100 ms flash every 2 s) | **Feed the fish** | The button is pressed |
| 4 Hz | Battery below 3.5 V | The battery is recharged |

## 🔄 How it works

```mermaid
flowchart TD
    POWER(["Power on / reset"]):::run
    DEEP[["DEEP SLEEP<br/>LED off"]]:::deep
    BATT{"Battery<br/>below 3.5 V?"}:::run
    LOWB["Blink 4 Hz<br/>check battery every 30 s"]:::light
    CAUSE{"Why did<br/>we wake up?"}:::run
    BOOTSYNC["Wi-Fi + NTP<br/>LED 1 Hz"]:::run
    TIMESYNC["Wi-Fi + NTP<br/>LED off"]:::run
    DUE{"Is it<br/>7:00 yet?"}:::run
    ALARM["Alarm: 0.5 Hz"]:::light
    ACK["Fed: Wi-Fi + NTP<br/>LED 1 Hz"]:::run
    NEXT["Compute how long to sleep"]:::run
    HELD{"Button<br/>still HIGH?"}:::run
    HOLD["Blink 1 Hz"]:::light

    POWER --> BATT
    DEEP -- "button or timer" --> BATT
    BATT -- yes --> LOWB
    LOWB -- "recharged" --> CAUSE
    BATT -- no --> CAUSE
    CAUSE -- "power on / reset" --> BOOTSYNC
    CAUSE -- "button" --> ACK
    CAUSE -- "timer" --> TIMESYNC
    TIMESYNC --> DUE
    DUE -- no --> NEXT
    DUE -- yes --> ALARM
    ALARM -- "button pressed" --> ACK
    BOOTSYNC --> NEXT
    ACK --> NEXT
    NEXT --> HELD
    HELD -- yes --> HOLD
    HOLD -- "released" --> DEEP
    HELD -- no --> DEEP

    classDef run fill:#ffd59e,stroke:#b35c00,color:#000
    classDef light fill:#bfe3ff,stroke:#0b5c99,color:#000
    classDef deep fill:#d9d2f0,stroke:#4b3a8f,color:#000
```

🟧 running &nbsp; 🟦 light sleep &nbsp; 🟪 deep sleep

The battery is also checked while the alarm or the held-button blink is active, and switches to the 4 Hz warning if it drops below 3.5 V.

## ⚙️ Power modes

| Situation | Mode | Wakes up on |
|---|---|---|
| Waiting for the next 7:00 AM | **Deep sleep** | Timer, or button `HIGH` |
| Time unknown (no NTP since power-on) | **Deep sleep**, 10 minutes | Timer, or button `HIGH` |
| Boot, battery reading, decisions | **Running** | |
| Wi-Fi connection and NTP sync | **Running**, Wi-Fi on | |
| Alarm blinking (0.5 Hz) | **Light sleep** between flashes | Timer, or button `HIGH` |
| Button held at `HIGH` (1 Hz) | **Light sleep** between toggles | Timer (the button is read at each wake-up) |
| Low battery (4 Hz) | **Light sleep** between toggles | Timer only, the button is ignored |

**Deep sleep** turns the CPU off: each wake-up restarts the firmware. The next alarm time is kept in RTC memory. **Light sleep** pauses the CPU and resumes where it stopped, which is what makes blinking possible while sleeping.

Button presses made while a sync is in progress are ignored.

### Keeping time

The sleep clock drifts, so for delays over 10 minutes the board sleeps only 95 % of the remaining time, syncs again, and repeats. A typical day has three timer wake-ups before the alarm. The time zone is `WET0WEST` (Lisbon / London): change it in `src/main.cpp` if you live elsewhere.

## 🔋 Power consumption (rough estimate)

These figures are **estimates from typical ESP32-C3 datasheet values, not measurements**. The LED current is assumed to be 5 mA.

| Mode / state | Average current |
|---|---|
| Deep sleep | about 5 µA |
| Battery divider (always connected) | about 22 µA |
| Light sleep, LED off | about 0.13 mA |
| Alarm, 0.5 Hz | about 0.5 mA |
| Held button (1 Hz) or low battery (4 Hz) | about 2.7 mA |
| Running, Wi-Fi off | about 20 mA |
| Running, Wi-Fi on | about 80 to 100 mA on average, with peaks above 300 mA |

A normal day, with the alarm acknowledged after 30 minutes:

| Item | Charge per day |
|---|---|
| Deep sleep | 0.1 mAh |
| Battery divider | 0.5 mAh |
| 4 Wi-Fi syncs of about 5 s | 0.5 mAh |
| 30 minutes of alarm | 0.25 mAh |
| **Total** | **about 1.4 mAh** |

Things that change the picture:

- **The development board itself** is not included. A power LED or a regulator drawing 1 mA adds 24 mAh a day and dominates everything else. Measure your board to get a real figure.
- **Preferred Wi-Fi missing:** each sync lasts about 20 s longer, roughly 2 mAh more per day.
- **Alarm ignored all day:** about 12 mAh.
- **Low battery:** about 65 mAh a day, so recharge soon. The firmware keeps blinking and does not protect the cell against deep discharge.

## 🛠️ Build and flash

Requirements: an ESP32-C3 board, [PlatformIO](https://platformio.org/), and Wi-Fi access.

1. Create `src/wifi_credits.h` (ignored by git):

   ```cpp
   const char *ssid = "your_wifi";
   const char *password = "your_password";
   const char *backup_ssid = "your_backup_wifi";
   const char *backup_password = "your_backup_password";
   ```

2. Adjust the static IP of the preferred network in `src/main.cpp` (`192.168.1.111`). The backup network uses DHCP.
3. Set `upload_port` in `platformio.ini`, then:

   ```sh
   pio run -t upload
   ```

A sleeping board does not show up on USB. To flash it, hold **BOOT**, press **RESET**, then release **BOOT**.

## 📷 Preview

The fish feeder in operation. This animation was recorded with an earlier version of the firmware, so the schedule and blink patterns differ.

![Fish Feeder System in Action](media/video.gif)

The ESP32-C3 is modified with a TP4056 charging module, so a single USB port serves both firmware uploads and battery charging.

![ESP32-C3 with TP4056 Module Integration](media/esp32_modif.png)

The 3D-printed enclosure (models in [`3D/`](3D/)):

![3D-Printed Enclosure and System Integration](media/box.jpeg)

---

> Built with love for my fish, and to improve my skills as a fish dad 🐠
