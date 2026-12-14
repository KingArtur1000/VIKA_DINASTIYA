#include <Arduino.h>
#include <WiFi.h>
#include <LittleFS.h>
#include <ESPAsyncWebServer.h>
#include <Preferences.h>
#include <freertos/queue.h>
#include "AudioTools.h"
#include "AudioTools/Disk/AudioSourceLittleFS.h"
#include "AudioTools/AudioCodecs/CodecWAV.h"

#define I2S_LRC A0
#define I2S_BCLK A1
#define I2S_DOUT A2
#define BOOT_BTN 9

const char *ssid = "Music-Brelok";
const char *password = "kingartur";

I2SStream i2s;
VolumeStream volumeStream(i2s);
WAVDecoder decoder;
AudioSourceLittleFS source("/", "wav");
AudioPlayer player(source, volumeStream, decoder);

AsyncWebServer server(80);
Preferences prefs;

enum CommandType
{
  CMD_PLAY,
  CMD_STOP,
  CMD_SET_VOLUME
};
struct PlayerCommand
{
  CommandType type;
  char filename[64];
  int volume;
};
QueueHandle_t playerQueue = nullptr;

unsigned long buttonPressTime = 0;
bool apModeStarted = false;
bool buttonHeld = false;

String currentTrack = "";
bool waitingForLoop = false;
unsigned long trackEndTime = 0;
int repeatDelaySec = 5;
String bootTrack = "";
int currentVolume = 70;

void stopAudio()
{
  player.end();
}

void playTrack(const char *filename)
{
  stopAudio();
  currentTrack = String(filename);
  waitingForLoop = false;

  source.setFileFilter(filename);
  player.setPath(filename);
  player.begin(0, true);

  volumeStream.setVolume(currentVolume / 100.0f);

  Serial.print("Playing: ");
  Serial.println(currentTrack);
}

void playBootTrack()
{
  if (bootTrack != "" && LittleFS.exists("/" + bootTrack))
  {
    playTrack(bootTrack.c_str());
  }
  else
  {
    File root = LittleFS.open("/");
    File file = root.openNextFile();
    while (file)
    {
      if (!file.isDirectory())
      {
        String name = String(file.name());
        if (name.endsWith(".wav") || name.endsWith(".WAV"))
        {
          playTrack(name.c_str());
          return;
        }
      }
      file = root.openNextFile();
    }
  }
}

void startAPMode()
{
  WiFi.mode(WIFI_AP);
  WiFi.setTxPower(WIFI_POWER_5dBm);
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

  // --- API: Статус памяти LittleFS ---
  server.on("/api/status", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    size_t total = LittleFS.totalBytes();
    size_t used = LittleFS.usedBytes();
    size_t free = total - used;

    String json = "{";
    json += "\"fs_total\":" + String((unsigned long)total) + ",";
    json += "\"fs_used\":" + String((unsigned long)used) + ",";
    json += "\"fs_free\":" + String((unsigned long)free);
    json += "}";
    request->send(200, "application/json", json); });

  // --- API: Настройки ---
  server.on("/api/settings", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    String json = "{\"repeat\":" + String(repeatDelaySec) +
                  ",\"boot\":\"" + bootTrack + "\"" +
                  ",\"volume\":" + String(currentVolume) + "}";
    request->send(200, "application/json", json); });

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
    if (request->hasParam("volume", true)) {
      int vol = request->getParam("volume", true)->value().toInt();
      vol = constrain(vol, 0, 100);
      PlayerCommand cmd;
      cmd.type = CMD_SET_VOLUME;
      cmd.volume = vol;
      xQueueSend(playerQueue, &cmd, pdMS_TO_TICKS(100));
    }
    request->send(200, "text/plain", "Settings Saved"); });

  // --- API: Громкость ---
  server.on("/api/volume", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    if (request->hasParam("val")) {
      int vol = request->getParam("val")->value().toInt();
      vol = constrain(vol, 0, 100);
      PlayerCommand cmd;
      cmd.type = CMD_SET_VOLUME;
      cmd.volume = vol;
      if (xQueueSend(playerQueue, &cmd, pdMS_TO_TICKS(100)) != pdPASS) {
        Serial.println("Queue full, volume command dropped");
      }
      request->send(200, "text/plain", "Volume command sent");
    } else {
      request->send(400, "text/plain", "No volume value");
    } });

  // --- API: Управление воспроизведением ---
  server.on("/api/play", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    if (request->hasParam("file")) {
      String file = request->getParam("file")->value();
      PlayerCommand cmd;
      cmd.type = CMD_PLAY;
      strncpy(cmd.filename, file.c_str(), sizeof(cmd.filename) - 1);
      cmd.filename[sizeof(cmd.filename) - 1] = '\0';
      
      if (xQueueSend(playerQueue, &cmd, pdMS_TO_TICKS(100)) != pdPASS) {
        Serial.println("Queue full, command dropped");
      }
      request->send(200, "text/plain", "Play command sent");
    } else {
      request->send(400, "text/plain", "No file");
    } });

  server.on("/api/stop", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    PlayerCommand cmd;
    cmd.type = CMD_STOP;
    if (xQueueSend(playerQueue, &cmd, pdMS_TO_TICKS(100)) != pdPASS) {
      Serial.println("Queue full, stop command dropped");
    }
    request->send(200, "text/plain", "Stop command sent"); });

  // --- API: Загрузка/Удаление ---
  server.on("/api/upload", HTTP_POST, [](AsyncWebServerRequest *request)
            { request->send(200, "text/plain", "Upload successful"); }, [](AsyncWebServerRequest *request, String filename, size_t index, uint8_t *data, size_t len, bool final)
            {
    if (!index) request->_tempFile = LittleFS.open("/" + filename, "w");
    if (len) request->_tempFile.write(data, len);
    if (final) request->_tempFile.close(); });

  server.on("/api/delete", HTTP_GET, [](AsyncWebServerRequest *request)
            {
    if (request->hasParam("file")) {
      String filename = request->getParam("file")->value();
      if (LittleFS.remove("/" + filename)) request->send(200, "text/plain", "Deleted");
      else request->send(500, "text/plain", "Delete failed");
    } else request->send(400, "text/plain", "No file specified"); });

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

  prefs.begin("player", false);
  repeatDelaySec = prefs.getInt("repeatDelay", 5);
  bootTrack = prefs.getString("bootTrack", "");
  currentVolume = prefs.getInt("volume", 70);
  currentVolume = constrain(currentVolume, 0, 100);

  auto cfg = i2s.defaultConfig(TX_MODE);
  cfg.pin_bck = I2S_BCLK;
  cfg.pin_ws = I2S_LRC;
  cfg.pin_data = I2S_DOUT;
  i2s.begin(cfg);

  volumeStream.setVolume(currentVolume / 100.0f);

  playerQueue = xQueueCreate(10, sizeof(PlayerCommand));
  if (playerQueue == nullptr)
  {
    Serial.println("Failed to create player queue!");
  }

  playBootTrack();
}

void loop()
{
  // Логика кнопки BOOT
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

  // Обработка команд из очереди
  PlayerCommand cmd;
  if (xQueueReceive(playerQueue, &cmd, 0) == pdPASS)
  {
    switch (cmd.type)
    {
    case CMD_PLAY:
      playTrack(cmd.filename);
      break;
    case CMD_STOP:
      stopAudio();
      currentTrack = "";
      waitingForLoop = false;
      Serial.println("Остановлено по команде");
      break;
    case CMD_SET_VOLUME:
      currentVolume = constrain(cmd.volume, 0, 100);
      volumeStream.setVolume(currentVolume / 100.0f);
      prefs.putInt("volume", currentVolume);
      Serial.printf("Громкость: %d%%\n", currentVolume);
      break;
    }
  }

  // Воспроизведение
  if (player.isActive())
  {
    player.copy();
  }
  else
  {
    if (currentTrack != "" && !waitingForLoop && repeatDelaySec > 0)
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
      PlayerCommand repeatCmd;
      repeatCmd.type = CMD_PLAY;
      strncpy(repeatCmd.filename, currentTrack.c_str(), sizeof(repeatCmd.filename) - 1);
      repeatCmd.filename[sizeof(repeatCmd.filename) - 1] = '\0';
      xQueueSend(playerQueue, &repeatCmd, 0);
    }
  }

  delay(1);
}