#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <U8g2lib.h>
#include <WiFiUdp.h>
#include <NTPClient.h>
#include <time.h>

// === WiFi Credentials ===
const char* ssid = "YOUR-SSID";
const char* password = "WOUR WIFI PASSWORD";

// === Weather API Key & Location ===
String openWeatherApiKey = "YOUR-API (openwheather.com)"
float latitude = 51.5963; //YOUR LOCATION
float longitude = -2.4009; //YOUR LOCATION

// === RSS Feeds ===
const char* newsUrls[] = {
  "https://www.nu.nl/rss/Algemeen",
  "https://feeds.bbci.co.uk/news/rss.xml",
  "https://feeds.skynews.com/feeds/rss/home.xml",
  "https://www.reutersagency.com/feed/?best-types=reuters-news-first&post_type=best"
};
const int numFeeds = 4;
int currentFeed = 0;
String lastFeedRefreshTime = "";

// === Display & Time Clients ===
U8G2_SH1106_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0);
WiFiUDP ntpUDP;
NTPClient timeClient(ntpUDP, "europe.pool.ntp.org", 0, 60000); // offset handled via TZ

// === Scroll Buffers ===
String headlines[40];
int numHeadlines = 0;
String weatherInfo = "";
String timeWeatherLine = "";
float infoOffset = 128;
const float infoSpeed = 2;
int verticalOffset = 64;
const float newsScrollSpeed = 1.9; // faster upward scroll

void setup() {
  Serial.begin(115200);
  WiFi.begin(ssid, password);
  while (WiFi.status() != WL_CONNECTED) {
    delay(800);
    Serial.println("Connecting to WiFi...");
  }

  // Set timezone for Europe/London with DST (GMT in winter, BST in summer)
  setenv("TZ", "GMT0BST,M3.5.0/1,M10.5.0/2", 1);
  tzset();

  u8g2.begin();
  u8g2.setFont(u8g2_font_courR12_tf);
  timeClient.begin();
  // wait for initial time sync
  while(!timeClient.update()) {
    timeClient.forceUpdate();
    delay(200);
  }

  // Force system time from NTP so localtime() works
  unsigned long epoch = timeClient.getEpochTime();
  struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
  settimeofday(&tv, nullptr);

  fetchHeadlines();
  fetchWeather();
}

void loop() {
  timeClient.update();
  // keep system time roughly in sync: update if drifted
  unsigned long epoch = timeClient.getEpochTime();
  struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
  settimeofday(&tv, nullptr);

  String day2 = getDay2Letter();
  String timeStr = getFormattedLocalTime();
  timeWeatherLine = day2 + " " + timeStr + " | " + weatherInfo;

  u8g2.clearBuffer();

  // === Vertical News Scroll with Wrapping and long-word breaking ===
  int y = verticalOffset;
  int displayWidth = u8g2.getDisplayWidth();
  for (int i = 0; i < numHeadlines; i++) {
    String h = headlines[i];
    char buffer[256];
    h.toCharArray(buffer, sizeof(buffer));
    char* word = strtok(buffer, " ");
    String line = "";
    int lineWidth = 0;

    while (word != NULL) {
      String wstr = String(word);
      int wordWidth = u8g2.getUTF8Width(wstr.c_str());

      if (wordWidth < displayWidth) {
        // normal handling: word fits on a single line (maybe with existing line)
        if (lineWidth + wordWidth < displayWidth) {
          line += wstr + " ";
          lineWidth += wordWidth + u8g2.getUTF8Width(" ");
        } else {
          // flush existing line
          u8g2.drawUTF8(0, y, line.c_str());
          y += 16;
          line = wstr + " ";
          lineWidth = wordWidth + u8g2.getUTF8Width(" ");
        }
      } else {
        // word itself longer than screen: break it
        int startIdx = 0;
        int len = wstr.length();
        while (startIdx < len) {
          // build largest substring from startIdx that fits
          int endIdx = len;
          String part;
          // If current line has content, flush it first to avoid mixing partial long word onto same line
          if (lineWidth > 0) {
            u8g2.drawUTF8(0, y, line.c_str());
            y += 16;
            line = "";
            lineWidth = 0;
          }
          // binary-ish search for maximum fitting chunk to avoid O(n^2)
          int low = 1;
          int high = len - startIdx;
          int fit = 1;
          while (low <= high) {
            int mid = (low + high) / 2;
            String candidate = wstr.substring(startIdx, startIdx + mid);
            if (u8g2.getUTF8Width(candidate.c_str()) <= displayWidth) {
              fit = mid;
              low = mid + 1;
            } else {
              high = mid - 1;
            }
          }
          part = wstr.substring(startIdx, startIdx + fit);
          // draw this part
          u8g2.drawUTF8(0, y, part.c_str());
          y += 16;
          startIdx += fit;
        }
        // after splitting long word, reset line for next word
        line = "";
        lineWidth = 0;
      }

      word = strtok(NULL, " ");
    }
    if (line.length()) {
      u8g2.drawUTF8(0, y, line.c_str());
      y += 16;
    }
  }

  verticalOffset -= newsScrollSpeed;
  if (y < 0) {
    verticalOffset = 64;
    currentFeed = (currentFeed + 1) % numFeeds;
    fetchHeadlines();
  }

  // === Time + Weather Scrolling with padded Background ===
  int textWidth = u8g2.getUTF8Width(timeWeatherLine.c_str());
  int textHeight = 16; // height for font_courR14_tf approximation
  int charPad = u8g2.getUTF8Width("W") * 14; // estimate width for padding

  // Draw padded background box
  u8g2.setDrawColor(0); // black
  u8g2.drawBox(infoOffset - charPad, 64 - textHeight + 1, textWidth + charPad * 2, textHeight);

  // Draw foreground text
  u8g2.setDrawColor(1); // white
  u8g2.drawUTF8(infoOffset, 64, timeWeatherLine.c_str());
  infoOffset -= infoSpeed;

  if (infoOffset < -u8g2.getUTF8Width(timeWeatherLine.c_str())) {
    infoOffset = 128; 
    fetchWeather();
  }

  u8g2.sendBuffer();
  delay(15);
}

// === Utilities ===
String convertToUTF8(String str) {
  str.replace("£", "\xC2\xA3");
  str.replace("é", "\xC3\xA9");
  str.replace("ë", "\xC3\xAB");
  str.replace("ï", "\xC3\xAF");
  return str;
}

String twoDigit(int v) {
  if (v < 10) return "0" + String(v);
  return String(v);
}

String getFormattedLocalTime() {
  time_t now;
  time(&now);
  struct tm * timeinfo = localtime(&now);
  if (!timeinfo) return "--:--:--";
  String h = twoDigit(timeinfo->tm_hour);
  String m = twoDigit(timeinfo->tm_min);
  String s = twoDigit(timeinfo->tm_sec);
  return h + ":" + m + ":" + s;
}

String getDay2Letter() {
  time_t now;
  time(&now);
  struct tm * timeinfo = localtime(&now);
  int wday = timeinfo->tm_wday; // 0 = Sunday
  const char* days2[] = {"SU", "MO", "TU", "WE", "TH", "FR", "SA"};
  String s = days2[wday];
  return s;
}

void fetchHeadlines() {
  timeClient.update();
  unsigned long epoch = timeClient.getEpochTime();
  struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
  settimeofday(&tv, nullptr);

  String feedTime = getFormattedLocalTime(); // time of refresh
  String feedDay2 = getDay2Letter();
  String timePrefix = "[" + feedDay2 + " " + feedTime + "] ";

  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  if (http.begin(client, newsUrls[currentFeed])) {
    int httpCode = http.GET();
    if (httpCode > 0) {
      String payload = http.getString();
      parseRSS(payload, timePrefix);
    }
    http.end();
  }
}

void parseRSS(String xml, const String& prefix) {
  numHeadlines = 0;
  int pos = 0;
  bool firstTitleSeen = false;
  while ((pos = xml.indexOf("<title>", pos)) >= 0 && numHeadlines < 40) {
    int endPos = xml.indexOf("</title>", pos);
    if (endPos > pos) {
      String headline = xml.substring(pos + 7, endPos);
      headline.replace("<![CDATA[", "");
      headline.replace("]]>", "");
      headline = convertToUTF8(headline);
      if (!firstTitleSeen) {
        headlines[numHeadlines] = prefix + headline;
        firstTitleSeen = true;
      } else {
        headlines[numHeadlines] = (numHeadlines > 0) ? "-|- " + headline : headline;
      }
      numHeadlines++;
    }
    pos = endPos + 8;
  }
}

void fetchWeather() {
  WiFiClient client;
  HTTPClient http;

  // === Fetch Current Weather ===
  String urlNow = "http://api.openweathermap.org/data/2.5/weather?lat=" + String(latitude, 2) +
                  "&lon=" + String(longitude, 2) +
                  "&units=metric&appid=" + openWeatherApiKey;

  String currentSummary = "";
  String windStr = "";
  if (http.begin(client, urlNow)) {
    int httpCode = http.GET();
    if (httpCode == 200) {
      String payload = http.getString();
      DynamicJsonDocument doc(2048);
      DeserializationError error = deserializeJson(doc, payload);
      if (!error) {
        float temp = doc["main"]["temp"];
        const char* condition = doc["weather"][0]["main"];
        float windSpeed = doc["wind"]["speed"];
        int windDeg = doc["wind"]["deg"];

        // Convert degrees to compass
        String dirs[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
        int index = (windDeg + 22) / 45;
        windStr = String(windSpeed, 1) + "m/s " + dirs[index % 8];

        currentSummary = String(temp, 1) + "°C " + String(condition) + " 🌬 " + windStr;
      }
    }
    http.end();
  }

  delay(200);

  // === Fetch Next 3-Hour Forecast ===
  String urlForecast = "http://api.openweathermap.org/data/2.5/forecast?lat=" + String(latitude, 2) +
                       "&lon=" + String(longitude, 2) +
                       "&units=metric&appid=" + openWeatherApiKey;

  String nextSummary = "";
  if (http.begin(client, urlForecast)) {
    int httpCode = http.GET();
    if (httpCode == 200) {
      String payload = http.getString();
      DynamicJsonDocument doc(8192);
      DeserializationError error = deserializeJson(doc, payload);
      if (!error) {
        JsonObject forecast = doc["list"][0];
        float temp = forecast["main"]["temp"];
        const char* condition = forecast["weather"][0]["main"];
        nextSummary = String(temp, 1) + "°C " + String(condition);
      }
    }
    http.end();
  }

  if (currentSummary.length() > 0 && nextSummary.length() > 0) {
    String day2 = getDay2Letter();
    weatherInfo = day2 + " Now: " + currentSummary + " | Next: " + nextSummary;
  } else {
    weatherInfo = "⚠️ Weather unavailable";
  }
}
