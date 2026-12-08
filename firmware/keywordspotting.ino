#define EIDSP_QUANTIZE_FILTERBANK 0

#include <KeywordSpotting_inferencing.h>
#include <ESP_I2S.h>
#include <Grove_LED_Bar.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEServer.h>
#include <BLE2902.h>

I2SClass I2S;

// Grove LED Bar pins
#define LEDBAR_DIO       2
#define LEDBAR_CLK       3
Grove_LED_Bar bar(LEDBAR_CLK, LEDBAR_DIO, 0);

// Grove Dual Button pins
#define BUTTON_A_PIN     6
#define BUTTON_B_PIN     5

// Audio / detection settings
#define SAMPLE_RATE       16000U
#define SAMPLE_BITS       16
#define HELP_THRESHOLD    0.85f
#define REQUIRED_HITS     2
#define ALERT_COOLDOWN_MS 3000
#define DEBOUNCE_MS       200

// Custom BLE UUIDs
#define SERVICE_UUID        "12345678-1234-1234-1234-1234567890ab"
#define STATUS_CHAR_UUID    "12345678-1234-1234-1234-1234567890ac"
#define MESSAGE_CHAR_UUID   "12345678-1234-1234-1234-1234567890ad"

// BLE characteristics for status + text message
BLECharacteristic *messageCharacteristic = nullptr;
BLECharacteristic *statusCharacteristic = nullptr;

bool bleClientConnected = false;
bool alertLatched = false;
bool systemArmed = false;

unsigned long lastButtonATime = 0;
unsigned long lastButtonBTime = 0;

// BLE connection callbacks
class MyServerCallbacks : public BLEServerCallbacks {
  void onConnect(BLEServer *pServer) override {
    bleClientConnected = true;
    Serial.println("BLE client connected");
  }

  void onDisconnect(BLEServer *pServer) override {
    bleClientConnected = false;
    Serial.println("BLE client disconnected");
    BLEDevice::startAdvertising();
    Serial.println("BLE advertising restarted");
  }
};

// Audio inference buffer structure
typedef struct {
    int16_t *buffer;
    uint8_t buf_ready;
    uint32_t buf_count;
    uint32_t n_samples;
} inference_t;

static inference_t inference;
static const uint32_t sample_buffer_size = 2048;
static int16_t sampleBuffer[sample_buffer_size];

static bool debug_nn = false;
static bool record_status = true;
static int help_hits = 0;
static unsigned long lastAlertTime = 0;

// Function declarations
static void audio_inference_callback(uint32_t n_bytes);
static void capture_samples(void *arg);
static bool microphone_inference_start(uint32_t n_samples);
static bool microphone_inference_record(void);
static int microphone_audio_signal_get_data(size_t offset, size_t length, float *out_ptr);
static void microphone_inference_end(void);

// Setup BLE GATT service and characteristics
void setupBLE() {
    BLEDevice::init("HELP_BEACON");

    BLEServer *pServer = BLEDevice::createServer();
    pServer->setCallbacks(new MyServerCallbacks());

    BLEService *pService = pServer->createService(SERVICE_UUID);

    // Characteristic for simple alert state: 0 or 1
    statusCharacteristic = pService->createCharacteristic(
        STATUS_CHAR_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
    );
    statusCharacteristic->addDescriptor(new BLE2902());
    statusCharacteristic->setValue("0");

    // Characteristic for readable alert message
    messageCharacteristic = pService->createCharacteristic(
        MESSAGE_CHAR_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
    );
    messageCharacteristic->addDescriptor(new BLE2902());
    messageCharacteristic->setValue("IDLE");

    pService->start();

    BLEAdvertising *pAdvertising = BLEDevice::getAdvertising();
    pAdvertising->addServiceUUID(SERVICE_UUID);
    pAdvertising->setScanResponse(true);
    pAdvertising->setMinPreferred(0x06);
    pAdvertising->setMinPreferred(0x12);

    BLEDevice::startAdvertising();
    Serial.println("BLE GATT server started");
}

// Send alert data over BLE
void sendBleAlert(float help_score, float unknown_score, float noise_score) {
    statusCharacteristic->setValue("1");

    char msg[96];
    snprintf(msg, sizeof(msg),
             "HELP DETECTED | help=%.3f unknown=%.3f noise=%.3f",
             help_score, unknown_score, noise_score);
    messageCharacteristic->setValue(msg);

    if (bleClientConnected) {
        statusCharacteristic->notify();
        messageCharacteristic->notify();
    }
}

// Clear BLE alert back to idle
void clearBleAlert() {
    statusCharacteristic->setValue("0");
    messageCharacteristic->setValue("IDLE");

    if (bleClientConnected) {
        statusCharacteristic->notify();
        messageCharacteristic->notify();
    }
}

// Button A arms system, Button B disarms system
void handleButtons() {
    unsigned long now = millis();

    bool buttonAPressed = (digitalRead(BUTTON_A_PIN) == LOW);
    bool buttonBPressed = (digitalRead(BUTTON_B_PIN) == LOW);

    if (buttonAPressed && (now - lastButtonATime > DEBOUNCE_MS)) {
        lastButtonATime = now;
        systemArmed = true;
        Serial.println("System ARMED");
    }

    if (buttonBPressed && (now - lastButtonBTime > DEBOUNCE_MS)) {
        lastButtonBTime = now;
        systemArmed = false;
        help_hits = 0;
        alertLatched = false;
        bar.setLevel(0);
        clearBleAlert();
        Serial.println("System DISARMED");
    }
}

void setup() {
    Serial.begin(115200);
    while (!Serial);

    Serial.println("Edge Impulse Keyword Spotting Test");
    Serial.println("Say 'help' to test detection.");

    // LED bar setup
    bar.begin();
    bar.setLevel(0);

    // Button setup
    pinMode(BUTTON_A_PIN, INPUT_PULLUP);
    pinMode(BUTTON_B_PIN, INPUT_PULLUP);

    Serial.println("Green Button = ARM | Red Button = DISARM");

    // BLE setup
    setupBLE();

    // Microphone setup
    I2S.setPinsPdmRx(42, 41);

    if (!I2S.begin(I2S_MODE_PDM_RX, SAMPLE_RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO)) {
        Serial.println("Failed to initialize I2S!");
        while (1);
    }

    // Print model settings
    ei_printf("Inferencing settings:\n");
    ei_printf("\tInterval: ");
    ei_printf_float((float)EI_CLASSIFIER_INTERVAL_MS);
    ei_printf(" ms\n");
    ei_printf("\tFrame size: %d\n", EI_CLASSIFIER_DSP_INPUT_FRAME_SIZE);
    ei_printf("\tSample length: %d ms\n", EI_CLASSIFIER_RAW_SAMPLE_COUNT / 16);
    ei_printf("\tNo. of classes: %d\n",
        sizeof(ei_classifier_inferencing_categories) / sizeof(ei_classifier_inferencing_categories[0]));

    ei_sleep(2000);

    if (!microphone_inference_start(EI_CLASSIFIER_RAW_SAMPLE_COUNT)) {
        ei_printf("ERR: Could not allocate audio buffer\r\n");
        return;
    }

    Serial.println("Arm the System to start");
}

void loop() {
    // Check buttons every loop
    handleButtons();

    // If disarmed, do nothing except keep LED bar off
    if (!systemArmed) {
        bar.setLevel(0);
        delay(20);
        return;
    }

    // Record one inference window
    if (!microphone_inference_record()) {
        ei_printf("ERR: Failed to record audio...\n");
        return;
    }

    // Prepare Edge Impulse signal
    signal_t signal;
    signal.total_length = EI_CLASSIFIER_RAW_SAMPLE_COUNT;
    signal.get_data = &microphone_audio_signal_get_data;

    ei_impulse_result_t result = { 0 };
    EI_IMPULSE_ERROR r = run_classifier(&signal, &result, debug_nn);

    if (r != EI_IMPULSE_OK) {
        ei_printf("ERR: Failed to run classifier (%d)\n", r);
        return;
    }

    float help_score = 0.0f;
    float unknown_score = 0.0f;
    float noise_score = 0.0f;

    // Extract class scores
    for (size_t ix = 0; ix < EI_CLASSIFIER_LABEL_COUNT; ix++) {
        const char *label = result.classification[ix].label;
        float value = result.classification[ix].value;

        if (strcmp(label, "help") == 0) {
            help_score = value;
        }
        else if (strcmp(label, "unknown") == 0) {
            unknown_score = value;
        }
        else if (strcmp(label, "noise") == 0) {
            noise_score = value;
        }
    }

    // Detection logic: help must be above threshold and clearly above other classes
    if (help_score > HELP_THRESHOLD &&
        help_score > unknown_score + 0.15f &&
        help_score > noise_score + 0.15f) {
        if (help_hits < REQUIRED_HITS) {
            help_hits++;
        }
    } else {
        help_hits = 0;
    }

    // Trigger alert if enough consecutive detections occur
    if (help_hits >= REQUIRED_HITS && (millis() - lastAlertTime > ALERT_COOLDOWN_MS)) {
        lastAlertTime = millis();

        if (!alertLatched) {
            Serial.println(">>> HELP DETECTED");
            Serial.print("help: ");
            Serial.print(help_score, 3);
            Serial.print(" | unknown: ");
            Serial.print(unknown_score, 3);
            Serial.print(" | noise: ");
            Serial.println(noise_score, 3);

            bar.setLevel(10);
            sendBleAlert(help_score, unknown_score, noise_score);
            alertLatched = true;
        }
    } else {
        if (alertLatched) {
            clearBleAlert();
            alertLatched = false;
        }
        bar.setLevel(0);
    }

#if EI_CLASSIFIER_HAS_ANOMALY == 1
    if (help_hits >= REQUIRED_HITS) {
        ei_printf("  anomaly score: ");
        ei_printf_float(result.anomaly);
        ei_printf("\n");
    }
#endif
}

// Copy microphone samples into inference buffer
static void audio_inference_callback(uint32_t n_bytes) {
    for (uint32_t i = 0; i < (n_bytes >> 1); i++) {
        inference.buffer[inference.buf_count++] = sampleBuffer[i];

        if (inference.buf_count >= inference.n_samples) {
            inference.buf_count = 0;
            inference.buf_ready = 1;
        }
    }
}

// Background audio capture task
static void capture_samples(void *arg) {
    const int32_t i2s_bytes_to_read = (uint32_t)arg;
    size_t bytes_read = 0;

    while (record_status) {
        int available_bytes = I2S.available();

        if (available_bytes <= 0) {
            delay(1);
            continue;
        }

        int bytes_to_read = i2s_bytes_to_read;
        if (available_bytes < bytes_to_read) {
            bytes_to_read = available_bytes;
        }

        bytes_read = I2S.readBytes((char *)sampleBuffer, bytes_to_read);

        if (bytes_read <= 0) {
            ei_printf("Error in I2S readBytes: %d\n", (int)bytes_read);
        } else {
            // Slight gain boost for microphone input
            for (int x = 0; x < (int)(bytes_read / 2); x++) {
                sampleBuffer[x] = (int16_t)(sampleBuffer[x]) * 2;
            }

            if (record_status) {
                audio_inference_callback(bytes_read);
            } else {
                break;
            }
        }
    }

    vTaskDelete(NULL);
}

// Allocate inference buffer and start background capture
static bool microphone_inference_start(uint32_t n_samples) {
    inference.buffer = (int16_t *)malloc(n_samples * sizeof(int16_t));

    if (inference.buffer == NULL) {
        return false;
    }

    inference.buf_count = 0;
    inference.n_samples = n_samples;
    inference.buf_ready = 0;

    ei_sleep(100);
    record_status = true;

    xTaskCreate(capture_samples, "CaptureSamples", 1024 * 32, (void *)sample_buffer_size, 10, NULL);

    return true;
}

// Wait until one full audio window is ready
static bool microphone_inference_record(void) {
    while (inference.buf_ready == 0) {
        delay(10);
    }

    inference.buf_ready = 0;
    return true;
}

// Convert int16 audio to float for Edge Impulse
static int microphone_audio_signal_get_data(size_t offset, size_t length, float *out_ptr) {
    numpy::int16_to_float(&inference.buffer[offset], out_ptr, length);
    return 0;
}

static void microphone_inference_end(void) {
    record_status = false;
    if (inference.buffer) {
        ei_free(inference.buffer);
        inference.buffer = nullptr;
    }
}

#if !defined(EI_CLASSIFIER_SENSOR) || EI_CLASSIFIER_SENSOR != EI_CLASSIFIER_SENSOR_MICROPHONE
#error "Invalid model for current sensor."
#endif