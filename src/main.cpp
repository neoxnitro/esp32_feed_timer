#include <Arduino.h>
#include <WiFi.h>
#include "time.h"
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Ticker.h>
#include "esp_sleep.h"
#include "esp_sntp.h"

#define ENABLE_MQTT 0

#if ENABLE_MQTT
#include <PubSubClient.h>
#endif

// wifi credentials file (optional)
#if __has_include("wifi_credits.h")
#include "wifi_credits.h"
#else
const char *ssid = "ssid_of_your_wifi";
const char *password = "your_wifi_password";
const char *backup_ssid = "ssid_of_your_backup_wifi";
const char *backup_password = "your_backup_wifi_password";
#endif

#define LED_PIN GPIO_NUM_4
#define FEED_BUTTON_PIN 3 // GPIO RTC capable

#if ENABLE_MQTT
// Configuration MQTT (ThingsBoard)
const char *mqtt_server = "192.168.1.52";
const int mqtt_port = 1883;
const char *mqtt_client_id = "ESP32C3_Client";
const char *mqtt_topic = "v1/feedfish/esp32/";
WiFiClient espClient;
PubSubClient client(espClient);
#endif

// battery level
const int BATTERY_ADC_PIN = 0;     // GPIO0 (ADC1_CH0)
const float R1 = 85000.0;          // pont diviseur 85k / 100k sur la sortie du TP4056
const float R2 = 100000.0;
const int ADC_SAMPLES = 16;        // moyenne pour reduire le bruit
const float LOW_BATTERY_V = 3.5;

// Bouton : LOW au repos, HIGH quand on appuie
const int BUTTON_PRESSED = HIGH;

// Alarme et clignotements
const int FEED_HOUR = 7;                    // une seule alarme par jour
const int EARLY_FEED_WINDOW_S = 3 * 3600;   // nourri dans les 3h avant : alarme du jour sautee
const uint32_t FLASH_ON_MS = 100;           // duree d'un eclat en veille
const uint32_t ALARM_PERIOD_MS = 2000;      // 0.5 Hz
const uint32_t LOW_BATT_HALF_PERIOD_MS = 125;  // 4 Hz
const uint32_t LOW_BATT_CHECK_MS = 30000;      // remesure de la batterie
const uint32_t SYNC_HALF_PERIOD_MS = 500;   // 1 Hz
const uint32_t SYNC_MIN_BLINK_MS = 5000;    // duree minimale du clignotement 1 Hz

RTC_DATA_ATTR int bootCount = 0;
RTC_DATA_ATTR bool wifiFailed = false;
RTC_DATA_ATTR bool mqttFailed = false;
RTC_DATA_ATTR time_t nextAlarm = 0;
RTC_DATA_ATTR float lastBatteryLevel = 0.0;
RTC_DATA_ATTR esp_sleep_wakeup_cause_t lastWakeupReason = ESP_SLEEP_WAKEUP_UNDEFINED;

IPAddress local_IP(192, 168, 1, 111);
IPAddress gateway(192, 168, 1, 1);
IPAddress subnet(255, 255, 255, 0);

struct tm timeinfo;
Ticker blinkTicker;

void setupADC()
{
  // Configure ADC for battery level measurement
  analogReadResolution(12);       // résolution 12 bits
  analogSetAttenuation(ADC_11db); // pour mesurer jusqu’à ~3.3V
}

float readBatteryLevel()
{
  // analogReadMilliVolts() applique la calibration d'usine de l'ADC
  uint32_t sum = 0;
  for (int i = 0; i < ADC_SAMPLES; i++)
    sum += analogReadMilliVolts(BATTERY_ADC_PIN);
  float voltage = sum / (ADC_SAMPLES * 1000.0);
  float batteryLevel = voltage * (R1 + R2) / R2; // diviseur de tension
  Serial.printf("Battery Level: %.2f V (ADC %.3f V)\n", batteryLevel, voltage);
  return batteryLevel;
}

#if ENABLE_MQTT
void connectMQTT()
{
  if (wifiFailed)
  {
    Serial.println("WiFi connection failed, cannot connect to MQTT");
    mqttFailed = true;
  }
  client.setServer(mqtt_server, mqtt_port);
  client.setKeepAlive(60);
  if (!client.connect(mqtt_client_id))
  {
    Serial.printf("Failed to connect to MQTT server %s:%d, state: %d\n", mqtt_server, mqtt_port, client.state());
    mqttFailed = true;
  }
  mqttFailed = false;
  Serial.printf("✅ MQTT connection status: %s\n", client.connected() ? "Connected" : "Failed");
  return;
}

void disconnectMQTT()
{
  if (client.connected())
  {
    client.disconnect();
    delay(100);
    Serial.println("Disconnected from MQTT server");
  }
  else
  {
    Serial.println("MQTT client was not connected");
  }
}

void sendMQTTInfo()
{
  if (mqttFailed)
  {
    Serial.println("MQTT connection failed, cannot send info");
    return;
  }

  char payload[256];
  snprintf(payload, sizeof(payload),
           "{\"time\":\"%04d-%02d-%02d %02d:%02d:%02d\",\"wakeup_reason\":%d,\"battery\":%.2f}",
           timeinfo.tm_year + 1900, timeinfo.tm_mon + 1, timeinfo.tm_mday,
           timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec,
           lastWakeupReason,
           lastBatteryLevel);

  Serial.printf("Sending MQTT info: %s\n", payload);

  if (client.publish(mqtt_topic, payload))
  {
    for (uint8_t i = 0; i < 10; ++i)
    {
      client.loop();
      delay(5);
    }

    Serial.println("✅ MQTT info sent successfully");
  }
  else
  {
    Serial.println("Failed to send MQTT info");
    mqttFailed = true;
  }
}

#endif // ENABLE_MQTT

bool timeIsValid()
{
  return time(nullptr) > 1700000000;
}

void printTime(const char *label, time_t t)
{
  struct tm tmv;
  localtime_r(&t, &tmv);
  Serial.printf("%s: %04d-%02d-%02d %02d:%02d:%02d\n", label, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
}

void syncTime()
{
  Serial.println("Synchronizing time...");
  sntp_set_sync_status(SNTP_SYNC_STATUS_RESET);
  configTzTime("WET0WEST,M3.5.0/1,M10.5.0/2", "pool.ntp.org");
  unsigned long start = millis();
  // sntp_get_sync_status() ne renvoie COMPLETED qu'une fois : on memorise la reponse.
  // 40 s laissent le temps a SNTP de reessayer (toutes les 15 s) si un paquet est perdu.
  bool synced = false;
  while (!synced && millis() - start < 40000)
  {
    synced = sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
    delay(100);
  }

  if (!synced)
  {
    Serial.println("Failed to synchronize time (keeping the internal clock)");
    return;
  }
  Serial.println("✅ Time synchronized");
}

bool tryWiFi(const char *name, const char *pass, bool staticIP)
{
  Serial.printf("Connecting to WiFi \"%s\"", name);
  WiFi.disconnect();
  delay(100);
  if (staticIP)
  {
    WiFi.config(local_IP, gateway, subnet, IPAddress(8, 8, 8, 8), IPAddress(8, 8, 4, 4));
  }
  else
  {
    // retour en DHCP : le sous-reseau du WiFi de secours n'est pas connu
    WiFi.config(IPAddress((uint32_t)0), IPAddress((uint32_t)0), IPAddress((uint32_t)0));
  }
  WiFi.begin(name, pass);
  unsigned long startAttemptTime = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - startAttemptTime < 20000)
  {
    Serial.print(".");
    delay(500);
  }
  Serial.printf(" status: %d\n", WiFi.status());
  return WiFi.status() == WL_CONNECTED;
}

void connectToWiFi()
{
  WiFi.mode(WIFI_STA);
  wifiFailed = !(tryWiFi(ssid, password, true) || tryWiFi(backup_ssid, backup_password, false));

  if (wifiFailed)
  {
    Serial.println("\n❌ Failed to connect to WiFi");
    return;
  }
  Serial.printf("\n✅ Connected to WiFi \"%s\", IP %s\n", WiFi.SSID().c_str(), WiFi.localIP().toString().c_str());
}
void disconnectFromWiFi()
{
  WiFi.disconnect();
  Serial.println("Disconnected from WiFi");
}

void setLED(int level)
{
  gpio_hold_dis(LED_PIN);
  gpio_set_level(LED_PIN, level);
  gpio_hold_en(LED_PIN); // garde l'etat pendant la veille
}

bool buttonPressed()
{
  return gpio_get_level((gpio_num_t)FEED_BUTTON_PIN) == BUTTON_PRESSED;
}

void setupPins()
{
  gpio_config_t in = {};
  in.pin_bit_mask = 1ULL << FEED_BUTTON_PIN;
  in.mode = GPIO_MODE_INPUT;
  gpio_config(&in);

  gpio_config_t out = {};
  out.pin_bit_mask = 1ULL << LED_PIN;
  out.mode = GPIO_MODE_INPUT_OUTPUT; // relu par le clignotement 1 Hz
  gpio_config(&out);

  // ne pas changer la configuration des broches pendant la veille legere
  gpio_sleep_sel_dis(LED_PIN);
  gpio_sleep_sel_dis((gpio_num_t)FEED_BUTTON_PIN);
  setLED(LOW);
}

// WiFi + NTP (+ MQTT si active), avec la LED a 1 Hz si demande
void updateTime(bool blink)
{
  unsigned long start = millis();
  if (blink)
  {
    setLED(HIGH);
    blinkTicker.attach_ms(SYNC_HALF_PERIOD_MS, []()
                          { setLED(!gpio_get_level(LED_PIN)); });
  }

  connectToWiFi();
  if (!wifiFailed)
  {
    syncTime();
#if ENABLE_MQTT
    getLocalTime(&timeinfo);
    connectMQTT();
    sendMQTTInfo();
    disconnectMQTT();
#endif
  }
  disconnectFromWiFi();
  WiFi.mode(WIFI_OFF);

  if (blink)
  {
    while (millis() - start < SYNC_MIN_BLINK_MS)
      delay(50);
    blinkTicker.detach();
    setLED(LOW);
  }
}

// Prochaine occurrence de FEED_HOUR (gere le changement d'heure)
time_t nextFeedTime(time_t after)
{
  struct tm t;
  localtime_r(&after, &t);
  t.tm_hour = FEED_HOUR;
  t.tm_min = 0;
  t.tm_sec = 0;
  t.tm_isdst = -1;
  time_t target = mktime(&t);
  if (target <= after)
  {
    t.tm_mday += 1;
    t.tm_hour = FEED_HOUR;
    t.tm_isdst = -1;
    target = mktime(&t);
  }
  return target;
}

// Veille legere ; retourne true si le bouton est appuye
bool lightSleepFor(uint32_t ms)
{
  if (buttonPressed())
    return true;
  Serial.flush();
  gpio_wakeup_enable((gpio_num_t)FEED_BUTTON_PIN, GPIO_INTR_HIGH_LEVEL);
  esp_sleep_enable_gpio_wakeup();
  esp_sleep_enable_timer_wakeup((uint64_t)ms * 1000ULL);
  esp_light_sleep_start();
  return buttonPressed();
}

// Un eclat puis veille jusqu'a la fin de la periode
bool flashOnce(uint32_t periodMs)
{
  setLED(HIGH);
  bool pressed = lightSleepFor(FLASH_ON_MS);
  setLED(LOW);
  return pressed || lightSleepFor(periodMs - FLASH_ON_MS);
}

void lowBatteryLoop();

// Tant que le bouton est a HIGH : la LED clignote a 1 Hz, sans limite de duree
void blinkWhilePressed()
{
  if (!buttonPressed())
    return;
  Serial.println("Button is HIGH: blinking until it goes LOW");
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  gpio_wakeup_disable((gpio_num_t)FEED_BUTTON_PIN);
  int level = LOW;
  uint32_t toggles = 0;
  while (buttonPressed())
  {
    level = !level;
    setLED(level);
    Serial.flush();
    esp_sleep_enable_timer_wakeup((uint64_t)SYNC_HALF_PERIOD_MS * 1000ULL);
    esp_light_sleep_start();
    if (++toggles % 60 == 0) // batterie remesuree toutes les 30 s
    {
      lastBatteryLevel = readBatteryLevel();
      if (lastBatteryLevel < LOW_BATTERY_V)
        lowBatteryLoop();
    }
    if (!buttonPressed())
      delay(50); // anti-rebond au relachement
  }
  setLED(LOW);
}

void deepSleep(uint64_t seconds)
{
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  gpio_wakeup_disable((gpio_num_t)FEED_BUTTON_PIN);
  setLED(LOW);

  // on ne s'endort que bouton a LOW, donc le reveil par le bouton est toujours actif
  blinkWhilePressed();
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  esp_deep_sleep_enable_gpio_wakeup(1ULL << FEED_BUTTON_PIN, ESP_GPIO_WAKEUP_GPIO_HIGH);
  esp_sleep_enable_timer_wakeup(seconds * 1000000ULL);
  Serial.printf("Going to sleep for %.2f hours\n", seconds / 3600.0);
  Serial.flush();
  esp_deep_sleep_start();
}

void sleepUntilAlarm()
{
  if (!timeIsValid() || nextAlarm == 0)
  {
    Serial.println("Time unknown, retrying in 10 minutes");
    nextAlarm = 0;
    deepSleep(600);
  }
  printTime("Next alarm", nextAlarm);
  long remaining = (long)(nextAlarm - time(nullptr));
  if (remaining < 1)
    remaining = 1;
  // l'horloge de veille derive : on se reveille un peu avant pour resynchroniser
  if (remaining > 600)
    remaining = remaining * 95 / 100;
  deepSleep(remaining);
}

// Appui sur le bouton : "le poisson est nourri"
void handleButton()
{
  Serial.println("Button pressed: feeding acknowledged");
  updateTime(true);
  if (timeIsValid())
  {
    time_t now = time(nullptr);
    nextAlarm = nextFeedTime(now);
    if (nextAlarm - now <= EARLY_FEED_WINDOW_S)
      nextAlarm = nextFeedTime(nextAlarm);
  }
}

// Batterie faible : 4 Hz en continu, en veille legere entre les bascules.
// Le bouton est ignore. Retourne quand la batterie est rechargee.
void lowBatteryLoop()
{
  Serial.println("Battery level is low");
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
  gpio_wakeup_disable((gpio_num_t)FEED_BUTTON_PIN);
  int level = LOW;
  while (lastBatteryLevel < LOW_BATTERY_V)
  {
    for (uint32_t t = 0; t < LOW_BATT_CHECK_MS; t += LOW_BATT_HALF_PERIOD_MS)
    {
      level = !level;
      setLED(level);
      Serial.flush();
      esp_sleep_enable_timer_wakeup((uint64_t)LOW_BATT_HALF_PERIOD_MS * 1000ULL);
      esp_light_sleep_start();
    }
    lastBatteryLevel = readBatteryLevel();
  }
  setLED(LOW);
}

void alarmLoop()
{
  Serial.println("Feeding time! Press the button to stop");
  while (!flashOnce(ALARM_PERIOD_MS))
  {
    lastBatteryLevel = readBatteryLevel();
    if (lastBatteryLevel < LOW_BATTERY_V)
      lowBatteryLoop();
  }
}

void setup()
{
  setupPins();
  lastWakeupReason = esp_sleep_get_wakeup_cause();
  setenv("TZ", "WET0WEST,M3.5.0/1,M10.5.0/2", 1);
  tzset();

  Serial.begin(115200);
  delay(lastWakeupReason == ESP_SLEEP_WAKEUP_UNDEFINED ? 2000 : 200);
  Serial.printf("Boot %d, wakeup reason %d\n", ++bootCount, lastWakeupReason);
  setupADC();
  lastBatteryLevel = readBatteryLevel();
  if (lastBatteryLevel < LOW_BATTERY_V)
    lowBatteryLoop();

  if (lastWakeupReason == ESP_SLEEP_WAKEUP_GPIO)
  {
    handleButton();
  }
  else if (lastWakeupReason == ESP_SLEEP_WAKEUP_TIMER && nextAlarm != 0)
  {
    updateTime(false);
    if (time(nullptr) >= nextAlarm - 60)
    {
      alarmLoop();
      handleButton();
    }
  }
  else
  {
    // mise sous tension ou reset
    updateTime(true);
    nextAlarm = timeIsValid() ? nextFeedTime(time(nullptr)) : 0;
  }

  if (timeIsValid())
    printTime("Now", time(nullptr));
  // rappel en fin de demarrage : la premiere mesure part avant que le port USB soit ouvert
  Serial.printf("Battery: %.2f V\n", lastBatteryLevel);
  sleepUntilAlarm();
}

void loop() {}
