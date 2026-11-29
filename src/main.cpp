#include <Arduino.h>
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <M5Unified.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>

#if __has_include("secrets.h")
#include "secrets.h"
#endif

#ifndef WIFI_SSID
#define WIFI_SSID "FALLBACK_SSID"
#endif
#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD "FALLBACK_PASSWORD"
#endif

// 1. Update these 4 constants for your Wi-Fi and GitHub repository

constexpr const char *GITHUB_OWNER = "PhilippeFouquet";
constexpr const char *GITHUB_REPO = "m5stack-core2-ota";

// 2. Bump this before creating each new GitHub release tag (e.g., "1.0.1")
constexpr const char *FW_VERSION = "1.0.3";
constexpr const char *ASSET_NAME = "firmware.bin";

// Touch button coordinates for startup prompt
constexpr int BTN_Y = 170;
constexpr int BTN_H = 50;
constexpr int UPGRADE_X = 15, UPGRADE_W = 135;
constexpr int SKIP_X = 170, SKIP_W = 135;

void drawScreen(const char *title, const char *subtitle, int progress = -1)
{
  auto &lcd = M5.Display;
  lcd.fillScreen(TFT_BLACK);

  lcd.setTextColor(TFT_WHITE, TFT_BLACK);
  lcd.setTextSize(2);
  lcd.setCursor(12, 12);
  lcd.printf("Core2 App v%s", FW_VERSION);

  lcd.setTextColor(TFT_CYAN, TFT_BLACK);
  lcd.setCursor(12, 50);
  lcd.println(title);

  lcd.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  lcd.setTextSize(1);
  lcd.setCursor(12, 82);
  lcd.println(subtitle);

  if (progress >= 0)
  {
    int barX = 12, barY = 115, barW = lcd.width() - 24, barH = 26;
    lcd.drawRect(barX, barY, barW, barH, TFT_WHITE);
    int fillW = ((barW - 4) * progress) / 100;
    lcd.fillRect(barX + 2, barY + 2, fillW, barH - 4, TFT_GREEN);

    lcd.setTextSize(2);
    lcd.setTextColor(TFT_WHITE, TFT_BLACK);
    lcd.setCursor(12, 152);
    lcd.printf("Downloading: %d%%", progress);
  }
}

// Compare semantic versions like "1.0.2" vs "1.0.0" (strips leading 'v')
bool isNewerVersion(String remoteTag, String currentVer)
{
  if (remoteTag.startsWith("v") || remoteTag.startsWith("V"))
  {
    remoteTag.remove(0, 1);
  }
  if (currentVer.startsWith("v") || currentVer.startsWith("V"))
  {
    currentVer.remove(0, 1);
  }

  int rMaj = 0, rMin = 0, rPat = 0;
  int cMaj = 0, cMin = 0, cPat = 0;
  sscanf(remoteTag.c_str(), "%d.%d.%d", &rMaj, &rMin, &rPat);
  sscanf(currentVer.c_str(), "%d.%d.%d", &cMaj, &cMin, &cPat);

  if (rMaj != cMaj)
    return rMaj > cMaj;
  if (rMin != cMin)
    return rMin > cMin;
  return rPat > cPat;
}

bool fetchLatestRelease(String &outTag, String &outAssetUrl)
{
  WiFiClientSecure client;
  client.setInsecure(); // Skips root CA pinning for GitHub/CDN certs
  client.setHandshakeTimeout(15);

  HTTPClient http;
  http.setTimeout(15000);
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);

  String apiUrl = "https";
  apiUrl += "://";
  apiUrl += "api.";
  apiUrl += "github.com";
  apiUrl += "/repos/";
  apiUrl += GITHUB_OWNER;
  apiUrl += "/";
  apiUrl += GITHUB_REPO;
  apiUrl += "/releases/latest";
  Serial.println("Fetching: " + apiUrl);

  if (!http.begin(client, apiUrl))
  {
    Serial.println("http.begin() failed");
    return false;
  }

  // GitHub API strictly requires a User-Agent header
  http.addHeader("User-Agent", "M5Stack-Core2-OTA");
  http.addHeader("Accept", "application/vnd.github+json");

  int httpCode = http.GET();
  if (httpCode != HTTP_CODE_OK)
  {
    char sslErr[200] = {0};
    client.lastError(sslErr, sizeof(sslErr));
    Serial.printf("GitHub API error: %d | SSL error: %s\n", httpCode, sslErr);
    http.end();
    return false;
  }

  String payload = http.getString();
  http.end();

  // Filter JSON fields so we don't allocate the entire release notes payload
  JsonDocument filter;
  filter["tag_name"] = true;
  filter["assets"][0]["name"] = true;
  filter["assets"][0]["browser_download_url"] = true;
  filter["assets"][0]["download_count"] = true;

  JsonDocument doc;
  DeserializationError err = deserializeJson(doc, payload, DeserializationOption::Filter(filter));

  if (err)
  {
    Serial.printf("JSON parse error: %s | Payload len: %u\n", err.c_str(), payload.length());
    return false;
  }

  int downloadCount = -1;
  outTag = doc["tag_name"] | "";
  for (JsonObject asset : doc["assets"].as<JsonArray>())
  {
    const char *name = asset["name"] | "";
    if (String(name) == ASSET_NAME)
    {
      outAssetUrl = asset["browser_download_url"] | "";
      downloadCount = asset["download_count"] | 0;
      break;
    }
  }

  Serial.printf("Parsed tag: %s | URL: %s| Download Count: %d\n ", outTag.c_str(), outAssetUrl.c_str(), downloadCount);

  return (!outTag.isEmpty() && !outAssetUrl.isEmpty());
}

void performGitHubOTA(const String &downloadUrl)
{
  M5.Power.setVibration(128);
  delay(80);
  M5.Power.setVibration(0);

  drawScreen("Starting Upgrade...", "Connecting to GitHub CDN", 0);

  WiFiClientSecure client;
  client.setInsecure();

  // Required: GitHub releases redirect to objects.githubusercontent.com
  httpUpdate.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  httpUpdate.onProgress([](int cur, int total)
                        {
    int pct = (total > 0) ? (cur * 100) / total : 0;
    drawScreen("Upgrading Firmware", "Do not power off Core2", pct); });

  t_httpUpdate_return ret = httpUpdate.update(client, downloadUrl);
  if (ret == HTTP_UPDATE_FAILED)
  {
    drawScreen("Upgrade Failed!", httpUpdate.getLastErrorString().c_str());
    delay(3000);
  }
}

void promptUserForUpdate(const String &newVersion, const String &downloadUrl)
{
  auto &lcd = M5.Display;
  String msg = "Current: v" + String(FW_VERSION) + "  ->  New: " + newVersion;
  drawScreen("Update Available!", msg.c_str());

  // Draw Upgrade Button (Left)
  lcd.fillRoundRect(UPGRADE_X, BTN_Y, UPGRADE_W, BTN_H, 8, TFT_DARKGREEN);
  lcd.drawRoundRect(UPGRADE_X, BTN_Y, UPGRADE_W, BTN_H, 8, TFT_WHITE);
  lcd.setTextColor(TFT_WHITE, TFT_DARKGREEN);
  lcd.setTextSize(2);
  lcd.setTextDatum(MC_DATUM);
  lcd.drawString("Upgrade", UPGRADE_X + UPGRADE_W / 2, BTN_Y + BTN_H / 2);

  // Draw Skip Button (Right)
  lcd.fillRoundRect(SKIP_X, BTN_Y, SKIP_W, BTN_H, 8, TFT_DARKGREY);
  lcd.drawRoundRect(SKIP_X, BTN_Y, SKIP_W, BTN_H, 8, TFT_WHITE);
  lcd.setTextColor(TFT_WHITE, TFT_DARKGREY);
  lcd.drawString("Skip", SKIP_X + SKIP_W / 2, BTN_Y + BTN_H / 2);
  lcd.setTextDatum(TL_DATUM);

  // Wait for user touch or capacitive circle press (BtnA = Upgrade, BtnC = Skip)
  while (true)
  {
    M5.update();
    auto t = M5.Touch.getDetail();

    bool upgradeTapped = t.wasPressed() &&
                         t.x >= UPGRADE_X && t.x <= (UPGRADE_X + UPGRADE_W) &&
                         t.y >= BTN_Y && t.y <= (BTN_Y + BTN_H);

    bool skipTapped = t.wasPressed() &&
                      t.x >= SKIP_X && t.x <= (SKIP_X + SKIP_W) &&
                      t.y >= BTN_Y && t.y <= (BTN_Y + BTN_H);

    if (M5.BtnA.wasPressed() || upgradeTapped)
    {
      performGitHubOTA(downloadUrl);
      break;
    }

    if (M5.BtnC.wasPressed() || skipTapped)
    {
      drawScreen("Update Skipped", "Booting current firmware...");
      delay(1000);
      break;
    }

    delay(20);
  }
}

void checkGitHubUpdateAtStartup()
{
  drawScreen("Checking GitHub...", "Looking for new firmware release");

  String latestTag, assetUrl;
  if (fetchLatestRelease(latestTag, assetUrl))
  {
    if (isNewerVersion(latestTag, FW_VERSION))
    {
      promptUserForUpdate(latestTag, assetUrl);
    }
    else
    {
      drawScreen("Up to Date", ("Latest release: " + latestTag).c_str());
      delay(1200);
    }
  }
  else
  {
    drawScreen("Update Check Failed", "Continuing to main app...");
    delay(1200);
  }
}

void setup()
{
  auto cfg = M5.config();
  M5.begin(cfg);
  Serial.begin(115200);

  drawScreen("Connecting Wi-Fi...", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 15000)
  {
    delay(250);
  }

  if (WiFi.status() == WL_CONNECTED)
  {
    checkGitHubUpdateAtStartup();
  }
  else
  {
    drawScreen("Offline Mode", "Wi-Fi connection timed out");
    delay(1500);
  }

  // Normal application startup
  drawScreen("Main App Running", "Reset Core2 to re-check updates");
}

void loop()
{
  M5.update();
  // Your normal Core2 application loop goes here
}
