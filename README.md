# Edge-Based Keyword Spotting Emergency Beacon

**On-device TinyML voice activation for hands-free emergency signalling.**
Say *"help"* and a Seeed XIAO ESP32S3 Sense detects it locally, lights a visual beacon and sends a Bluetooth Low Energy alert to a nearby phone. It needs no cloud connection or internet, and no audio leaves the device.

![Platform](https://img.shields.io/badge/Platform-XIAO_ESP32S3_Sense-E7352C?style=flat-square)
![ML](https://img.shields.io/badge/ML-Edge_Impulse-3B47C4?style=flat-square)
![Language](https://img.shields.io/badge/Language-C%2B%2B_(Arduino)-00599C?style=flat-square)
![Wireless](https://img.shields.io/badge/Wireless-BLE_GATT-0082FC?style=flat-square)

<p align="center">
  <img src="docs/hardware.jpg" alt="Prototype: XIAO ESP32S3 Sense with Grove LED Bar lit and Grove Dual Button" width="320">
</p>

<!-- Demo: drag your demo video or GIF into this spot when editing on GitHub -->

---

## Why

Hands-free distress signalling matters when someone **can't reach a phone or button**, for example after a fall or an injury. Cloud speech assistants add latency and privacy risk, and they stop working when the network drops. This project tests whether a **fully on-device** keyword spotter can do the job on a microcontroller with a tight memory and power budget.

## How it works

![System architecture](docs/architecture.png)

```mermaid
flowchart LR
    A[PDM microphone<br/>16 kHz, 16-bit mono] --> B[MFCC feature<br/>extraction]
    B --> C[Edge Impulse classifier<br/>help / unknown / noise]
    C --> D{Decision logic}
    D -- valid detection --> E[Grove LED Bar<br/>full level]
    D -- valid detection --> F[BLE GATT notify<br/>to phone]
    D -- otherwise --> A
```

| Layer | Implementation |
|---|---|
| **Sensing** | Onboard digital microphone, read via the ESP32 I2S peripheral in PDM receive mode at 16 kHz, 16-bit mono |
| **Edge processing** | Edge Impulse keyword-spotting model (MFCC features) exported as an Arduino library; audio capture runs in its own FreeRTOS task |
| **Communication** | ESP32S3 acts as a BLE GATT server with a status characteristic (`0`/`1`) and a message characteristic that includes the class confidence scores |
| **Application** | Grove LED Bar as the local beacon; Grove Dual Button to arm and disarm the system |

### Decision logic

Taking the model's top class alone triggered too many false alarms when the class scores were close. A detection is only accepted when all of the following hold:

```cpp
if (help_score > 0.85f &&                    // confident
    help_score > unknown_score + 0.15f &&    // clearly above "unknown"
    help_score > noise_score + 0.15f) {      // clearly above "noise"
    help_hits++;                             // need 2 consecutive hits
}
```

An alert fires after **2 consecutive valid windows**, followed by a **3 s cooldown**.

## Results

**Model validation (Edge Impulse):** 91.7% accuracy

<img src="docs/confusion-matrix.png" alt="Edge Impulse validation confusion matrix" width="560">

| Class | Correctly classified | F1 score |
|---|---|---|
| help | 91.7% | 0.94 |
| noise | 95.2% | 0.91 |
| unknown | 88.9% | 0.91 |

**Real-world detection (15 trials per condition):**

| Condition | Detected | Accuracy |
|---|---|---|
| Quiet room | 14 / 15 | **93%** |
| Greater distance | 13 / 15 | 87% |
| Background speech | 11 / 15 | 73% |
| Music / TV | 10 / 15 | 67% |

**False alerts (15 trials per input):**

| Input | False alerts |
|---|---|
| Random spoken words | 1 |
| Background conversation | 5 |
| Ambient room noise | 6 |
| Music / TV audio | 8 |

![Results](docs/results.png)

**Takeaway:** the system works well in quiet conditions. Background speech and media audio are the main weakness. Collecting more training data, adding separate unknown/noise classes and setting score margins reduced false alarms but did not eliminate them.

## Hardware

| Component | Connection |
|---|---|
| Seeed Studio XIAO ESP32S3 **Sense** (onboard PDM mic) | PDM CLK → GPIO 42, DATA → GPIO 41 |
| Grove LED Bar | CLK → GPIO 3, DIO → GPIO 2 |
| Grove Dual Button | Button A (arm) → GPIO 6, Button B (disarm) → GPIO 5 |
| Phone with a BLE scanner (e.g. nRF Connect) | Receives alerts |

## Getting started

1. **Arduino IDE** with the **esp32 board package (v3.x)** by Espressif. Board: *XIAO_ESP32S3*.
2. Install the **Grove LED Bar** library.
3. **Model library:** in Edge Impulse, go to *Deployment → Arduino library* and build. Then in Arduino, add it via *Sketch → Include Library → Add .ZIP Library*. The sketch expects the header `KeywordSpotting_inferencing.h`.
   <!-- Optional: link your public Edge Impulse project here -->
4. Open `firmware/keywordspotting.ino` and upload. Then open the Serial Monitor at 115200 baud.
5. Press the **green button** to arm, then say **"help"**.
6. In nRF Connect, connect to **`HELP_BEACON`** and enable notifications on the two characteristics:

| Characteristic | UUID | Value |
|---|---|---|
| Service | `12345678-1234-1234-1234-1234567890ab` | — |
| Status | `...90ac` | `0` idle / `1` alert |
| Message | `...90ad` | `HELP DETECTED \| help=0.912 unknown=0.051 noise=0.037` |

## Repository structure

```
├── README.md
├── firmware/
│   └── keywordspotting.ino    # I2S capture, inference, decision logic, BLE, LED, buttons
└── docs/
    ├── hardware.jpg
    ├── architecture.png
    ├── confusion-matrix.png
    ├── results.png
    └── report.pdf             # full project report
```

## Limitations

- **Noise robustness:** accuracy drops to about 67–73% with background speech or media audio.
- **False positives:** reduced through tuning and retraining, but not eliminated.
- **Dataset scope:** the model needs more speakers, accents, distances and environments.
- **Proof of concept only:** this is not a certified life-safety device.
- **Power:** always-on listening hasn't been optimised for battery use.

## Future work

- A larger, more diverse dataset
- Adaptive thresholds and confidence smoothing across inference windows
- A dedicated alert hold time, separate from the cooldown, so the beacon stays on for a fixed period
- A mobile app receiver, a buzzer or vibration output, battery optimisation and an enclosure for a wearable version

## Ethics and privacy

All inference runs **on the device**. The only data that leaves the board is the event-based BLE alert, and no audio is ever streamed or stored. Voice activation may be less reliable for people with weak or impaired speech or less-represented accents, which is why the training data needs more diversity.

---

**Mortadha Rupani** · BEng Electronics and Computer Engineering, University of Leeds
Built for an IoT and Edge Computing module project. See [`docs/report.pdf`](docs/report.pdf) for the full write-up.
