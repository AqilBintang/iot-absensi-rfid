// ============================================================
// SISTEM ABSENSI RFID — ESP32 (versi MQTT)
// Arsitektur: ESP32 → MQTT → Node-RED → Supabase
//
// Library yang dibutuhkan (install via Arduino Library Manager):
//   - MFRC522            (by miguelbalboa)       v1.4+
//   - LiquidCrystal_I2C  (by Frank de Brabander)
//   - ArduinoJson        (by Benoit Blanchon)    v6+
//   - PubSubClient       (by Nick O'Leary)       v2.8+
//
// Wiring RC522:
//   RC522 SDA  -> GPIO5
//   RC522 SCK  -> GPIO18
//   RC522 MOSI -> GPIO23
//   RC522 MISO -> GPIO19
//   RC522 RST  -> GPIO27
//   RC522 3.3V -> 3V3
//   RC522 GND  -> GND
//
// Wiring LCD I2C (16x2):
//   LCD SDA -> GPIO21
//   LCD SCL -> GPIO22
//   LCD VCC -> 5V
//   LCD GND -> GND
//
// Wiring Buzzer:
//   Buzzer + -> GPIO2
//   Buzzer - -> GND
// ============================================================

#include <WiFi.h>
#include <PubSubClient.h>
#include <SPI.h>
#include <MFRC522.h>
#include <Wire.h>
#include <LiquidCrystal_I2C.h>
#include <ArduinoJson.h>

// ============================================================
// ── KONFIGURASI — ubah bagian ini saja ──────────────────────
// ============================================================

// WiFi
const char* WIFI_SSID     = "Gua";
const char* WIFI_PASSWORD = "katasandi";

// MQTT Broker (IP laptop yang menjalankan Mosquitto)
const char* MQTT_HOST     = "192.168.31.113";
const int   MQTT_PORT     = 1883;
const char* MQTT_USER     = "esp32_user";
const char* MQTT_PASS     = "admin123";

// Identitas perangkat — ganti tiap ESP32 beda (esp32_1, esp32_2, dst)
const char* DEVICE_ID     = "esp32_1";

// ── Pin ──────────────────────────────────────────────────────
#define SS_PIN     5
#define RST_PIN    27
#define BUZZER_PIN 2

// ── LCD ──────────────────────────────────────────────────────
LiquidCrystal_I2C lcd(0x27, 16, 2);  // ganti 0x27 → 0x3F jika LCD blank

// ── Interval debounce kartu ──────────────────────────────────
#define DEBOUNCE_MS 5000UL

// ── Batas coba reconnect WiFi sebelum restart ────────────────
#define WIFI_MAX_RETRY 20

// ============================================================
// ── Objek global ────────────────────────────────────────────
// ============================================================
MFRC522      rfid(SS_PIN, RST_PIN);
WiFiClient   wifiClient;
PubSubClient mqtt(wifiClient);

String        uidTerakhir        = "";
unsigned long waktuScanTerakhir  = 0;
bool          responDiterima     = false;  // flag: keluar dari tunggu loop setelah respon pertama

// ============================================================
// ── Buzzer ──────────────────────────────────────────────────
// ============================================================
void bipPendek() {
  digitalWrite(BUZZER_PIN, HIGH); delay(100); digitalWrite(BUZZER_PIN, LOW);
}
void bipPanjang() {
  digitalWrite(BUZZER_PIN, HIGH); delay(600); digitalWrite(BUZZER_PIN, LOW);
}
void bipDua() {
  bipPendek(); delay(100); bipPendek();
}

// ============================================================
// ── LCD helper ──────────────────────────────────────────────
// ============================================================
void lcdTampil(const String& baris1, const String& baris2 = "") {
  lcd.clear();
  lcd.setCursor(0, 0);
  lcd.print(baris1.substring(0, 16));
  if (baris2.length() > 0) {
    lcd.setCursor(0, 1);
    lcd.print(baris2.substring(0, 16));
  }
}

// ============================================================
// ── Koneksi WiFi ────────────────────────────────────────────
// ============================================================
void connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  Serial.print("[WiFi] Menghubungkan ke ");
  Serial.println(WIFI_SSID);
  lcdTampil("Connecting WiFi", String(WIFI_SSID).substring(0, 16));
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  int attempt = 0;
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
    if (++attempt >= WIFI_MAX_RETRY) {
      Serial.println("\n[WiFi] Gagal! Restart...");
      lcdTampil("WiFi Gagal!", "Restart...");
      delay(2000);
      ESP.restart();
    }
  }
  Serial.println();
  Serial.print("[WiFi] Terhubung, IP: ");
  Serial.println(WiFi.localIP());
  lcdTampil("WiFi OK!", WiFi.localIP().toString());
  delay(1500);
}

// ============================================================
// ── Callback MQTT — terima balasan dari Node-RED ─────────────
// ============================================================
void mqttCallback(char* topic, byte* message, unsigned int length) {
  String msg = "";
  for (unsigned int i = 0; i < length; i++) msg += (char)message[i];

  Serial.print("[MQTT] Respon: ");
  Serial.println(msg);

  StaticJsonDocument<256> resp;
  DeserializationError err = deserializeJson(resp, msg);
  if (err) {
    lcdTampil("Format Error!", "");
    bipPanjang();
    delay(2000);
    lcdTampil("Tempelkan", "Kartu RFID...");
    return;
  }

  // Abaikan respon jika UID tidak cocok dengan scan terakhir
  String uidRespon = resp["uid"] | "";
  if (uidRespon.length() > 0 && uidRespon != uidTerakhir) {
    Serial.println("[MQTT] Respon diabaikan (UID beda: " + uidRespon + " != " + uidTerakhir + ")");
    return;
  }

  // Tandai respon sudah diterima agar while-loop berhenti
  responDiterima = true;

  String status = resp["status"] | "";
  String nama   = resp["nama"]   | "";
  String pesan  = resp["pesan"]  | "";

  if (status == "ok") {
    bipPendek();
    lcdTampil("Hadir: OK!", nama.substring(0, 16));
    Serial.println("[OK] Absensi berhasil: " + nama);
  } else if (status == "tidak_dikenal") {
    bipPanjang();
    lcdTampil("Kartu Unknown!", "Daftar di Web");
    Serial.println("[WARN] Kartu tidak dikenal.");
  } else {
    bipDua();
    lcdTampil("Info:", pesan.substring(0, 16));
  }

  delay(2000);
  lcdTampil("Tempelkan", "Kartu RFID...");
}

// ============================================================
// ── Koneksi MQTT ────────────────────────────────────────────
// ============================================================
void connectMQTT() {
  while (!mqtt.connected()) {
    Serial.print("[MQTT] Connecting...");
    lcdTampil("Connecting MQTT", MQTT_HOST);

    String clientId = "ESP32-";
    clientId += String(DEVICE_ID);

    if (mqtt.connect(clientId.c_str(), MQTT_USER, MQTT_PASS)) {
      Serial.println(" OK!");
      lcdTampil("MQTT OK!", "");
      delay(1000);

      // Subscribe ke topic balasan dari Node-RED
      String topicBalas = "absensi/";
      topicBalas += DEVICE_ID;
      topicBalas += "/respon";
      mqtt.subscribe(topicBalas.c_str());
      Serial.print("[MQTT] Subscribe: ");
      Serial.println(topicBalas);
    } else {
      Serial.print(" Gagal, rc=");
      Serial.print(mqtt.state());
      Serial.println(" coba lagi 3 detik...");
      lcdTampil("MQTT Gagal!", "Retry...");
      delay(3000);
    }
  }
}

// ============================================================
// ── Baca UID dari kartu RFID ─────────────────────────────────
// ============================================================
String bacaUID() {
  String uid = "";
  for (byte i = 0; i < rfid.uid.size; i++) {
    if (rfid.uid.uidByte[i] < 0x10) uid += "0";
    uid += String(rfid.uid.uidByte[i], HEX);
  }
  uid.toUpperCase();
  return uid;
}

// ============================================================
// ── Kirim scan ke Node-RED via MQTT ─────────────────────────
// ============================================================
void kirimScan(const String& uid) {
  // ── Debounce ───────────────────────────────────────────────
  // Blokir semua scan (UID apapun) selama window DEBOUNCE_MS
  // agar RC522 tidak baca ulang kartu yang masih menempel
  unsigned long sekarang = millis();
  if ((sekarang - waktuScanTerakhir) < DEBOUNCE_MS) {
    Serial.println("[Debounce] Terlalu cepat, diabaikan (UID: " + uid + ")");
    return;
  }
  uidTerakhir       = uid;
  waktuScanTerakhir = sekarang;

  lcdTampil("Mengirim...", uid.substring(0, 16));
  bipPendek();

  // ── Buat payload JSON ──────────────────────────────────────
  StaticJsonDocument<128> doc;
  doc["uid"]    = uid;
  doc["device"] = DEVICE_ID;
  char payload[128];
  serializeJson(doc, payload);

  // ── Publish ke topic MQTT ──────────────────────────────────
  String topicScan = "absensi/";
  topicScan += DEVICE_ID;
  topicScan += "/scan";

  Serial.print("[MQTT] Publish ke: ");
  Serial.println(topicScan);
  Serial.print("[MQTT] Payload: ");
  Serial.println(payload);

  if (mqtt.publish(topicScan.c_str(), payload)) {
    lcdTampil("Menunggu...", "Respon server");
    // Tunggu respon dari Node-RED, keluar segera setelah respon pertama
    responDiterima = false;
    unsigned long tunggu = millis();
    while (millis() - tunggu < 5000 && !responDiterima) {
      mqtt.loop();
      yield();
      delay(10);
    }
    if (!responDiterima) {
      // Timeout — tidak ada respon dari server
      lcdTampil("Timeout!", "Coba lagi...");
      bipDua();
      delay(2000);
      lcdTampil("Tempelkan", "Kartu RFID...");
    }
  } else {
    lcdTampil("Publish Gagal!", "");
    bipPanjang();
    delay(2000);
    lcdTampil("Tempelkan", "Kartu RFID...");
  }
}

// ============================================================
// ── Setup ────────────────────────────────────────────────────
// ============================================================
void setup() {
  Serial.begin(9600);
  delay(500);

  pinMode(BUZZER_PIN, OUTPUT);
  digitalWrite(BUZZER_PIN, LOW);

  Wire.begin(21, 22);
  lcd.init();
  lcd.backlight();
  lcdTampil("Sistem Absensi", "RFID v4 MQTT");
  delay(1500);

  Serial.println("============================");
  Serial.println("  Sistem Absensi RFID MQTT");
  Serial.println("============================");

  SPI.begin(18, 19, 23, SS_PIN);
  rfid.PCD_Init();

  byte v = rfid.PCD_ReadRegister(MFRC522::VersionReg);
  Serial.print("[RC522] Version: 0x");
  Serial.println(v, HEX);

  if (v == 0x00 || v == 0xFF) {
    Serial.println("[ERROR] RC522 tidak terdeteksi! Cek wiring.");
    lcdTampil("RC522 ERROR!", "Cek Wiring");
    while (true) delay(1000);
  }
  Serial.println("[RC522] OK!");

  connectWiFi();

  mqtt.setBufferSize(512);  // default 256 terlalu kecil, payload bisa ter-drop
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(mqttCallback);
  connectMQTT();

  Serial.println("[Siap] Tempelkan kartu RFID...");
  lcdTampil("Tempelkan", "Kartu RFID...");
}

// ============================================================
// ── Loop ─────────────────────────────────────────────────────
// ============================================================
void loop() {
  // ── Jaga koneksi WiFi ─────────────────────────────────────
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Koneksi putus, reconnect...");
    lcdTampil("WiFi putus...", "Reconnect");
    connectWiFi();
  }

  // ── Jaga koneksi MQTT ─────────────────────────────────────
  if (!mqtt.connected()) {
    connectMQTT();
  }
  mqtt.loop();

  // ── Cek kartu RFID ────────────────────────────────────────
  if (!rfid.PICC_IsNewCardPresent()) return;
  if (!rfid.PICC_ReadCardSerial())   return;

  String uid = bacaUID();
  Serial.println();
  Serial.println("============================");
  Serial.print("[Kartu] UID: ");
  Serial.println(uid);

  kirimScan(uid);

  rfid.PICC_HaltA();
  rfid.PCD_StopCrypto1();
  delay(1000);  // beri jeda agar kartu sempat dijauhkan sebelum loop berikutnya
}