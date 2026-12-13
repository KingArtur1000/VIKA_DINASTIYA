#include <Arduino.h>
#include <WiFi.h>
#include <LittleFS.h>
#include <ESPAsyncWebServer.h>
#include "AudioTools.h"
#include "AudioTools/Disk/AudioSourceLittleFS.h"
#include "AudioTools/AudioCodecs/CodecWAV.h"

// --- Пины согласно вашей схеме ---
#define I2S_LRC A0
#define I2S_BCLK A1
#define I2S_DOUT A2
#define BOOT_BTN 9 // Встроенная кнопка BOOT

const char *ssid = "Music-Brelok";
const char *password = "kingartur";

// --- Объекты AudioTools ---
I2SStream i2s;
WAVDecoder decoder;
AudioPlayer *player = nullptr;
AudioSourceLittleFS *source = nullptr;

AsyncWebServer server(80);

unsigned long buttonPressTime = 0;
bool apModeStarted = false;
bool buttonHeld = false;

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

void startAPMode()
{
  Serial.println("\n[BOOT] Долгое нажатие! Запуск AP...");
  WiFi.mode(WIFI_AP);
  WiFi.softAP(ssid, password);
  Serial.print("IP: ");
  Serial.println(WiFi.softAPIP());

  // --- API для списка файлов ---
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

  // --- API для воспроизведения ---
  server.on("/api/play", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    if (request->hasParam("file")) {
      String filename = request->getParam("file")->value();
      
      stopAudio(); // Останавливаем текущий трек

      source = new AudioSourceLittleFS("/", "wav");
      source->setFileFilter(filename.c_str());
      
      player = new AudioPlayer(*source, i2s, decoder);
      player->begin();
      
      request->send(200, "text/plain", "Playing: " + filename);
    } else {
      request->send(400, "text/plain", "No file");
    } });

  // --- API для остановки ---
  server.on("/api/stop", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    stopAudio();
    request->send(200, "text/plain", "Stopped"); });

  // --- API для загрузки файлов ---
  server.on("/api/upload", HTTP_POST, [](AsyncWebServerRequest *request)
            { request->send(200, "text/plain", "Upload successful"); }, [](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final)
            {
    if (!index) {
      Serial.printf("Upload Start: %s\n", filename.c_str());
      request->_tempFile = LittleFS.open("/" + filename, "w");
    }
    if (len) {
      request->_tempFile.write(data, len);
    }
    if (final) {
      request->_tempFile.close();
      Serial.printf("Upload End: %s, Size: %u\n", filename.c_str(), index + len);
    } });

  // --- API для удаления файлов ---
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
  pinMode(BOOT_BTN, INPUT_PULLUP);

  if (!LittleFS.begin(true))
  {
    Serial.println("LittleFS Mount Failed");
    return;
  }

  // --- Настройка I2S через AudioTools ---
  auto cfg = i2s.defaultConfig(TX_MODE);
  cfg.pin_bck = I2S_BCLK;
  cfg.pin_ws = I2S_LRC;
  cfg.pin_data = I2S_DOUT;
  i2s.begin(cfg);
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

  // Перекачка аудиоданных в I2S
  if (player != nullptr)
  {
    player->copy();
  }
}