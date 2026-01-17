#include <Wire.h>
#include <RTClib.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <AsyncTelegram2.h>
#include <vector>
#include <EEPROM.h>

boolean aktifkanKalibrasi = false;

// KONFIGURASI 
#define WIFI_SSID ".."
#define WIFI_PASSWORD "..."
#define BOT_TOKEN "8033416209:AAEDDxYV6fyVsNZTpKtWCZ9VuJAWiyQy01Q"
#define CHAT_ID 6799211654  // Ubah dari string ke int64_t

// PIN DEFINISI 
#define SOIL_MOISTURE_PIN 34
#define WATER_PUMP_PIN 18
#define FERTILIZER_PUMP_PIN 19
#define BUZZER_PIN 2

// PARAMETER 
#define MOISTURE_THRESHOLD 30
#define WATERING_DURATION 15000
#define FERTILIZING_DURATION 13000
#define DRY_VALUE 4095
#define WET_VALUE 0
#define TELEGRAM_CHECK_INTERVAL 1000  // AsyncTelegram2 lebih efisien
#define MAX_SCHEDULES 10

// Timezone definition
#define MYTZ "WIB-7"

//  OBJEK LIBRARY 
RTC_DS3231 rtc;
WiFiClientSecure client;
AsyncTelegram2 bot(client);

//  VARIABEL GLOBAL 
struct FertilizerSchedule {
  int hour;
  int minute;
  bool triggered;
};

std::vector<FertilizerSchedule> jadwalPupuk;

bool pompaAirManual = false;
bool pompaPupukManual = false;
bool pompaAirAktif = false;
bool pompaPupukAktif = false;
unsigned long terakhirPesan = 0;

#define EEPROM_SIZE 100
#define EEPROM_JADWAL_START 0

//  FUNGSI SETUP 
void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\n\n===== Smart Farming System Starting =====");

  EEPROM.begin(EEPROM_SIZE);
  muatJadwalDariEEPROM();
  if (jadwalPupuk.empty()) {
    jadwalPupuk.push_back({8, 0, false});
    jadwalPupuk.push_back({20, 0, false});
    simpanJadwalKeEEPROM();
    Serial.println("Default schedules loaded and saved to EEPROM: 08:00 and 20:00");
  } else {
    Serial.println("Schedules loaded from EEPROM");
  }

  Wire.begin();

  // Inisialisasi RTC
  if (!rtc.begin()) {
    Serial.println("RTC Gagal!");
    while (1) {
      digitalWrite(BUZZER_PIN, HIGH);
      delay(200);
      digitalWrite(BUZZER_PIN, LOW);
      delay(200);
    }
  }

  if (aktifkanKalibrasi) {
    rtc.adjust(DateTime(F(__DATE__), F(__TIME__)));
  }

  // Inisialisasi Pin
  pinMode(WATER_PUMP_PIN, OUTPUT);
  pinMode(FERTILIZER_PUMP_PIN, OUTPUT);
  pinMode(BUZZER_PIN, OUTPUT);

  digitalWrite(WATER_PUMP_PIN, LOW);
  digitalWrite(FERTILIZER_PUMP_PIN, LOW);
  digitalWrite(BUZZER_PIN, LOW);

  Serial.println("All pins initialized, pumps are OFF");

  // Tes buzzer
  digitalWrite(BUZZER_PIN, HIGH);
  delay(300);
  digitalWrite(BUZZER_PIN, LOW);

  // Koneksi WiFi
  koneksiWiFi();

  // Sync time with NTP
  configTzTime(MYTZ, "time.google.com", "time.windows.com", "pool.ntp.org");
  client.setInsecure();

  // Setup AsyncTelegram2
  bot.setUpdateTime(TELEGRAM_CHECK_INTERVAL);
  bot.setTelegramToken(BOT_TOKEN);

  // Test bot connection
  Serial.print("\nTest Telegram connection... ");
  if (bot.begin()) {
    Serial.println("OK");

    // Kirim notifikasi startup
    kirimNotifikasi("🌱 Smart Farming System Started 🌱\nSystem is ready and operational");
  } else {
    Serial.println("NOK");
  }
}

//  FUNGSI UTAMA 
void loop() {
  // Handle WiFi
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("WiFi connection lost! Reconnecting...");
    koneksiWiFi();
  }

  // Reset jadwal pada tengah malam
  resetJadwalHarian();

  // Update data setiap 1 detik
  unsigned long currentMillis = millis();
  if (currentMillis - terakhirPesan >= 1000) {
    terakhirPesan = currentMillis;

    DateTime sekarang = rtc.now();
    int kelembaban = bacaKelembaban();
    kontrolPompaOtomatis(sekarang, kelembaban);
    updateSerial(sekarang, kelembaban);
    kontrolBuzzer();
  }

  // Handle pesan Telegram dengan AsyncTelegram2
  handlePesanTelegram();
}

void resetJadwalHarian() {
  static int lastDay = -1;
  DateTime sekarang = rtc.now();

  if (sekarang.day() != lastDay) {
    lastDay = sekarang.day();
    for (size_t i = 0; i < jadwalPupuk.size(); i++) {
      jadwalPupuk[i].triggered = false;
    }
    Serial.println("Jadwal pupuk telah direset untuk hari baru");
  }
}

// FUNGSI SENSOR & AKTUATOR 
int bacaKelembaban() {
  int nilai = analogRead(SOIL_MOISTURE_PIN);
  int persen = map(nilai, DRY_VALUE, WET_VALUE, 0, 100);
  return constrain(persen, 0, 100);
}

void kontrolPompaOtomatis(DateTime waktu, int kelembaban) {
  static unsigned long mulaiPompaAir = 0;
  static unsigned long mulaiPompaPupuk = 0;
  static bool penyiramanAktif = false;
  static bool pemupukanAktif = false;

  // Kontrol pompa air otomatis
  if (!pompaAirManual) {
    if (kelembaban < MOISTURE_THRESHOLD && !penyiramanAktif) {
      penyiramanAktif = true;
      mulaiPompaAir = millis();
      kirimNotifikasi("💧 Pompa air aktif otomatis\nKelembaban: " + String(kelembaban) + "%");
      Serial.println("INFO: Penyiraman otomatis dimulai");
    }
    else if (penyiramanAktif && (millis() - mulaiPompaAir >= WATERING_DURATION)) {
      penyiramanAktif = false;
      kirimNotifikasi("💧 Pompa air berhenti\nDurasi: " + String(WATERING_DURATION / 1000) + " detik");
      Serial.println("INFO: Penyiraman otomatis selesai");
    }
  }

  // Kontrol pompa pupuk otomatis
  if (!pompaPupukManual) {
    for (size_t i = 0; i < jadwalPupuk.size(); i++) {
      if (waktu.hour() == jadwalPupuk[i].hour &&
          waktu.minute() == jadwalPupuk[i].minute &&
          !jadwalPupuk[i].triggered) {
        jadwalPupuk[i].triggered = true;
        pemupukanAktif = true;
        mulaiPompaPupuk = millis();
        kirimNotifikasi("🌱 Pompa pupuk aktif berdasarkan jadwal\nJadwal: " +
                        String(jadwalPupuk[i].hour) + ":" +
                        (jadwalPupuk[i].minute < 10 ? "0" : "") + String(jadwalPupuk[i].minute));
        Serial.println("INFO: Pemupukan terjadwal dimulai");
      }
    }

    if (pemupukanAktif && (millis() - mulaiPompaPupuk >= FERTILIZING_DURATION)) {
      pemupukanAktif = false;
      kirimNotifikasi("🌱 Pompa pupuk berhenti\nDurasi: " +
                      String(FERTILIZING_DURATION / 1000) + " detik");
      Serial.println("INFO: Pemupukan terjadwal selesai");
    }
  }

  // Update status aktual pompa
  pompaAirAktif = pompaAirManual || penyiramanAktif;
  pompaPupukAktif = pompaPupukManual || pemupukanAktif;

  // Terapkan status ke GPIO
  digitalWrite(WATER_PUMP_PIN, pompaAirAktif ? HIGH : LOW);
  digitalWrite(FERTILIZER_PUMP_PIN, pompaPupukAktif ? HIGH : LOW);

  // Debug output
  static bool lastWaterPumpState = false;
  static bool lastFertilizerPumpState = false;

  if (pompaAirAktif != lastWaterPumpState) {
    Serial.println("Pompa Air: " + String(pompaAirAktif ? "ON" : "OFF") +
                   " (Manual: " + String(pompaAirManual ? "YES" : "NO") + ")");
    lastWaterPumpState = pompaAirAktif;
  }

  if (pompaPupukAktif != lastFertilizerPumpState) {
    Serial.println("Pompa Pupuk: " + String(pompaPupukAktif ? "ON" : "OFF") +
                   " (Manual: " + String(pompaPupukManual ? "YES" : "NO") + ")");
    lastFertilizerPumpState = pompaPupukAktif;
  }
}

void kontrolBuzzer() {
  int kelembaban = bacaKelembaban();

  // Buzzer berbunyi jika kelembaban terlalu rendah dan tidak ada penyiraman
  if (kelembaban < MOISTURE_THRESHOLD && !pompaAirAktif) {
    static unsigned long lastBuzzer = 0;
    unsigned long currentTime = millis();

    if (currentTime - lastBuzzer >= 5000) { // Buzzer setiap 5 detik
      digitalWrite(BUZZER_PIN, HIGH);
      delay(100);
      digitalWrite(BUZZER_PIN, LOW);
      delay(100);
      digitalWrite(BUZZER_PIN, HIGH);
      delay(100);
      digitalWrite(BUZZER_PIN, LOW);
      lastBuzzer = currentTime;
    }
  }
}

//  FUNGSI JADWAL 
bool tambahJadwal(int hour, int minute) {
  if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
    return false;
  }

  for (size_t i = 0; i < jadwalPupuk.size(); i++) {
    if (jadwalPupuk[i].hour == hour && jadwalPupuk[i].minute == minute) {
      return false;
    }
  }

  if (jadwalPupuk.size() >= MAX_SCHEDULES) {
    return false;
  }

  FertilizerSchedule jadwalBaru = {hour, minute, false};
  jadwalPupuk.push_back(jadwalBaru);
  simpanJadwalKeEEPROM();

  Serial.println("Jadwal baru ditambahkan: " + String(hour) + ":" +
                 (minute < 10 ? "0" : "") + String(minute));
  return true;
}

bool editJadwal(int index, int newHour, int newMinute) {
  if (index < 0 || index >= jadwalPupuk.size()) {
    return false;
  }

  if (newHour < 0 || newHour > 23 || newMinute < 0 || newMinute > 59) {
    return false;
  }

  for (size_t i = 0; i < jadwalPupuk.size(); i++) {
    if (i != index && jadwalPupuk[i].hour == newHour && jadwalPupuk[i].minute == newMinute) {
      return false;
    }
  }

  int oldHour = jadwalPupuk[index].hour;
  int oldMinute = jadwalPupuk[index].minute;

  jadwalPupuk[index].hour = newHour;
  jadwalPupuk[index].minute = newMinute;
  jadwalPupuk[index].triggered = false;

  char oldTimeStr[6], newTimeStr[6];
  sprintf(oldTimeStr, "%02d:%02d", oldHour, oldMinute);
  sprintf(newTimeStr, "%02d:%02d", newHour, newMinute);

  simpanJadwalKeEEPROM();

  Serial.println("Jadwal diubah: " + String(oldTimeStr) + " -> " + String(newTimeStr));
  return true;
}

bool hapusJadwal(int index) {
  if (index < 0 || index >= jadwalPupuk.size()) {
    return false;
  }

  int hour = jadwalPupuk[index].hour;
  int minute = jadwalPupuk[index].minute;

  jadwalPupuk.erase(jadwalPupuk.begin() + index);
  simpanJadwalKeEEPROM();

  Serial.println("Jadwal dihapus: " + String(hour) + ":" +
                 (minute < 10 ? "0" : "") + String(minute));
  return true;
}

void hapusSemuaJadwal() {
  jadwalPupuk.clear();
  simpanJadwalKeEEPROM();
  Serial.println("Semua jadwal telah dihapus");
}

//  FUNGSI EEPROM 
void simpanJadwalKeEEPROM() {
  int alamat = EEPROM_JADWAL_START;

  // Simpan jumlah jadwal
  int jumlahJadwal = jadwalPupuk.size();
  EEPROM.write(alamat, jumlahJadwal);
  alamat++;

  // Simpan setiap jadwal
  for (int i = 0; i < jumlahJadwal; i++) {
    EEPROM.write(alamat++, jadwalPupuk[i].hour);
    EEPROM.write(alamat++, jadwalPupuk[i].minute);
    EEPROM.write(alamat++, jadwalPupuk[i].triggered ? 1 : 0);
  }

  EEPROM.commit();
  Serial.println("Jadwal disimpan ke EEPROM");
}

void muatJadwalDariEEPROM() {
  jadwalPupuk.clear();
  int alamat = EEPROM_JADWAL_START;

  // Baca jumlah jadwal
  int jumlahJadwal = EEPROM.read(alamat);
  alamat++;

  // Validasi jumlah jadwal
  if (jumlahJadwal < 0 || jumlahJadwal > MAX_SCHEDULES) {
    Serial.println("Data EEPROM tidak valid, menggunakan jadwal default");
    return;
  }

  // Baca setiap jadwal
  for (int i = 0; i < jumlahJadwal; i++) {
    FertilizerSchedule jadwal;
    jadwal.hour = EEPROM.read(alamat++);
    jadwal.minute = EEPROM.read(alamat++);
    jadwal.triggered = EEPROM.read(alamat++) == 1;

    // Validasi data jadwal
    if (jadwal.hour >= 0 && jadwal.hour <= 23 &&
        jadwal.minute >= 0 && jadwal.minute <= 59) {
      jadwalPupuk.push_back(jadwal);
    }
  }

  Serial.println("Jadwal dimuat dari EEPROM: " + String(jadwalPupuk.size()) + " jadwal");
}

//  FUNGSI TAMPILAN 
void updateSerial(DateTime waktu, int kelembaban) {
  char waktuStr[20];
  sprintf(waktuStr, "%02d:%02d:%02d",
          waktu.hour(), waktu.minute(), waktu.second());

  Serial.print(waktuStr);
  Serial.print(" | Kelembaban: ");
  Serial.print(kelembaban);
  Serial.print("% | Pompa Air: ");
  Serial.print(pompaAirAktif ? "ON" : "OFF");
  Serial.print(" (");
  Serial.print(pompaAirManual ? "Manual" : "Auto");
  Serial.print(") | Pompa Pupuk: ");
  Serial.print(pompaPupukAktif ? "ON" : "OFF");
  Serial.print(" (");
  Serial.print(pompaPupukManual ? "Manual" : "Auto");
  Serial.println(")");
}

String formatWaktu(DateTime waktu) {
  char buffer[20];
  sprintf(buffer, "%02d:%02d:%02d %02d/%02d/%04d",
          waktu.hour(), waktu.minute(), waktu.second(),
          waktu.day(), waktu.month(), waktu.year());
  return String(buffer);
}

//  FUNGSI WIFI 
void koneksiWiFi() {
  Serial.print("Menghubungkan ke WiFi");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println();
    Serial.println("WiFi terhubung!");
    Serial.print("IP address: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println();
    Serial.println("Gagal terhubung ke WiFi!");
  }
}

//  FUNGSI NOTIFIKASI 
void kirimNotifikasi(String pesan) {
  if (WiFi.status() == WL_CONNECTED) {
    bot.sendTo(CHAT_ID, pesan);
    Serial.println("NOTIFIKASI: " + pesan);
  } else {
    Serial.println("WiFi tidak terhubung, notifikasi gagal dikirim: " + pesan);
  }
}

//  FUNGSI TELEGRAM 
void handlePesanTelegram() {
  TBMessage msg;

  if (bot.getNewMessage(msg)) {
    Serial.println("Pesan baru dari Telegram: " + msg.text);
    handlePerintah(msg);
  }
}

void handlePerintah(TBMessage &msg) {
  String text = msg.text;
  int64_t chatId = msg.sender.id;

  // Perintah dasar
  if (text == "/start") {
    String welcome = "💧 Sistem Smart Farming 💧\n";
    welcome += "/status - Status sistem\n";
    welcome += "/pompa_air_on - Nyalakan pompa air\n";
    welcome += "/pompa_air_off - Matikan pompa air\n";
    welcome += "/pompa_pupuk_on - Nyalakan pompa pupuk\n";
    welcome += "/pompa_pupuk_off - Matikan pompa pupuk\n";
    welcome += "/auto - Kembalikan ke mode otomatis\n";
    welcome += "/jadwal - Tampilkan jadwal pemupukan\n";
    welcome += "/tambah_jadwal - Tambah jadwal pemupukan\n";
    welcome += "/edit_jadwal - Edit jadwal pemupukan\n";
    welcome += "/hapus_jadwal - Hapus jadwal pemupukan\n";
    welcome += "/reset_jadwal - Hapus semua jadwal\n";
    welcome += "/test - Tes semua komponen\n";
    bot.sendMessage(msg, welcome);
  }
  else if (text == "/status") {
    DateTime sekarang = rtc.now();
    int kelembaban = bacaKelembaban();
    String status = "📊 *Status Sistem* 📊\n";
    status += "🕒 Waktu: " + formatWaktu(sekarang) + "\n";
    status += "💧 Kelembaban: " + String(kelembaban) + "%\n";
    status += "🚿 Pompa Air: " + String(pompaAirAktif ? "ON" : "OFF") + " (" + String(pompaAirManual ? "Manual" : "Auto") + ")\n";
    status += "🌱 Pompa Pupuk: " + String(pompaPupukAktif ? "ON" : "OFF") + " (" + String(pompaPupukManual ? "Manual" : "Auto") + ")\n";
    status += "\nJadwal Pemupukan:\n";
    if (jadwalPupuk.empty()) {
      status += "- Tidak ada jadwal\n";
    } else {
      for (size_t j = 0; j < jadwalPupuk.size(); j++) {
        status += "- " + String(j + 1) + ". " + String(jadwalPupuk[j].hour) + ":" +
                  (jadwalPupuk[j].minute < 10 ? "0" : "") + String(jadwalPupuk[j].minute);
        status += " " + String(jadwalPupuk[j].triggered ? "(Selesai)" : "(Belum)") + "\n";
      }
    }
    bot.sendMessage(msg, status);
  }
  else if (text == "/pompa_air_on") {
    pompaAirManual = true;
    Serial.println("COMMAND: Pompa air diaktifkan secara manual");
    String respon = "💧 Pompa air diaktifkan (MANUAL MODE)";
    bot.sendMessage(msg, respon);
  }
  else if (text == "/pompa_air_off") {
    pompaAirManual = false;
    String respon = "💧 Pompa air dimatikan (AUTO MODE)";
    Serial.println("COMMAND: Pompa air dikembalikan ke mode otomatis");
    bot.sendMessage(msg, respon);
  }
  else if (text == "/pompa_pupuk_on") {
    pompaPupukManual = true;
    Serial.println("COMMAND: Pompa pupuk diaktifkan secara manual");
    String respon = "🌱 Pompa pupuk diaktifkan (MANUAL MODE)";
    bot.sendMessage(msg, respon);
  }
  else if (text == "/pompa_pupuk_off") {
    pompaPupukManual = false;
    Serial.println("COMMAND: Pompa pupuk dikembalikan ke mode otomatis");
    String respon = "🌱 Pompa pupuk dimatikan (AUTO MODE)";
    bot.sendMessage(msg, respon);
  }
  else if (text == "/auto") {
    pompaAirManual = false;
    pompaPupukManual = false;
    Serial.println("COMMAND: Semua sistem dikembalikan ke mode otomatis");
    String respon = "✅ Semua pompa dikembalikan ke mode AUTO";
    bot.sendMessage(msg, respon);
  }
  else if (text == "/jadwal") {
    String respon = "📅 *Jadwal Pemupukan* 📅\n\n";
    if (jadwalPupuk.empty()) {
      respon += "Tidak ada jadwal pemupukan yang diatur.\n";
      respon += "Gunakan /tambah_jadwal untuk menambahkan jadwal baru.";
    } else {
      for (size_t j = 0; j < jadwalPupuk.size(); j++) {
        respon += String(j + 1) + ". " + String(jadwalPupuk[j].hour) + ":" +
                  (jadwalPupuk[j].minute < 10 ? "0" : "") + String(jadwalPupuk[j].minute);
        respon += " " + String(jadwalPupuk[j].triggered ? "(Selesai)" : "(Belum)") + "\n";
      }
    }
    bot.sendMessage(msg, respon);
  }
  else if (text == "/tambah_jadwal") {
    String instruksi = "Untuk menambahkan jadwal, kirim pesan dengan format:\n\n";
    instruksi += "/set HH:MM\n\n";
    instruksi += "Contoh untuk mengatur jadwal pukul 07:30:\n";
    instruksi += "/set 07:30";
    bot.sendMessage(msg, instruksi);
  }
  else if (text == "/hapus_jadwal") {
    String respon = "Untuk menghapus jadwal, kirim pesan dengan format:\n\n";
    respon += "/del NOMOR\n\n";
    respon += "Contoh untuk menghapus jadwal pertama:\n";
    respon += "/del 1\n\n";
    respon += "Daftar jadwal saat ini:\n";

    if (jadwalPupuk.empty()) {
      respon += "- Tidak ada jadwal";
    } else {
      for (size_t j = 0; j < jadwalPupuk.size(); j++) {
        respon += String(j + 1) + ". " + String(jadwalPupuk[j].hour) + ":" +
                  (jadwalPupuk[j].minute < 10 ? "0" : "") + String(jadwalPupuk[j].minute) + "\n";
      }
    }
    bot.sendMessage(msg, respon);
  }
  else if (text == "/reset_jadwal") {
    bot.sendMessage(msg, "⚠️ Anda yakin ingin menghapus SEMUA jadwal?\nKirim /confirm_reset untuk konfirmasi");
  }
  else if (text == "/confirm_reset") {
    hapusSemuaJadwal();
    bot.sendMessage(msg, "🗑️ Semua jadwal berhasil dihapus");
  }
  // Handler format perintah /set HH:MM
  else if (text.startsWith("/set ")) {
    String timeStr = text.substring(5);
    timeStr.trim();

    int separator = timeStr.indexOf(':');
    if (separator == -1) {
      bot.sendMessage(msg, "❌ Format tidak valid! Gunakan format HH:MM (contoh: 07:30)");
      return;
    }

    int hour = timeStr.substring(0, separator).toInt();
    int minute = timeStr.substring(separator + 1).toInt();

    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
      bot.sendMessage(msg, "❌ Waktu tidak valid! Jam: 0-23, Menit: 0-59");
      return;
    }

    if (tambahJadwal(hour, minute)) {
      char hourStr[3], minuteStr[3];
      sprintf(hourStr, "%02d", hour);
      sprintf(minuteStr, "%02d", minute);
      String respon = "✅ Jadwal pemupukan berhasil ditambahkan: " +
                      String(hourStr) + ":" + String(minuteStr);
      bot.sendMessage(msg, respon);
    } else {
      String respon = "❌ Gagal menambahkan jadwal.\nPastikan jadwal belum ada dan jumlah jadwal tidak melebihi " +
                      String(MAX_SCHEDULES);
      bot.sendMessage(msg, respon);
    }
  }
  // Handler format perintah /del NOMOR
  else if (text.startsWith("/del ")) {
    String indexStr = text.substring(5);
    indexStr.trim();

    int index = indexStr.toInt() - 1;

    if (hapusJadwal(index)) {
      String respon = "✅ Jadwal ke-" + String(index + 1) + " berhasil dihapus";
      bot.sendMessage(msg, respon);
    } else {
      String respon = "❌ Gagal menghapus jadwal. Periksa nomor jadwal!";
      bot.sendMessage(msg, respon);
    }
  }
  else if (text == "/test") {
    String respon = "🔍 Memulai pengujian sistem...";
    bot.sendMessage(msg, respon);

    // Tes pompa air
    digitalWrite(WATER_PUMP_PIN, HIGH);
    bot.sendMessage(msg, "💧 Tes pompa air: ON");
    delay(2000);
    digitalWrite(WATER_PUMP_PIN, LOW);
    bot.sendMessage(msg, "💧 Tes pompa air: OFF");

    delay(1000);

    // Tes pompa pupuk
    digitalWrite(FERTILIZER_PUMP_PIN, HIGH);
    bot.sendMessage(msg, "🌱 Tes pompa pupuk: ON");
    delay(2000);
    digitalWrite(FERTILIZER_PUMP_PIN, LOW);
    bot.sendMessage(msg, "🌱 Tes pompa pupuk: OFF");

    delay(1000);

    // Tes buzzer
    bot.sendMessage(msg, "🔊 Tes buzzer");
    for (int j = 0; j < 3; j++) {
      digitalWrite(BUZZER_PIN, HIGH);
      delay(200);
      digitalWrite(BUZZER_PIN, LOW);
      delay(200);
    }
  }

  else if (text == "/edit_jadwal") {
    String respon = "Untuk mengedit jadwal, kirim pesan dengan format:\n\n";
    respon += "/edit NOMOR JAM:MM\n\n";
    respon += "Contoh untuk mengedit jadwal pertama menjadi pukul 09:15:\n";
    respon += "/edit 1 09:15\n\n";
    respon += "Daftar jadwal saat ini:\n";

    if (jadwalPupuk.empty()) {
      respon += "- Tidak ada jadwal";
    } else {
      for (size_t j = 0; j < jadwalPupuk.size(); j++) {
        respon += String(j + 1) + ". " + String(jadwalPupuk[j].hour) + ":" +
                  (jadwalPupuk[j].minute < 10 ? "0" : "") + String(jadwalPupuk[j].minute) + "\n";
      }
    }
    bot.sendMessage(msg, respon);
  }
  else if (text.startsWith("/edit ")) {
    // Format: /edit <nomor> <jam>:<menit>
    String args = text.substring(6);
    args.trim();

    // Cari spasi pertama untuk memisahkan nomor dan waktu
    int spaceIndex = args.indexOf(' ');
    if (spaceIndex == -1) {
      bot.sendMessage(msg, "❌ Format tidak valid! Gunakan: /edit NOMOR JAM:MM");
      return;
    }

    String indexStr = args.substring(0, spaceIndex);
    String timeStr = args.substring(spaceIndex + 1);

    int index = indexStr.toInt() - 1;
    if (index < 0 || index >= jadwalPupuk.size()) {
      bot.sendMessage(msg, "❌ Nomor jadwal tidak valid!");
      return;
    }

    int separator = timeStr.indexOf(':');
    if (separator == -1) {
      bot.sendMessage(msg, "❌ Format waktu tidak valid! Gunakan JAM:MM (contoh: 09:15)");
      return;
    }

    int hour = timeStr.substring(0, separator).toInt();
    int minute = timeStr.substring(separator + 1).toInt();

    if (hour < 0 || hour > 23 || minute < 0 || minute > 59) {
      bot.sendMessage(msg, "❌ Waktu tidak valid! Jam: 0-23, Menit: 0-59");
      return;
    }

    if (editJadwal(index, hour, minute)) {
      char newTime[6];
      sprintf(newTime, "%02d:%02d", hour, minute);
      String respon = "✅ Jadwal ke-" + String(index + 1) + " berhasil diubah menjadi " + String(newTime);
      bot.sendMessage(msg, respon);
    } else {
      bot.sendMessage(msg, "❌ Gagal mengubah jadwal. Pastikan jadwal baru tidak bertabrakan.");
    }
  }

}
