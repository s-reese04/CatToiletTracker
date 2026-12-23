#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <LittleFS.h>
#include <time.h>
#include <esp_camera.h>

// ENABLE_SMTP kommt aus den build_flags der platformio.ini
#define READYMAIL_TIME_SOURCE time(nullptr)
#include <ReadyMail.h>

// ==========================================
// HARDWARE
// ==========================================
// PIR-Ausgang (weiße Ader) an den RXD-Pin der Stiftleiste (G44).
// Der Grove-Port bleibt frei für Strom/USB.
constexpr int PIR_PIN = 44;

constexpr uint32_t PIR_WARMUP_MS = 30000;  // Sensor nach dem Einschalten beruhigen lassen
constexpr uint32_t COOLDOWN_MS   = 60000;  // Mindestabstand zwischen zwei Mails

// Kamera-Pins der Unit CamS3-5MP (PY260)
constexpr int CAM_PIN_PWDN  = -1;
constexpr int CAM_PIN_RESET = 21;
constexpr int CAM_PIN_XCLK  = 11;
constexpr int CAM_PIN_SIOD  = 17;
constexpr int CAM_PIN_SIOC  = 41;
constexpr int CAM_PIN_Y9    = 13;
constexpr int CAM_PIN_Y8    = 4;
constexpr int CAM_PIN_Y7    = 10;
constexpr int CAM_PIN_Y6    = 5;
constexpr int CAM_PIN_Y5    = 7;
constexpr int CAM_PIN_Y4    = 16;
constexpr int CAM_PIN_Y3    = 15;
constexpr int CAM_PIN_Y2    = 6;
constexpr int CAM_PIN_VSYNC = 42;
constexpr int CAM_PIN_HREF  = 18;
constexpr int CAM_PIN_PCLK  = 12;

// ==========================================
// KONFIGURATION AUS /secrets.txt
// ==========================================
struct Secrets {
    String wifiSsid;
    String wifiPassword;
    String smtpHost;
    uint16_t smtpPort = 465;
    String authorEmail;
    String authorPass;
    String recipientEmail;
};

Secrets secrets;

// ==========================================
// GLOBALE OBJEKTE
// ==========================================
WiFiClientSecure ssl_client;
SMTPClient smtp(ssl_client);

void smtpCallback(SMTPStatus status) {
    if (status.progress.available) {
        Serial.printf("SMTP Upload %s: %d%%\n",
                      status.progress.filename.c_str(),
                      status.progress.value);
    } else {
        Serial.printf("SMTP [%d] %s\n", status.state, status.text.c_str());
    }
}

// ==========================================
// SECRETS LADEN
// ==========================================
bool loadSecrets(const char* path, Secrets& out) {
    File file = LittleFS.open(path, FILE_READ);
    if (!file) {
        Serial.printf("Fehler: Konnte %s nicht öffnen.\n", path);
        return false;
    }

    while (file.available()) {
        String line = file.readStringUntil('\n');
        line.trim();
        if (line.length() == 0 || line.startsWith("#")) {
            continue;
        }

        int sep = line.indexOf('=');
        if (sep <= 0) {
            continue;
        }

        String key = line.substring(0, sep);
        String val = line.substring(sep + 1);
        key.trim();
        val.trim();

        if (key == "WIFI_SSID") out.wifiSsid = val;
        else if (key == "WIFI_PASSWORD") out.wifiPassword = val;
        else if (key == "SMTP_HOST") out.smtpHost = val;
        else if (key == "SMTP_PORT") out.smtpPort = static_cast<uint16_t>(val.toInt());
        else if (key == "AUTHOR_EMAIL") out.authorEmail = val;
        else if (key == "AUTHOR_PASS") out.authorPass = val;
        else if (key == "RECIPIENT_EMAIL") out.recipientEmail = val;
    }

    file.close();

    if (out.wifiSsid.isEmpty() || out.smtpHost.isEmpty() ||
        out.authorEmail.isEmpty() || out.authorPass.isEmpty() || out.recipientEmail.isEmpty()) {
        Serial.println("Fehler: Pflichtfelder in secrets.txt fehlen.");
        return false;
    }

    Serial.println("Konfiguration aus secrets.txt geladen.");
    return true;
}

// ==========================================
// WLAN VERBINDUNG & ZEITSYNCHRONISIERUNG
// ==========================================
bool connectWiFi(uint32_t timeoutMs = 20000) {
    if (WiFi.status() == WL_CONNECTED) return true;

    WiFi.mode(WIFI_STA);
    WiFi.begin(secrets.wifiSsid.c_str(), secrets.wifiPassword.c_str());
    Serial.print("Verbinde mit WLAN");
    const uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED) {
        if (millis() - start > timeoutMs) {
            Serial.println("\nWLAN-Verbindung fehlgeschlagen.");
            return false;
        }
        delay(500);
        Serial.print(".");
    }
    Serial.println("\nWLAN verbunden!");
    Serial.print("IP-Adresse: ");
    Serial.println(WiFi.localIP());
    return true;
}

void syncTime() {
    configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org", "time.nist.gov");
    const uint32_t start = millis();
    while (time(nullptr) < 1700000000 && millis() - start < 15000) {
        delay(200);
    }
}

// ==========================================
// KAMERA
// ==========================================
bool initCamera() {
    camera_config_t config = {};
    config.pin_pwdn     = CAM_PIN_PWDN;
    config.pin_reset    = CAM_PIN_RESET;
    config.pin_xclk     = CAM_PIN_XCLK;
    config.pin_sccb_sda = CAM_PIN_SIOD;
    config.pin_sccb_scl = CAM_PIN_SIOC;
    config.pin_d7       = CAM_PIN_Y9;
    config.pin_d6       = CAM_PIN_Y8;
    config.pin_d5       = CAM_PIN_Y7;
    config.pin_d4       = CAM_PIN_Y6;
    config.pin_d3       = CAM_PIN_Y5;
    config.pin_d2       = CAM_PIN_Y4;
    config.pin_d1       = CAM_PIN_Y3;
    config.pin_d0       = CAM_PIN_Y2;
    config.pin_vsync    = CAM_PIN_VSYNC;
    config.pin_href     = CAM_PIN_HREF;
    config.pin_pclk     = CAM_PIN_PCLK;

    config.xclk_freq_hz = 20000000;
    config.ledc_timer   = LEDC_TIMER_0;
    config.ledc_channel = LEDC_CHANNEL_0;
    config.pixel_format = PIXFORMAT_JPEG;
    config.frame_size   = FRAMESIZE_UXGA;      // 1600x1200
    config.jpeg_quality = 1;                   // PY260: 0 = hoch, 1 = normal, 2 = niedrig
    config.fb_count     = 2;
    config.fb_location  = CAMERA_FB_IN_PSRAM;
    config.grab_mode    = CAMERA_GRAB_LATEST;  // immer das neueste Bild

    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) {
        Serial.printf("Kamera-Init fehlgeschlagen: 0x%x\n", err);
        return false;
    }
    return true;
}

// Verwirft Bilder, damit sich die Belichtung einpendeln kann
void discardFrames(int count) {
    for (int i = 0; i < count; i++) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb) esp_camera_fb_return(fb);
        delay(100);
    }
}

// ==========================================
// FOTO PER MAIL SENDEN
// ==========================================
bool sendPhoto(const camera_fb_t *fb) {
    if (!connectWiFi()) return false;

    ssl_client.setInsecure(); // Für Tests; produktiv Root-CA hinterlegen

    const bool useSSL = (secrets.smtpPort == 465);
    smtp.connect(secrets.smtpHost.c_str(), secrets.smtpPort, smtpCallback, useSSL);
    if (!smtp.isConnected()) {
        Serial.println("SMTP-Verbindung fehlgeschlagen.");
        smtp.stop();
        return false;
    }

    smtp.authenticate(secrets.authorEmail.c_str(),
                      secrets.authorPass.c_str(),
                      readymail_auth_password);
    if (!smtp.isAuthenticated()) {
        Serial.println("SMTP-Authentifizierung fehlgeschlagen.");
        smtp.stop();
        return false;
    }

    char stamp[32] = "unbekannt";
    time_t now = time(nullptr);
    struct tm tmNow;
    localtime_r(&now, &tmNow);
    strftime(stamp, sizeof(stamp), "%d.%m.%Y %H:%M:%S", &tmNow);

    SMTPMessage msg;
    msg.headers.add(rfc822_from, "ESP32-S3 CAM <" + secrets.authorEmail + ">");
    msg.headers.add(rfc822_to, "Empfaenger <" + secrets.recipientEmail + ">");
    msg.headers.add(rfc822_subject, String("Bewegung erkannt: ") + stamp);
    msg.text.body(String("Der PIR-Sensor hat am ") + stamp + " ausgeloest. Foto im Anhang.");

    // Anhang direkt aus dem Kamerapuffer (RAM), ohne Datei
    Attachment attachment;
    attachment.filename = "foto.jpg";
    attachment.name = "foto.jpg";
    attachment.mime = "image/jpeg";
    attachment.attach_file.blob = fb->buf;
    attachment.attach_file.blob_size = fb->len;
    msg.attachments.add(attachment, attach_type_attachment);

    const bool ok = smtp.send(msg);
    smtp.stop();
    return ok;
}

void captureAndSend() {
    discardFrames(2);
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) {
        Serial.println("Fehler: Kein Bild von der Kamera.");
        return;
    }
    Serial.printf("Foto aufgenommen (%u Bytes), sende...\n", (unsigned)fb->len);
    Serial.println(sendPhoto(fb) ? "E-Mail gesendet." : "Versand fehlgeschlagen.");
    esp_camera_fb_return(fb);
}

// ==========================================
// SETUP & LOOP
// ==========================================
void halt(const char *reason) {
    while (true) {
        Serial.println(reason);
        delay(2000);
    }
}

void setup() {
    Serial.begin(115200);
    delay(2000);
    Serial.println("\n--- CatToiletTracker ---");

    pinMode(PIR_PIN, INPUT_PULLDOWN);

    if (!LittleFS.begin(false)) halt("Fehler: LittleFS konnte nicht gemountet werden.");
    if (!loadSecrets("/secrets.txt", secrets)) halt("Konfigurationsfehler.");
    if (!initCamera()) halt("Kamerafehler.");

    connectWiFi();
    syncTime();   // SNTP holt die Zeit auch nach, falls WLAN erst später kommt
    discardFrames(10);

    Serial.println("Warte, bis der PIR-Sensor bereit ist...");
    while (millis() < PIR_WARMUP_MS) delay(100);
    Serial.println("Bereit. 'f' senden für ein Testfoto.");
}

void loop() {
    static bool lastState = false;
    static bool hasSent = false;
    static uint32_t lastTrigger = 0;

    // Test ohne Sensor: "f" im seriellen Monitor löst ein Foto aus (ohne Cooldown)
    if (Serial.available() && Serial.read() == 'f') {
        Serial.println("Manueller Test...");
        captureAndSend();
    }

    const bool state = digitalRead(PIR_PIN) == HIGH;
    
    static uint32_t lastPrint = 0;
    if (millis() - lastPrint >= 500) {
      lastPrint = millis();
      Serial.printf("PIR(G%d)=%d\n", PIR_PIN, digitalRead(PIR_PIN));
    }

    // Nur auf die steigende Flanke reagieren
    if (state && !lastState) {
        if (!hasSent || millis() - lastTrigger >= COOLDOWN_MS) {
            Serial.println("Bewegung erkannt!");
            lastTrigger = millis();
            hasSent = true;
            captureAndSend();
        } else {
            Serial.println("Bewegung ignoriert (Cooldown).");
        }
    }
    lastState = state;
    delay(50);
}
