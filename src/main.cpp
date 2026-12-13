#include <Arduino.h>
#include <WiFi.h>
#include <LittleFS.h>
#include <ESPAsyncWebServer.h>
#include <Preferences.h> // 👇 Библиотека для работы с NVS
#include "AudioTools.h"
#include "AudioTools/Disk/AudioSourceLittleFS.h"
#include "AudioTools/AudioCodecs/CodecWAV.h"

// --- Пины I2S ---
#define I2S_LRC A0
#define I2S_BCLK A1
#define I2S_DOUT A2
#define BOOT_BTN 9

const char *ssid = "Music-Brelok";
const char *password = "kingartur";

// --- Объекты AudioTools ---
I2SStream i2s;
WAVDecoder decoder;
AudioPlayer *player = nullptr;
AudioSourceLittleFS *source = nullptr;

AsyncWebServer server(80);
Preferences prefs; // 👇 Объект для NVS

unsigned long buttonPressTime = 0;
bool apModeStarted = false;
bool buttonHeld = false;

// 👇 Переменные настроек
String currentTrack = "";
bool waitingForLoop = false;
unsigned long trackEndTime = 0;
int repeatDelaySec = 5; // По умолчанию 5 секунд
String bootTrack = "";  // Трек при включении

// Функция для безопасной остановки аудио и очистки памяти
void stopAudio()
{
  if (player != nullptr)
  {
    player->end();
    delete player;
    player = nullptr;
  }
  if (source != nullptr)
  {
    delete source;
    source = nullptr;
  }
}

// Универсальная функция запуска трека
void playTrack(String filename)
{
  stopAudio();
  currentTrack = filename;
  waitingForLoop = false;

  source = new AudioSourceLittleFS("/", "wav");
  source->setFileFilter(currentTrack.c_str());

  player = new AudioPlayer(*source, i2s, decoder);
  player->begin();

  Serial.print("Playing: ");
  Serial.println(currentTrack);
}

// Функция воспроизведения при включении (из настроек или первый попавшийся)
void playBootTrack()
{
  if (bootTrack != "" && LittleFS.exists("/" + bootTrack))
  {
    Serial.println("Playing boot track: " + bootTrack);
    playTrack(bootTrack);
  }
  else
  {
    Serial.println("Boot track not set. Playing first available...");
    File root = LittleFS.open("/");
    File file = root.openNextFile();
    while (file)
    {
      if (!file.isDirectory())
      {
        String filename = String(file.name());
        if (filename.endsWith(".wav") || filename.endsWith(".WAV"))
        {
          playTrack(filename);
          return;
        }
      }
      file = root.openNextFile();
    }
    Serial.println("No audio files found.");
  }
}

void startAPMode()
{
  Serial.println("\n[BOOT] Долгое нажатие! Запуск AP...");
  WiFi.mode(WIFI_AP);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  WiFi.softAP(ssid, password);

  Serial.print("IP: ");
  Serial.println(WiFi.softAPIP());

  // --- API: Список файлов ---
  server.on("/api/list", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    String json = "[";
    File root = LittleFS.open("/");
    File file = root.openNextFile();
    bool first = true;
    while(file){
      if(!file.isDirectory()){
        if(!first) json += ",";
        json += "\"" + String(file.name()) + "\"";
        first = false;
      }
      file = root.openNextFile();
    }
    json += "]";
    request->send(200, "application/json", json); });

  // --- API: Получение настроек ---
  server.on("/api/settings", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    String json = "{\"repeat\":" + String(repeatDelaySec) + ",\"boot\":\"" + bootTrack + "\"}";
    request->send(200, "application/json", json); });

  // --- API: Сохранение настроек ---
  server.on("/api/settings", HTTP_POST, [](AsyncWebServerRequest *request)
            {
    if (request->hasParam("repeat", true)) {
      repeatDelaySec = request->getParam("repeat", true)->value().toInt();
      prefs.putInt("repeatDelay", repeatDelaySec);
    }
    if (request->hasParam("boot", true)) {
      bootTrack = request->getParam("boot", true)->value();
      prefs.putString("bootTrack", bootTrack);
    }
    request->send(200, "text/plain", "Settings Saved"); });

  // --- API: Воспроизведение ---
  server.on("/api/play", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    if (request->hasParam("file")) {
      playTrack(request->getParam("file")->value());
      request->send(200, "text/plain", "Playing");
    } else {
      request->send(400, "text/plain", "No file");
    } });

  // --- API: Остановка ---
  server.on("/api/stop", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    stopAudio();
    currentTrack = "";
    waitingForLoop = false;
    request->send(200, "text/plain", "Stopped"); });

  // --- API: Загрузка файлов ---
  server.on("/api/upload", HTTP_POST, [](AsyncWebServerRequest *request)
            { request->send(200, "text/plain", "Upload successful"); }, [](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final)
            {
    if (!index) {
      request->_tempFile = LittleFS.open("/" + filename, "w");
    }
    if (len) {
      request->_tempFile.write(data, len);
    }
    if (final) {
      request->_tempFile.close();
    } });

  // --- API: Удаление ---
  server.on("/api/delete", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    if (request->hasParam("file")) {
      String filename = request->getParam("file")->value();
      if (LittleFS.remove("/" + filename)) {
        request->send(200, "text/plain", "Deleted");
      } else {
        request->send(500, "text/plain", "Delete failed");
      }
    } else {
      request->send(400, "text/plain", "No file specified");
    } });

  // --- Главная страница ---
  server.on("/", HTTP_GET, [](AsyncWebServerRequest *request)
            { request->send(LittleFS, "/index.html", "text/html"); });

  server.begin();
  apModeStarted = true;
}

void setup()
{
  Serial.begin(115200);
  delay(1000);
  Serial.println("\nСтарт системы...");

  pinMode(BOOT_BTN, INPUT_PULLUP);

  if (!LittleFS.begin(false))
  {
    LittleFS.format();
    LittleFS.begin(true);
  }

  // 👇 Загружаем настройки из NVS
  prefs.begin("player", false);
  repeatDelaySec = prefs.getInt("repeatDelay", 5); // по умолчанию 5 сек
  bootTrack = prefs.getString("bootTrack", "");

  auto cfg = i2s.defaultConfig(TX_MODE);
  cfg.pin_bck = I2S_BCLK;
  cfg.pin_ws = I2S_LRC;
  cfg.pin_data = I2S_DOUT;
  i2s.begin(cfg);

  // Запускаем трек при включении
  playBootTrack();
}

void loop()
{
  if (!apModeStarted)
  {
    if (digitalRead(BOOT_BTN) == LOW)
    {
      if (!buttonHeld)
      {
        buttonPressTime = millis();
        buttonHeld = true;
      }
      else if (millis() - buttonPressTime > 3000)
      {
        startAPMode();
      }
    }
    else
    {
      buttonHeld = false;
    }
  }

  if (player != nullptr)
  {
    player->copy();

    // 👇 Логика повтора (только если задержка > 0)
    if (!player->isActive() && currentTrack != "" && !waitingForLoop && repeatDelaySec > 0)
    {
      Serial.printf("Трек закончился. Ждем %d сек...\n", repeatDelaySec);
      waitingForLoop = true;
      trackEndTime = millis();
    }
  }

  if (waitingForLoop)
  {
    if (millis() - trackEndTime >= (repeatDelaySec * 1000))
    {
      playTrack(currentTrack);
    }
  }
}