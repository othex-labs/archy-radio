// Archy Radio: a web radio for the M5Stack Cardputer ADV (and the original Cardputer).
//
// My stations come from /station_list.txt on the SD card, one per line:
//     Station name,http://host/stream
// Lines starting with # are skipped. MP3 and AAC streams over http or https,
// .m3u/.pls playlist links and HLS (.m3u8) all work.
//
// Browse: the most played stations per genre (pop, dance, news...) from the
// free radio-browser.info directory; s saves one to My stations.
//
// Wi-Fi: the first time, pick your network and type its password; it's
// remembered. (Launcher keeps its passwords encrypted, so they can't be reused.)
//
// Web remote: once on Wi-Fi the radio serves a page at its address (shown on
// the help screen) and at http://archyradio.local: play, volume, edit My
// stations, browse charts, brightness and screen. k sets an optional PIN.
//
// Keys:  , /  previous / next station      ; .  volume up / down
//        Enter  my stations    b  browse genres    w  Wi-Fi    h  help
//        m  mute    r  reconnect    s  save station    1-9  my station 1-9
//        [ ]  brightness down / up    o  screen off (any key turns it back on)
//        k  web remote PIN
//        `  (Esc) back
//
// Audio: ESP8266Audio decodes, AudioOutputM5Speaker hands the PCM to
// M5.Speaker, which drives whichever amp/codec the board has (the ADV's
// ES8311 included). The stream decodes on core 0, the UI runs on core 1.

#include <M5Cardputer.h>
#include <SD.h>
#include <SPI.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <esp_rom_sys.h>
#include <esp_system.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <atomic>
#include <mutex>
#include <vector>
#include <algorithm>

#include <AudioFileSourceBuffer.h>
#include <AudioGeneratorMP3.h>
#include <AudioGeneratorAAC.h>
#include "AudioOutputM5Speaker.h"
#include "ArchyStream.h"
#include "ArchyHls.h"
#include "WebPage.h"

#define APP_VERSION "1.2.1"

// Cardputer SD card and the Cap LoRa module share one SPI bus.
static constexpr int SD_SCK = 40, SD_MISO = 39, SD_MOSI = 14, SD_CS = 12;
static constexpr int LORA_CS = 5;  // held high so the LoRa cap stays off the bus

static constexpr const char* STATION_FILE = "/station_list.txt";
static constexpr size_t MAX_STATIONS = 100;

struct Station { String name; String url; };
static std::vector<Station> stations;  // My stations (from the SD card)
static std::vector<Station> charted;   // the genre chart being browsed
static std::vector<Station> chartPlaying;  // the chart a station is playing from
static String chartPlayingTitle;

// ---- stream buffers (allocated once, before Wi-Fi/TLS fragment the heap)
static constexpr int streamBufSize = 32 * 1024;
static constexpr int bufferStartLevel = streamBufSize * 3 / 4;
static constexpr int bufferLowLevel = streamBufSize / 8;
static constexpr uint32_t bufferWaitMs = 4000;
// One block both decoders share, taken before Wi-Fi breaks the heap into
// pieces: MP3 needs 29 KB, AAC (built without SBR, see patch_aac.py) 35 KB.
static constexpr int codecSizeFull = 36 * 1024;
static constexpr int mp3CodecSize = 29192;
static uint8_t* streamBuf = nullptr;
static void* codecSpace = nullptr;
static int codecSize = 0;

static AudioOutputM5Speaker out(&M5.Speaker, 0);
static AudioGenerator* decoder = nullptr;
static ArchyStream* icy = nullptr;       // Shoutcast/Icecast stream, or
static ArchyHls* hls = nullptr;          // HLS stream
static AudioFileSourceBuffer* buff = nullptr;  // buffer in front of `icy`

// ---- shared between the decode task and the UI
static std::mutex stationMx;
static Station requested, nowPlaying;    // guarded by stationMx
static std::atomic<bool> requestPending{false};
static std::atomic<int> bufferPct{0};
static portMUX_TYPE textMux = portMUX_INITIALIZER_UNLOCKED;
static char nowTitle[128] = "";
static char statusText[48] = "";
static char codecText[8] = "";

static Preferences prefs;
static int volume = 128;
static bool muted = false;
static int brightness = 128;      // backlight, 16-255
static bool screenOff = false;    // o: backlight off and no drawing; the radio keeps playing
static int batteryPct = -1;       // -1 until the first reading

static void setText(char* dst, size_t n, const char* s) {
  portENTER_CRITICAL(&textMux);
  strlcpy(dst, s ? s : "", n);
  portEXIT_CRITICAL(&textMux);
}
static void getText(char* dst, size_t n, const char* src) {
  portENTER_CRITICAL(&textMux);
  strlcpy(dst, src, n);
  portEXIT_CRITICAL(&textMux);
}
static void setStatus(const char* s) { setText(statusText, sizeof(statusText), s); }

// The app's own USB Serial stays silent after Launcher starts it, so logs go
// through the ROM console, which still reaches USB.
static void logf(const char* fmt, ...) {
  char b[200];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(b, sizeof(b), fmt, ap);
  va_end(ap);
  esp_rom_printf("%s", b);
}

// Start-up steps go to the ROM console (it still reaches USB when the app's own
// Serial doesn't) and to the bottom line of the screen until the app is running.
static bool screenSteps = true;
static void step(const char* what) {
  uint32_t ms = millis();
  unsigned heap = ESP.getFreeHeap();
  esp_rom_printf("[radio] %u ms: %s heap=%u\n", (unsigned)ms, what, heap);
  if (!screenSteps) return;
  auto& d = M5Cardputer.Display;
  int x = d.getCursorX(), y = d.getCursorY();
  char line[64];
  snprintf(line, sizeof(line), "%u.%us %s  %uK", (unsigned)(ms / 1000), (unsigned)(ms / 100 % 10), what, heap / 1024);
  d.fillRect(0, d.height() - 14, d.width(), 14, TFT_BLACK);
  d.setFont(&fonts::Font2);
  d.setTextColor(d.color565(0, 170, 160), TFT_BLACK);
  d.drawString(line, 2, d.height() - 14);
  d.setFont(&fonts::efontCN_16);
  d.setCursor(x, y);
}

// ---------------------------------------------------------------- screen basics

// The screen is drawn in a 4-bit palette canvas (16 KB instead of 64 KB).
enum Pal : uint8_t { BG, FG, DIM, TEAL, SEL, BRIGHT, ALERT, LINE };
static M5Canvas canvas(&M5Cardputer.Display);
static const lgfx::IFont* FONT = &fonts::efontCN_16;      // Latin, Cyrillic, CJK...
static const lgfx::IFont* FONT_BIG = &fonts::efontCN_24;

static void bootLine(const String& s) {
  auto& d = M5Cardputer.Display;
  d.setTextColor(0xC618, TFT_BLACK);
  d.println(s);
}

// ---------------------------------------------------------------- SD + files

static bool sdReady = false;

static bool mountSD() {
  pinMode(LORA_CS, OUTPUT);
  digitalWrite(LORA_CS, HIGH);
  SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  if (SD.begin(SD_CS, SPI, 25000000)) return true;
  SD.end();
  return SD.begin(SD_CS, SPI, 4000000);  // slow cards
}

#define LIST_HEADER \
  "# Archy Radio stations: one per line, Name,URL\n" \
  "# http or https; MP3 or AAC; .m3u, .pls and HLS (.m3u8) links work too.\n" \
  "# Edit this file on the SD card to make your own list (up to 100 stations),\n" \
  "# or press s in Archy Radio to save a station you found under Browse.\n"
static const char* STARTER_LIST =
  LIST_HEADER
  // Listener-supported stations that publish their stream links for any player.
  "Radio Paradise,https://stream.radioparadise.com/mp3-192\n"
  "Radio Paradise Mellow,https://stream.radioparadise.com/mellow-192\n"
  "Radio Paradise Rock,https://stream.radioparadise.com/rock-192\n"
  "SomaFM Groove Salad,https://ice1.somafm.com/groovesalad-128-mp3\n"
  "SomaFM Drone Zone,https://ice2.somafm.com/dronezone-128-mp3\n"
  "SomaFM Indie Pop Rocks,https://ice1.somafm.com/indiepop-128-mp3\n"
  "SomaFM Secret Agent,https://ice1.somafm.com/secretagent-128-mp3\n"
  "KEXP 90.3 Seattle,https://kexp-mp3-128.streamguys1.com/kexp128.mp3\n"
  "Classic Vinyl HD,https://icecast.walmradio.com:8443/classic\n"
  "Adroit Jazz Underground,https://icecast.walmradio.com:8443/jazz\n";

// The list version 1.0.0 wrote; replaced by the new starter list if untouched.
static const char* STARTER_V100_FIRST_LINE =
  "# Archy Radio stations: one per line, Name,URL  (http or https, MP3 or AAC, .m3u/.pls ok)";

static std::vector<Station> parseList(const String& text) {
  std::vector<Station> list;
  int start = 0;
  while (start < (int)text.length() && list.size() < MAX_STATIONS) {
    int end = text.indexOf('\n', start);
    if (end < 0) end = text.length();
    String line = text.substring(start, end);
    start = end + 1;
    line.trim();
    if (line.isEmpty() || line[0] == '#') continue;
    // The URL starts at the comma before "http", so names may contain commas.
    String lower = line;
    lower.toLowerCase();
    int at = lower.lastIndexOf(",http");
    if (at < 0) at = line.indexOf(',');
    Station s;
    if (at < 0) { s.url = line; s.name = line; }
    else { s.name = line.substring(0, at); s.url = line.substring(at + 1); }
    s.name.trim(); s.url.trim();
    int colon = s.url.indexOf(':');
    if (colon > 0 && colon < 6) {  // "HTTPS://..." plays like "https://..."
      String scheme = s.url.substring(0, colon);
      scheme.toLowerCase();
      s.url = scheme + s.url.substring(colon);
    }
    if (s.url.startsWith("http")) list.push_back(s);
  }
  return list;
}

static void parseStations(const String& text) { stations = parseList(text); }

static const char* NEW_FILE = "/station_list.new";
static const char* BAK_FILE = "/station_list.txt.bak";

static void loadStations() {
  if (sdReady) {
    // A web save that lost power between its renames leaves the list as
    // .new (written and checked) or only as .bak: put it back.
    if (!SD.exists(STATION_FILE)) {
      if (SD.exists(NEW_FILE)) SD.rename(NEW_FILE, STATION_FILE);
      else if (SD.exists(BAK_FILE)) SD.rename(BAK_FILE, STATION_FILE);
    }
    // Note whether the file is there before close(): a closed File tests false.
    File f = SD.open(STATION_FILE);
    bool found = f;
    String text = found ? f.readString() : String();
    if (found) f.close();
    bool untouchedOld = text.startsWith(STARTER_V100_FIRST_LINE) && text.indexOf("BBC World Service,") > 0 &&
                        text.length() < 900;
    if (!found || untouchedOld) {
      File w = SD.open(STATION_FILE, FILE_WRITE);
      if (w) { w.print(STARTER_LIST); w.close(); }
      text = STARTER_LIST;
    }
    parseStations(text);
  } else {
    parseStations(STARTER_LIST);
  }
}

static uint32_t listRev = 1;  // goes up whenever My stations change, so the web page knows

// A name as the station file can hold it: one line, not starting with #.
static String fileName(String name) {
  name.replace("\r", " ");
  name.replace("\n", " ");
  name.trim();
  while (name.startsWith("#")) { name.remove(0, 1); name.trim(); }
  return name;
}

// Writes `text` and tells whether all of it reached the card.
static bool writeAll(File& f, const String& text) {
  return text.length() > 0 && f.print(text) == text.length();
}

static bool saveStation(const Station& s) {
  for (auto& m : stations) if (m.url == s.url) return true;  // already there
  if (!sdReady || stations.size() >= MAX_STATIONS) return false;
  Station add{fileName(s.name), s.url};
  if (add.name.isEmpty()) add.name = add.url;
  File f = SD.open(STATION_FILE, FILE_APPEND);
  if (!f) return false;
  bool ok = writeAll(f, "\n") && writeAll(f, add.name) && writeAll(f, ",") && writeAll(f, add.url) && writeAll(f, "\n");
  f.close();
  if (!ok) return false;
  stations.push_back(add);
  listRev++;
  return true;
}

// ---------------------------------------------------------------- Wi-Fi

struct Net { String ssid; String pwd; };
static Preferences wifiPrefs;  // our own saved networks, newest first

static std::vector<Net> savedNetworks() {
  step("saved networks");
  std::vector<Net> nets;
  int n = wifiPrefs.getInt("n", 0);
  for (int i = 0; i < n; i++)
    nets.push_back({wifiPrefs.getString(("s" + String(i)).c_str()), wifiPrefs.getString(("p" + String(i)).c_str())});
  // Launcher's entries saved without a password (open networks) work as they are.
  if (sdReady) {
    File f = SD.open("/config.conf");
    JsonDocument doc;
    if (f && deserializeJson(doc, f) == DeserializationError::Ok) {
      JsonVariant root = doc.is<JsonArray>() ? doc[0].as<JsonVariant>() : doc.as<JsonVariant>();
      for (JsonObject w : root["wifi"].as<JsonArray>()) {
        String pwd = w["pwd"] | "";
        if (w["secure"].as<bool>() && pwd.length()) continue;  // encrypted
        nets.push_back({w["ssid"] | "", pwd});
      }
    }
    if (f) f.close();
  }
  return nets;
}

static void rememberNetwork(const String& ssid, const String& pwd) {
  std::vector<Net> nets{{ssid, pwd}};
  int n = wifiPrefs.getInt("n", 0);
  for (int i = 0; i < n && nets.size() < 5; i++) {
    String s = wifiPrefs.getString(("s" + String(i)).c_str());
    if (s != ssid) nets.push_back({s, wifiPrefs.getString(("p" + String(i)).c_str())});
  }
  for (size_t i = 0; i < nets.size(); i++) {
    wifiPrefs.putString(("s" + String(i)).c_str(), nets[i].ssid);
    wifiPrefs.putString(("p" + String(i)).c_str(), nets[i].pwd);
  }
  wifiPrefs.putInt("n", nets.size());
}

static bool joinNetwork(const String& ssid, const String& pwd, uint32_t timeoutMs = 15000) {
  WiFi.disconnect();
  delay(100);
  WiFi.begin(ssid.c_str(), pwd.c_str());
  uint32_t t = millis(), shown = 0;
  while (WiFi.status() != WL_CONNECTED && millis() - t < timeoutMs) {
    M5Cardputer.update();
    delay(100);
    uint32_t sec = (millis() - t) / 1000;
    if (sec != shown) {
      shown = sec;
      char b[40];
      snprintf(b, sizeof(b), "join %us status %d", (unsigned)sec, (int)WiFi.status());
      step(b);
    }
  }
  return WiFi.status() == WL_CONNECTED;
}

struct ScanNet { String ssid; int rssi; bool open; };
static std::vector<ScanNet> scanned;

static void scanWiFi() {
  scanned.clear();
  step("scan");
  // Scan in the background with a time limit, so a stuck scan can't freeze the app.
  int found = WIFI_SCAN_FAILED;
  for (int attempt = 0; attempt < 2 && found < 0; attempt++) {
    if (attempt) {  // a failed scan: restart the radio once and try again
      step("wifi restart");
      WiFi.disconnect(true);
      WiFi.mode(WIFI_OFF);
      delay(200);
      WiFi.mode(WIFI_STA);
      WiFi.setSleep(false);
      delay(200);
    }
    WiFi.scanDelete();
    int r = WiFi.scanNetworks(true);
    char b[40];
    snprintf(b, sizeof(b), "scan start %d", r);
    step(b);
    found = WIFI_SCAN_RUNNING;
    uint32_t shown = 0;
    for (uint32_t t = millis(); millis() - t < 10000;) {
      found = WiFi.scanComplete();
      if (found != WIFI_SCAN_RUNNING) break;
      M5Cardputer.update();
      delay(50);
      uint32_t sec = (millis() - t) / 1000;
      if (sec != shown) {
        shown = sec;
        snprintf(b, sizeof(b), "scanning %us", (unsigned)sec);
        step(b);
      }
    }
  }
  {
    char b[40];
    snprintf(b, sizeof(b), "scan found %d", found);
    step(b);
  }
  for (int i = 0; i < found; i++) {
    String s = WiFi.SSID(i);
    if (s.isEmpty()) continue;
    auto it = std::find_if(scanned.begin(), scanned.end(), [&](const ScanNet& x) { return x.ssid == s; });
    if (it != scanned.end()) { it->rssi = std::max(it->rssi, (int)WiFi.RSSI(i)); continue; }
    scanned.push_back({s, WiFi.RSSI(i), WiFi.encryptionType(i) == WIFI_AUTH_OPEN});
  }
  WiFi.scanDelete();
  std::sort(scanned.begin(), scanned.end(), [](const ScanNet& a, const ScanNet& b) { return a.rssi > b.rssi; });
}

// Joins the strongest network we know. False: the user picks one.
static bool autoConnect() {
  auto known = savedNetworks();
  {
    char b[40];
    snprintf(b, sizeof(b), "known %d", (int)known.size());
    step(b);
  }
  if (known.empty()) return false;
  bootLine("Looking for Wi-Fi...");
  scanWiFi();
  for (auto& s : scanned)
    for (auto& k : known)
      if (k.ssid == s.ssid) {
        bootLine("Joining " + s.ssid);
        if (joinNetwork(k.ssid, k.pwd)) return true;
      }
  return false;
}

// ---------------------------------------------------------------- decoding

static void metaCB(void*, const char* type, bool, const char* string) {
  if (strcmp(type, "StreamTitle") == 0) setText(nowTitle, sizeof(nowTitle), string);
}

static void stopStream() {
  if (decoder) { decoder->stop(); delete decoder; decoder = nullptr; }
  if (buff) { buff->close(); delete buff; buff = nullptr; }
  if (icy) { icy->close(); delete icy; icy = nullptr; }
  if (hls) { hls->close(); delete hls; hls = nullptr; }
  out.stop();
}

static uint32_t fillLevel() { return hls ? hls->fillLevel() : buff ? buff->getFillLevel() : 0; }
static uint32_t sourcePos() { return hls ? hls->getPos() : icy ? icy->getPos() : 0; }

static bool waitForBuffer(int level, bool* timedOut) {
  *timedOut = false;
  uint32_t start = millis();
  while (fillLevel() < (uint32_t)level) {
    if (requestPending) return false;
    if (millis() - start >= bufferWaitMs) { *timedOut = true; break; }
    if (buff) buff->loop();
    bufferPct = fillLevel() * 100 / streamBufSize;
    delay(1);
  }
  bufferPct = fillLevel() * 100 / streamBufSize;
  return true;
}

// AAC when the stream says so (audio/aac, audio/aacp, audio/mp4), else MP3.
static bool isAAC(const String& type, const String& url) {
  if (type.indexOf("aac") >= 0 || type.indexOf("mp4") >= 0) return true;
  if (type.indexOf("mpeg") >= 0 || type.indexOf("mp3") >= 0) return false;
  String u = url; u.toLowerCase();
  return u.indexOf("aac") >= 0 || u.endsWith(".m4a");
}

static void logHeap(const char* what) {
  logf("[radio] %s heap=%u largest=%u\n", what, (unsigned)ESP.getFreeHeap(),
                (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

// Opens the station; false if it can't be played.
static bool startStation(const Station& st) {
  icy = new ArchyStream();
  icy->RegisterMetadataCB(metaCB, nullptr);
  String hlsUrl;
  if (!icy->open(st.url.c_str())) {
    bool wantsHls = icy->needsHls;
    hlsUrl = icy->hlsUrl;
    delete icy;
    icy = nullptr;
    if (!wantsHls) return false;
    hls = new ArchyHls(streamBuf, streamBufSize);
    if (!hls->open(hlsUrl.c_str())) return false;
  } else {
    buff = new AudioFileSourceBuffer(icy, streamBuf, streamBufSize);
  }
  return true;
}

static void decodeTask(void*) {
  bool starved = false;
  uint32_t lastPos = 0, lastProgress = 0;
  Station playing;
  for (;;) {
    delay(1);
    if (requestPending.exchange(false)) {
      stopStream();
      {
        std::lock_guard<std::mutex> lock(stationMx);
        playing = requested;
      }
      setText(nowTitle, sizeof(nowTitle), "");
      setText(codecText, sizeof(codecText), "");
      setStatus("Connecting...");
      bufferPct = 0;
      if (!startStation(playing)) {
        stopStream();
        if (!requestPending) setStatus("Can't play this station");
        logf("[radio] open failed: %s\n", playing.url.c_str());
        logHeap("after fail");
        continue;
      }
      setStatus("Buffering...");
      bool timedOut;
      if (!waitForBuffer(bufferStartLevel, &timedOut)) continue;
      starved = timedOut;
      String type = hls ? hls->contentType() : icy->contentType();
      String url = hls ? hls->url() : icy->url();
      bool aac = isAAC(type, url);
      logf("[radio] %s type=%s heap=%u largest=%u\n", aac ? "AAC" : "MP3", type.c_str(),
           (unsigned)ESP.getFreeHeap(), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
      if (aac && codecSize < codecSizeFull) {
        stopStream();
        setStatus("Not enough memory for AAC");
        continue;
      }
      decoder = aac ? (AudioGenerator*)new AudioGeneratorAAC(codecSpace, codecSize)
                    : (AudioGenerator*)new AudioGeneratorMP3(codecSpace, codecSize);
      AudioFileSource* src = hls ? (AudioFileSource*)hls : (AudioFileSource*)buff;
      if (!decoder->begin(src, &out)) {
        logf("[radio] decoder begin failed\n");
        stopStream();
        setStatus("Unsupported stream");
        continue;
      }
      setText(codecText, sizeof(codecText), hls ? (aac ? "HLS AAC" : "HLS MP3") : (aac ? "AAC" : "MP3"));
      setStatus("Playing");
      logf("[radio] playing %s  type=%s  %s\n", playing.name.c_str(), type.c_str(), url.c_str());
      logHeap("playing");
      lastPos = sourcePos();
      lastProgress = millis();
      continue;
    }
    if (decoder && decoder->isRunning()) {
      uint32_t level = fillLevel();
      bufferPct = level * 100 / streamBufSize;
      if (sourcePos() != lastPos) { lastPos = sourcePos(); lastProgress = millis(); }
      bool stalled = millis() - lastProgress > 12000;  // connection silently dead
      if (!stalled) {
        if (starved) {
          if (level >= (uint32_t)bufferStartLevel) starved = false;
        } else if (level < (uint32_t)bufferLowLevel) {
          setStatus("Buffering...");
          bool timedOut;
          if (!waitForBuffer(bufferStartLevel, &timedOut)) continue;
          starved = timedOut;
          setStatus("Playing");
        }
        if (decoder->loop()) continue;
      }
      // The stream ended, broke or stalled: reconnect to the same station after a pause.
      setStatus("Reconnecting...");
      logf("[radio] dropped (stalled=%d)\n", stalled);
      stopStream();
      for (int i = 0; i < 200 && !requestPending; i++) delay(10);
      std::lock_guard<std::mutex> lock(stationMx);
      if (!requestPending) { requested = playing; requestPending = true; }
    }
  }
}

// ---------------------------------------------------------------- radio-browser

static const char* GENRES[] = {"Top USA", "Top world", "pop", "rock", "dance", "hip hop", "country", "jazz",
                               "classical", "news", "talk", "chillout", "80s", "90s", "oldies", "electronic",
                               "latin", "christian", "sports", "ambient", "lounge", "metal", "reggae", "blues"};
static constexpr int GENRE_COUNT = sizeof(GENRES) / sizeof(GENRES[0]);
static bool usOnly = false;
static String chartTitle;

static String urlEncode(const String& s) {
  String o;
  for (char c : s) {
    if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') o += c;
    else { char b[4]; snprintf(b, sizeof(b), "%%%02X", (uint8_t)c); o += b; }
  }
  return o;
}

static String niceGenre(const char* g) {
  String s = g;
  if (s.length()) s.setCharAt(0, toupper(s[0]));
  return s;
}

// Asks radio-browser for stations and keeps the first `keep` playable ones in
// `charted`. Returns how many it found (`charted` is left alone on 0), or -1
// when no server answered.
static int fetchStations(const String& query, size_t keep) {
  static const char* hosts[] = {"http://de1.api.radio-browser.info", "http://de2.api.radio-browser.info",
                                "https://fi1.api.radio-browser.info"};
  JsonDocument filter;
  filter["name"] = true;
  filter["url_resolved"] = true;
  filter["codec"] = true;
  filter["hls"] = true;
  uint32_t started = millis();
  for (auto host : hosts) {
    if (millis() - started > 15000) break;  // the keys and the web remote wait meanwhile
    ArchyHttp net;
    String url = String(host) + "/json/stations/search?" + query;
    if (!net.get(url, false, 8000)) continue;
    // One station at a time, so a long answer never has to fit in memory at once.
    Stream& in = *net.stream();
    std::vector<Station> found;
    bool broken = !in.find('[');
    JsonDocument doc;
    while (!broken && found.size() < keep) {
      DeserializationError err = deserializeJson(doc, in, DeserializationOption::Filter(filter));
      if (err) {
        // "[]" (nothing matched) ends at once with InvalidInput; anything else is a broken answer.
        broken = !(err == DeserializationError::InvalidInput && found.empty());
        if (broken) logf("[radio] chart json: %s\n", err.c_str());
        break;
      }
      JsonObject s = doc.as<JsonObject>();
      String codec = s["codec"] | "";
      bool isHls = (s["hls"] | 0) != 0;
      bool ok = codec == "MP3" || codec == "AAC" || codec == "AAC+" || (isHls && codec == "UNKNOWN");
      String name = s["name"] | "";
      String u = s["url_resolved"] | "";
      name.trim();
      if (ok && !name.isEmpty() && u.startsWith("http") &&
          !std::any_of(found.begin(), found.end(), [&](const Station& x) { return x.name == name; }))
        found.push_back({name, u});
      if (!in.findUntil(",", "]")) break;
    }
    net.end();
    if (broken) continue;
    if (found.empty()) return 0;
    charted = std::move(found);
    return charted.size();
  }
  return -1;
}

// Fills `charted` with the most played stations of a genre. False on failure.
static bool loadChart(int genre) {
  String query = "order=clickcount&reverse=true&hidebroken=true&limit=80";
  if (genre == 0) query += "&countrycode=US";
  else if (genre >= 2) {
    query += "&tagExact=true&tag=" + urlEncode(GENRES[genre]);
    if (usOnly) query += "&countrycode=US";
  }
  return fetchStations(query, 50) > 0;
}

// ---------------------------------------------------------------- UI state

enum Mode { PLAYER, MY_LIST, GENRE_LIST, CHART, WIFI_LIST, WIFI_PASS, PIN_ENTRY, HELP };
static Mode mode = PLAYER;
static int cursor = 0;            // highlighted row in the current list
static int genreCursor = 0;
static int playingFrom = 0;       // 0 = my stations, 1 = the chart
static int playingIndex = -1;
static String passSsid, passText;
static String pinText, webPin;    // the web remote's PIN; empty = none
static WebServer web(80);
static bool webOn = false;        // started once Wi-Fi is up
static uint32_t rebootAt = 0;     // when the web remote asked for a restart
static String toast;
static uint32_t toastUntil = 0;
static int scroll = 0;
static uint32_t lastDraw = 0;

static void showToast(const String& s) { toast = s; toastUntil = millis() + 2500; }

static void applyVolume() { M5Cardputer.Speaker.setVolume(muted ? 0 : volume); }

static void setBrightness(int b) {
  brightness = std::max(16, std::min(255, b));
  if (!screenOff) M5Cardputer.Display.setBrightness(brightness);
  prefs.putInt("bri", brightness);
}

static void setScreenOff(bool off) {
  screenOff = off;
  auto& d = M5Cardputer.Display;
  if (off) { d.setBrightness(0); d.sleep(); }
  else { d.wakeup(); d.setBrightness(brightness); }
}

// The battery level from its voltage (an ADC pin on the Cardputer), averaged
// over a few readings since the audio load makes single ones jumpy.
static void readBattery() {
  int sum = 0, n = 0;
  for (int i = 0; i < 4; i++) {
    int v = (int)M5Cardputer.Power.getBatteryLevel();
    if (v >= 0) { sum += v; n++; }
  }
  if (!n) return;
  int v = std::min(100, sum / n);
  batteryPct = batteryPct < 0 ? v : (batteryPct * 3 + v) / 4;
}

static std::vector<Station>& listOf(int from) { return from == 1 ? chartPlaying : stations; }

static void play(int from, int i) {
  auto& list = listOf(from);
  if (list.empty()) return;
  i = ((i % (int)list.size()) + list.size()) % list.size();
  playingFrom = from;
  playingIndex = i;
  {
    std::lock_guard<std::mutex> lock(stationMx);
    requested = list[i];
    nowPlaying = list[i];
    requestPending = true;
  }
  if (from == 0) prefs.putInt("st", i);
}

// ---------------------------------------------------------------- drawing

// Text that scrolls sideways when it doesn't fit.
static void drawScrolling(const String& text, int x, int y, int w, int h) {
  int tw = canvas.textWidth(text);
  canvas.setClipRect(x, y, w, h);
  if (tw <= w) canvas.drawString(text, x, y);
  else {
    int span = tw + 40;
    int off = (scroll / 2) % span;
    canvas.drawString(text, x - off, y);
    canvas.drawString(text, x - off + span, y);
  }
  canvas.clearClipRect();
}

static void drawHeader(const String& title, const String& right = "") {
  auto& c = canvas;
  c.setFont(FONT);
  c.setTextDatum(top_left);
  c.setTextColor(TEAL);
  c.drawString(title, 4, 1);
  if (right.length()) {
    c.setTextColor(DIM);
    c.setTextDatum(top_right);
    c.drawString(right, 236, 1);
    c.setTextDatum(top_left);
  }
  c.drawFastHLine(0, 19, 240, LINE);
}

static void drawToast() {
  if (millis() > toastUntil) return;
  auto& c = canvas;
  c.setFont(FONT);
  int w = std::min<int>(232, c.textWidth(toast) + 16);
  c.fillRoundRect(120 - w / 2, 100, w, 24, 6, SEL);
  c.setTextColor(BRIGHT);
  c.setTextDatum(middle_center);
  c.drawString(toast, 120, 112);
  c.setTextDatum(top_left);
}

static void drawPlayer() {
  auto& c = canvas;
  c.fillScreen(BG);
  // header: name of the app, Wi-Fi bars, volume
  int rssi = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : -100;
  int bars = rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : rssi > -85 ? 1 : 0;
  c.setFont(FONT);
  c.setTextDatum(top_left);
  c.setTextColor(TEAL);
  c.drawString("Archy Radio", 4, 1);
  // right to left: volume, battery, Wi-Fi bars
  String vol = muted ? String("Muted") : "Vol " + String(volume * 100 / 255) + "%";
  int x = 236 - c.textWidth(vol);
  c.setTextColor(muted ? ALERT : FG);
  c.drawString(vol, x, 1);
  if (batteryPct >= 0) {
    x -= 26;  // a 20x10 battery with its tip on the right
    Pal col = batteryPct <= 15 ? ALERT : FG;
    c.drawRect(x, 5, 18, 10, col);
    c.fillRect(x + 18, 8, 2, 4, col);
    c.fillRect(x + 2, 7, (14 * batteryPct + 50) / 100, 6, col);
  }
  x -= 24;
  for (int i = 0; i < 4; i++) c.fillRect(x + i * 5, 13 - i * 3, 3, 3 + i * 3, i < bars ? FG : LINE);
  c.drawFastHLine(0, 19, 240, LINE);

  Station now;
  {
    std::lock_guard<std::mutex> lock(stationMx);
    now = nowPlaying;
  }
  c.setFont(FONT_BIG);
  c.setTextColor(FG);
  drawScrolling(now.name.length() ? now.name : String("No station"), 4, 26, 232, 26);

  char title[128], status[48], codec[8];
  getText(title, sizeof(title), nowTitle);
  getText(status, sizeof(status), statusText);
  getText(codec, sizeof(codec), codecText);
  c.setFont(FONT);
  c.setTextColor(DIM);
  drawScrolling(title, 4, 56, 232, 18);

  c.setTextColor(FG);
  String st = String(status);
  if (codec[0]) st += "  " + String(codec);
  c.drawString(st, 4, 80);
  auto& list = listOf(playingFrom);
  if (playingIndex >= 0) {
    c.setTextColor(DIM);
    c.setTextDatum(top_right);
    String where = (playingFrom == 1 ? String("Chart ") : String("")) + String(playingIndex + 1) + "/" +
                   String((int)list.size());
    c.drawString(where, 236, 80);
    c.setTextDatum(top_left);
  }
  c.drawRect(4, 99, 232, 6, LINE);
  c.fillRect(5, 100, (230 * std::min(100, bufferPct.load())) / 100, 4, TEAL);

  c.setTextColor(DIM);
  c.drawString(playingFrom == 1 ? "s save  Enter list  h help" : "Enter list  b browse  h help", 4, 115);
}

// A scrolling list: 5 rows under the header, highlighted row in deep teal.
template <typename F>
static void drawList(int count, int highlight, F label) {
  auto& c = canvas;
  c.setFont(FONT);
  const int rows = 5, rowH = 23, top = 21;
  int first = std::max(0, std::min(cursor - rows / 2, count - rows));
  for (int r = 0; r < rows && first + r < count; r++) {
    int i = first + r;
    int y = top + r * rowH;
    bool sel = i == cursor;
    if (sel) c.fillRoundRect(1, y, 238, rowH - 1, 4, SEL);
    c.setTextColor(sel ? BRIGHT : (i == highlight ? TEAL : FG));
    if (sel) drawScrolling(label(i), 6, y + 3, 228, 18);
    else {
      c.setClipRect(6, y + 3, 228, 18);
      c.drawString(label(i), 6, y + 3);
      c.clearClipRect();
    }
  }
  if (count == 0) {
    c.setTextColor(DIM);
    c.drawString("(empty)", 6, top + 4);
  }
}

static void drawScreen() {
  auto& c = canvas;
  switch (mode) {
    case PLAYER: drawPlayer(); break;
    case MY_LIST:
      c.fillScreen(BG);
      drawHeader("My stations", "Enter play");
      drawList(stations.size(), playingFrom == 0 ? playingIndex : -1,
               [](int i) { return String(i + 1) + "  " + stations[i].name; });
      break;
    case GENRE_LIST:
      c.fillScreen(BG);
      drawHeader("Browse", usOnly ? "u: USA only" : "u: all countries");
      drawList(GENRE_COUNT, -1, [](int i) { return niceGenre(GENRES[i]); });
      break;
    case CHART:
      c.fillScreen(BG);
      drawHeader(chartTitle, "s save");
      drawList(charted.size(), playingFrom == 1 && chartPlayingTitle == chartTitle ? playingIndex : -1,
               [](int i) { return String(i + 1) + "  " + charted[i].name; });
      break;
    case WIFI_LIST:
      c.fillScreen(BG);
      drawHeader("Pick your Wi-Fi", "r rescan");
      drawList(scanned.size(), -1, [](int i) {
        int r = scanned[i].rssi;
        String bars = r > -55 ? "4" : r > -65 ? "3" : r > -75 ? "2" : "1";
        return scanned[i].ssid + (scanned[i].open ? "  (open)" : "") + "  [" + bars + "/4]";
      });
      if (scanned.empty()) {
        c.setFont(FONT);
        c.setTextColor(DIM);
        c.setTextDatum(middle_center);
        c.drawString("No networks found", 120, 65);
        c.drawString("press r to look again", 120, 90);
        c.setTextDatum(top_left);
      }
      break;
    case WIFI_PASS: {
      c.fillScreen(BG);
      drawHeader("Wi-Fi password");
      c.setFont(FONT);
      c.setTextColor(DIM);
      c.drawString("Network:", 4, 26);
      c.setTextColor(FG);
      c.drawString(passSsid, 80, 26);
      c.drawRoundRect(2, 50, 236, 28, 4, TEAL);
      c.setTextColor(BRIGHT);
      String shown = passText + ((millis() / 500) % 2 ? "_" : " ");
      int tw = c.textWidth(shown);
      c.setClipRect(6, 54, 228, 20);
      c.drawString(shown, tw > 226 ? 232 - tw : 8, 55);
      c.clearClipRect();
      c.setTextColor(DIM);
      c.drawString("Enter connect   Del erase", 4, 88);
      c.drawString("Tab cancel", 4, 110);
      break;
    }
    case PIN_ENTRY: {
      c.fillScreen(BG);
      drawHeader("Web remote PIN");
      c.setFont(FONT);
      c.setTextColor(DIM);
      c.drawString("Digits, or empty for no PIN", 4, 26);
      c.drawRoundRect(2, 50, 236, 28, 4, TEAL);
      c.setTextColor(BRIGHT);
      c.drawString(pinText + ((millis() / 500) % 2 ? "_" : " "), 8, 55);
      c.setTextColor(DIM);
      c.drawString("Enter save   Del erase", 4, 88);
      c.drawString("`  (Esc) cancel", 4, 110);
      break;
    }
    case HELP:
      c.fillScreen(BG);
      drawHeader("Keys", WiFi.status() == WL_CONNECTED ? "Web " + WiFi.localIP().toString() : String("any key: back"));
      c.setFont(FONT);
      c.setTextColor(FG);
      c.drawString(",  /   station back / next", 4, 21);
      c.drawString(";  .   volume up / down", 4, 37);
      c.drawString("[  ]   brightness  o screen off", 4, 53);
      c.drawString("Enter my stations  b browse", 4, 69);
      c.drawString("s save  m mute  r reconnect", 4, 85);
      c.drawString("w Wi-Fi  1-9 my station", 4, 101);
      c.drawString("`  (Esc) back   k web PIN", 4, 117);
      break;
  }
  drawToast();
  c.pushSprite(0, 0);
}

static void drawBusy(const String& msg) {
  canvas.fillScreen(BG);
  drawHeader("Archy Radio");
  canvas.setFont(FONT);
  canvas.setTextColor(FG);
  canvas.setTextDatum(middle_center);
  canvas.drawString(msg, 120, 75);
  canvas.setTextDatum(top_left);
  canvas.pushSprite(0, 0);
}

// ---------------------------------------------------------------- keys

static void openWiFiPicker() {
  drawBusy("Looking for Wi-Fi...");
  scanWiFi();
  cursor = 0;
  mode = WIFI_LIST;
}

static void connectChosen(const String& ssid, const String& pwd) {
  drawBusy("Joining " + ssid + "...");
  if (joinNetwork(ssid, pwd)) {
    rememberNetwork(ssid, pwd);
    showToast("Connected");
    mode = PLAYER;
    if (playingIndex < 0 && !stations.empty()) play(0, std::min<int>(prefs.getInt("st", 0), (int)stations.size() - 1));
    else if (playingIndex >= 0) play(playingFrom, playingIndex);
  } else {
    showToast("Couldn't join; check the password");
    mode = WIFI_PASS;
    passSsid = ssid;
  }
}

static void moveCursor(char k, int count) {
  if (count <= 0) return;
  if (k == ';') cursor = (cursor + count - 1) % count;
  else if (k == '.') cursor = (cursor + 1) % count;
  else if (k == ',') cursor = std::max(0, cursor - 5);
  else if (k == '/') cursor = std::min(count - 1, cursor + 5);
}

// p (or Ctrl-S over serial): the screen as hex lines on the ROM console (4-bit
// palette indexes, two pixels a byte, high nibble first), for screenshots.
static void dumpScreen() {
  auto* p = (const uint8_t*)canvas.getBuffer();
  uint32_t len = canvas.bufferLength();
  if (!p) return;
  esp_rom_printf("\nSHOT %d %d %u\n", canvas.width(), canvas.height(), len);
  char line[8 + 96 + 2];
  for (uint32_t off = 0; off < len; off += 48) {
    int n = snprintf(line, sizeof(line), "S%04x:", (unsigned)off);
    for (uint32_t i = off; i < len && i < off + 48; i++) n += snprintf(line + n, sizeof(line) - n, "%02x", p[i]);
    esp_rom_printf("%s\n", line);
  }
  esp_rom_printf("SHOT END\n");
}

static void handleKey(char k) {
  if (screenOff) { setScreenOff(false); return; }  // any key wakes the screen and does nothing else
  bool typing = mode == WIFI_PASS || mode == PIN_ENTRY;
  if (k == 'p' && !typing) { dumpScreen(); return; }  // screenshot to the USB log
  if (!typing) {  // screen keys work everywhere but the text fields
    if (k == 'o') { setScreenOff(true); return; }
    if (k == '[' || k == ']') {
      setBrightness(brightness + (k == ']' ? 32 : -32));
      showToast("Brightness " + String(brightness * 100 / 255) + "%");
      return;
    }
  }
  bool connected = WiFi.status() == WL_CONNECTED;
  switch (mode) {
    case PLAYER:
      switch (k) {
        case ',': play(playingFrom, playingIndex - 1); break;
        case '/': play(playingFrom, playingIndex + 1); break;
        case ';': volume = std::min(255, volume + 16); muted = false; applyVolume(); prefs.putInt("vol", volume); break;
        case '.': volume = std::max(0, volume - 16); muted = false; applyVolume(); prefs.putInt("vol", volume); break;
        case 'm': muted = !muted; applyVolume(); break;
        case 'r': if (playingIndex >= 0) play(playingFrom, playingIndex); break;
        case '\n': mode = MY_LIST; cursor = playingFrom == 0 ? std::max(0, playingIndex) : 0; break;
        case 'b': mode = GENRE_LIST; cursor = genreCursor; break;
        case 'w': openWiFiPicker(); break;
        case 'h': mode = HELP; break;
        case 'k': pinText = webPin; mode = PIN_ENTRY; break;
        case 's':
          if (playingFrom == 1 && playingIndex >= 0)
            showToast(saveStation(chartPlaying[playingIndex]) ? "Saved to My stations" : "Couldn't save");
          break;
        default:
          if (k >= '1' && k <= '9' && (k - '1') < (int)stations.size()) play(0, k - '1');
      }
      break;
    case MY_LIST:
      if (k == '`') mode = PLAYER;
      else if (k == '\n') { play(0, cursor); mode = PLAYER; }
      else moveCursor(k, stations.size());
      break;
    case GENRE_LIST:
      if (k == '`') mode = PLAYER;
      else if (k == 'u') usOnly = !usOnly;
      else if (k == '\n') {
        genreCursor = cursor;
        chartTitle = niceGenre(GENRES[cursor]) + (cursor >= 2 && usOnly ? " (USA)" : "");
        drawBusy("Loading " + chartTitle + "...");
        logHeap("before chart");
        if (loadChart(cursor)) { mode = CHART; cursor = 0; }
        else showToast("Couldn't load the chart");
        logHeap("after chart");
      } else moveCursor(k, GENRE_COUNT);
      break;
    case CHART:
      if (k == '`') { mode = GENRE_LIST; cursor = genreCursor; }
      else if (k == '\n') { chartPlaying = charted; chartPlayingTitle = chartTitle; play(1, cursor); mode = PLAYER; }
      else if (k == 's') showToast(saveStation(charted[cursor]) ? "Saved to My stations" : "Couldn't save");
      else moveCursor(k, charted.size());
      break;
    case WIFI_LIST:
      if (k == '`' && connected) mode = PLAYER;
      else if (k == 'r') openWiFiPicker();
      else if (k == '\n' && !scanned.empty()) {
        if (scanned[cursor].open) connectChosen(scanned[cursor].ssid, "");
        else { passSsid = scanned[cursor].ssid; passText = ""; mode = WIFI_PASS; }
      } else moveCursor(k, scanned.size());
      break;
    case WIFI_PASS:
      // Every printable key is part of the password here; Tab cancels.
      if (k == '\t') mode = WIFI_LIST;
      else if (k == '\b') { if (passText.length()) passText.remove(passText.length() - 1); }
      else if (k == '\n') connectChosen(passSsid, passText);
      else if (k >= 32 && k < 127 && passText.length() < 63) passText += k;
      break;
    case PIN_ENTRY:
      if (k == '`' || k == '\t') mode = PLAYER;
      else if (k == '\b') { if (pinText.length()) pinText.remove(pinText.length() - 1); }
      else if (k == '\n') {
        // Only take the new PIN once it's stored, so a restart can't quietly drop it.
        bool stored = pinText.isEmpty() ? (!prefs.isKey("pin") || prefs.remove("pin"))
                                        : prefs.putString("pin", pinText) == pinText.length();
        if (stored) webPin = pinText;
        showToast(!stored ? "Couldn't save the PIN" : webPin.isEmpty() ? "Web remote: no PIN" : "Web remote PIN set");
        mode = PLAYER;
      } else if (k >= '0' && k <= '9' && pinText.length() < 8) pinText += k;
      break;
    case HELP:
      mode = PLAYER;
      break;
  }
}

static void handleKeys() {
  // The same keys also work over USB serial (newline = Enter), handy for testing.
  // Bounded: after Launcher starts us the USB port can claim bytes it never hands over.
  for (int n = 0; n < 16 && Serial.available() > 0; n++) {
    int r = Serial.read();
    if (r < 0) break;
    char k = (char)r;
    if (k == '\r') continue;
    if (k == 0x12) ESP.restart();  // Ctrl-R from the host: restart (back to Launcher's boot screen)
    if (k == 0x13) { dumpScreen(); continue; }  // Ctrl-S from the host: screenshot
    handleKey(k);
  }
  if (!M5Cardputer.Keyboard.isChange() || !M5Cardputer.Keyboard.isPressed()) return;
  auto st = M5Cardputer.Keyboard.keysState();
  if (st.tab) handleKey('\t');
  if (st.del) handleKey('\b');
  for (char k : st.word) handleKey(k);
  if (st.enter) handleKey('\n');
}

// ---------------------------------------------------------------- web remote

static void jsonStr(String& o, const String& s) {
  o += '"';
  for (char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", (unsigned)(uint8_t)c); o += b; }
    else o += c;
  }
  o += '"';
}

static void jsonNum(String& o, const char* key, int v) {
  char b[40];
  snprintf(b, sizeof(b), ",\"%s\":%d", key, v);
  o += b;
}

static void sendJson(int code, const String& body) { web.send(code, "application/json", body); }
static void sendError(int code, const char* msg) { web.send(code, "text/plain", msg); }

// Every /api call and the list download come from our own page: it adds an
// X-Radio header, which a page from anywhere else can't send here (so it can't
// change stations or reboot the radio), and the PIN, when one is set, as X-Pin.
// After 5 wrong PINs in a row, PINs are refused for 30 seconds.
static uint8_t pinFails = 0;
static uint32_t pinLockUntil = 0;

static bool webAllowed() {
  if (!web.hasHeader("X-Radio")) { sendError(403, "Use the radio's own page"); return false; }
  if (webPin.isEmpty()) return true;
  if (pinLockUntil && (int32_t)(millis() - pinLockUntil) < 0) {
    sendError(429, "Too many wrong PINs; wait half a minute");
    return false;
  }
  if (web.header("X-Pin") == webPin) { pinFails = 0; return true; }
  if (web.hasHeader("X-Pin") && web.header("X-Pin").length() && ++pinFails >= 5) {
    pinFails = 0;
    pinLockUntil = millis() + 30000;
  }
  sendError(401, "PIN needed");
  return false;
}

static void webState() {
  Station now;
  {
    std::lock_guard<std::mutex> lock(stationMx);
    now = nowPlaying;
  }
  char title[128], status[48], codec[8];
  getText(title, sizeof(title), nowTitle);
  getText(status, sizeof(status), statusText);
  getText(codec, sizeof(codec), codecText);
  String o;
  o.reserve(400);
  o += "{\"v\":\"" APP_VERSION "\",\"name\":";
  jsonStr(o, now.name);
  o += ",\"title\":";
  jsonStr(o, title);
  o += ",\"status\":";
  jsonStr(o, status);
  o += ",\"codec\":";
  jsonStr(o, codec);
  o += ",\"chart\":";
  jsonStr(o, playingFrom == 1 ? chartPlayingTitle : String());
  o += ",\"ssid\":";
  jsonStr(o, WiFi.SSID());
  jsonNum(o, "vol", (volume * 100 + 127) / 255);  // rounded, so a slider set to 98 reads back 98
  jsonNum(o, "bri", (brightness * 100 + 127) / 255);
  jsonNum(o, "rev", listRev);
  jsonNum(o, "bat", batteryPct);
  jsonNum(o, "from", playingFrom);
  jsonNum(o, "index", playingIndex);
  jsonNum(o, "count", (int)listOf(playingFrom).size());
  jsonNum(o, "buf", std::min(100, bufferPct.load()));
  jsonNum(o, "rssi", WiFi.RSSI());
  o += muted ? ",\"muted\":true" : ",\"muted\":false";
  o += screenOff ? ",\"screenOff\":true}" : ",\"screenOff\":false}";
  sendJson(200, o);
}

static void forgetNetwork(const String& ssid) {
  std::vector<Net> keep;
  int n = wifiPrefs.getInt("n", 0);
  for (int i = 0; i < n; i++) {
    String s = wifiPrefs.getString(("s" + String(i)).c_str());
    if (s != ssid) keep.push_back({s, wifiPrefs.getString(("p" + String(i)).c_str())});
  }
  for (size_t i = 0; i < keep.size(); i++) {
    wifiPrefs.putString(("s" + String(i)).c_str(), keep[i].ssid);
    wifiPrefs.putString(("p" + String(i)).c_str(), keep[i].pwd);
  }
  for (int i = keep.size(); i < n; i++) {
    wifiPrefs.remove(("s" + String(i)).c_str());
    wifiPrefs.remove(("p" + String(i)).c_str());
  }
  wifiPrefs.putInt("n", keep.size());
}

// The chart row the page means, checked by name: the chart may have changed
// on the radio since the page loaded it.
static int chartRow() {
  int i = web.arg("i").toInt();
  if (i < 0 || i >= (int)charted.size() || charted[i].name != web.arg("n")) return -1;
  return i;
}

static void webCmd() {
  if (!webAllowed()) return;
  String c = web.arg("c");
  int v = web.arg("v").toInt();
  if (c == "next" || c == "prev") {
    if (playingIndex < 0) play(0, 0);
    else play(playingFrom, playingIndex + (c == "next" ? 1 : -1));
  } else if (c == "play") {
    int i = web.arg("i").toInt();
    if (web.arg("rev").toInt() != (long)listRev) return sendError(409, "The list changed on the radio; it has been reloaded");
    if (i < 0 || i >= (int)stations.size()) return sendError(400, "No such station");
    play(0, i);
  } else if (c == "playchart") {
    int i = chartRow();
    if (i < 0) return sendError(409, "The chart changed on the radio; load it again");
    chartPlaying = charted;
    chartPlayingTitle = chartTitle;
    play(1, i);
  } else if (c == "save" || c == "savenow") {
    const Station* s = nullptr;
    if (c == "save") {
      int i = chartRow();
      if (i < 0) return sendError(409, "The chart changed on the radio; load it again");
      s = &charted[i];
    } else if (playingFrom == 1 && playingIndex >= 0 && playingIndex < (int)chartPlaying.size()) {
      s = &chartPlaying[playingIndex];
    }
    if (!s || !saveStation(*s)) return sendError(500, "Couldn't save (SD card missing or list full)");
    showToast("Saved to My stations");
  } else if (c == "vol") {
    volume = std::max(0, std::min(255, (v * 255 + 50) / 100));
    muted = false;
    applyVolume();
    prefs.putInt("vol", volume);
  } else if (c == "mute") {
    muted = !muted;
    applyVolume();
  } else if (c == "bri") {
    setBrightness((v * 255 + 50) / 100);
  } else if (c == "screen") {
    setScreenOff(v == 0);
  } else if (c == "reconnect") {
    if (playingIndex >= 0) play(playingFrom, playingIndex);
  } else if (c == "forget") {
    forgetNetwork(web.arg("s"));
  } else if (c == "reboot") {
    rebootAt = millis() + 800;  // after this reply has gone out
    if (!screenOff) drawBusy("Restarting...");
  } else {
    return sendError(400, "Unknown command");
  }
  webState();
}

static void webStations() {
  if (!webAllowed()) return;
  web.setContentLength(CONTENT_LENGTH_UNKNOWN);
  web.send(200, "application/json", "");
  String o = "{\"rev\":" + String(listRev) + ",\"list\":[";
  for (size_t i = 0; i < stations.size(); i++) {
    if (i) o += ',';
    o += '[';
    jsonStr(o, stations[i].name);
    o += ',';
    jsonStr(o, stations[i].url);
    o += ']';
    if (o.length() > 1000) { web.sendContent(o); o = ""; }
  }
  o += "]}";
  web.sendContent(o);
  web.sendContent("");
}

// My stations replaced from the page: the new file is written beside the old
// one first, and the old one is kept as station_list.txt.bak.
static void webSaveStations() {
  if (!webAllowed()) return;
  if (!sdReady) return sendError(500, "No SD card in the radio");
  // The page sends the list revision it edited: a list changed since (a station
  // saved on the radio or from another page) isn't overwritten.
  if (web.arg("rev").toInt() != (long)listRev) return sendError(409, "The list changed on the radio; it has been reloaded");
  std::vector<Station> list;
  {
    String body = web.arg("plain");
    if (body.length() > 16000) return sendError(413, "That list is too long");
    // Parsing needs about as much room again as the text itself.
    if (ESP.getMaxAllocHeap() < body.length() * 2 + 4096)
      return sendError(503, "The radio is short on memory right now; try again in a moment");
    int lines = 0;
    for (int at = 0; at < (int)body.length();) {
      int end = body.indexOf('\n', at);
      if (end < 0) end = body.length();
      int i = at;
      while (i < end && isspace((unsigned char)body[i])) i++;
      if (i < end && body[i] != '#') lines++;
      at = end + 1;
    }
    if (lines > (int)MAX_STATIONS) return sendError(413, "The list holds up to 100 stations");
    list = parseList(body);
    if ((int)list.size() != lines) return sendError(400, "Some lines aren't stations: each needs a name and an http link");
  }
  if (list.empty()) return sendError(400, "No stations in that list");
  File w = SD.open(NEW_FILE, FILE_WRITE);
  if (!w) return sendError(500, "Couldn't write the SD card");
  bool ok = writeAll(w, LIST_HEADER);
  for (auto& s : list) {
    s.name = fileName(s.name);
    if (s.name.isEmpty()) s.name = s.url;
    ok = ok && writeAll(w, s.name) && writeAll(w, ",") && writeAll(w, s.url) && writeAll(w, "\n");
  }
  w.close();
  if (ok) {  // read it back: what's on the card has to parse to the same list
    File r = SD.open(NEW_FILE);
    String back = r ? r.readString() : String();
    if (r) r.close();
    ok = parseList(back).size() == list.size();
  }
  if (!ok) { SD.remove(NEW_FILE); return sendError(500, "Couldn't write the SD card"); }
  SD.remove(BAK_FILE);
  if (!SD.rename(STATION_FILE, BAK_FILE) || !SD.rename(NEW_FILE, STATION_FILE)) {
    if (!SD.exists(STATION_FILE)) SD.rename(BAK_FILE, STATION_FILE);
    SD.remove(NEW_FILE);
    return sendError(500, "Couldn't replace the station list");
  }
  stations = std::move(list);
  listRev++;
  // Keep pointing at the station that's playing, wherever it moved.
  if (playingFrom == 0) {
    String url;
    {
      std::lock_guard<std::mutex> lock(stationMx);
      url = nowPlaying.url;
    }
    playingIndex = -1;
    for (size_t i = 0; i < stations.size(); i++)
      if (stations[i].url == url) { playingIndex = i; prefs.putInt("st", i); break; }
  }
  if (mode == MY_LIST) cursor = std::min<int>(cursor, stations.size() - 1);
  showToast("Station list updated");
  logf("[radio] web: %d stations saved\n", (int)stations.size());
  sendJson(200, "{\"count\":" + String((int)stations.size()) + ",\"rev\":" + String(listRev) + "}");
}

static void webGenres() {
  if (!webAllowed()) return;
  String o = "[";
  for (int i = 0; i < GENRE_COUNT; i++) {
    if (i) o += ',';
    jsonStr(o, niceGenre(GENRES[i]));
  }
  sendJson(200, o + "]");
}

static void sendChart() {
  if (mode == CHART) cursor = 0;
  String o = "{\"title\":";
  jsonStr(o, chartTitle);
  o += ",\"stations\":[";
  for (size_t i = 0; i < charted.size(); i++) {
    if (i) o += ',';
    jsonStr(o, charted[i].name);
  }
  sendJson(200, o + "]}");
}

static void webChart() {
  if (!webAllowed()) return;
  int g = web.arg("g").toInt();
  if (g < 0 || g >= GENRE_COUNT) return sendError(400, "No such genre");
  usOnly = web.arg("us") == "1";
  String title = niceGenre(GENRES[g]) + (g >= 2 && usOnly ? " (USA)" : "");
  if (!screenOff) drawBusy("Loading " + title + "...");
  logHeap("before web chart");
  bool ok = loadChart(g);
  logHeap("after web chart");
  if (!ok) return sendError(502, "Couldn't load the chart");
  chartTitle = title;
  genreCursor = g;
  sendChart();
}

// The 10 most played stations whose name matches the search. They become the
// chart, so the page plays and saves them just like a genre's.
static void webSearch() {
  if (!webAllowed()) return;
  String q = web.arg("q");
  q.trim();
  if (q.length() < 2 || q.length() > 40) return sendError(400, "Search for 2 to 40 letters");
  if (!screenOff) drawBusy("Searching " + q + "...");
  int n = fetchStations("name=" + urlEncode(q) + "&order=clickcount&reverse=true&hidebroken=true&limit=60", 10);
  logHeap("after web search");
  if (n < 0) return sendError(502, "Couldn't reach the station directory");
  if (n == 0) return sendError(404, "No stations found for that");
  chartTitle = "Search: " + q;
  sendChart();
}

static void webWiFi() {
  if (!webAllowed()) return;
  String o = "{\"ssid\":";
  jsonStr(o, WiFi.SSID());
  o += ",\"saved\":[";
  int n = wifiPrefs.getInt("n", 0);
  for (int i = 0; i < n; i++) {
    if (i) o += ',';
    jsonStr(o, wifiPrefs.getString(("s" + String(i)).c_str()));  // names only, never passwords
  }
  sendJson(200, o + "]}");
}

static void webDownload() {
  if (!webAllowed()) return;
  File f = sdReady ? SD.open(STATION_FILE) : File();
  if (!f) return sendError(404, "No station list on the SD card");
  web.sendHeader("Content-Disposition", "attachment; filename=station_list.txt");
  web.streamFile(f, "text/plain; charset=utf-8");
  f.close();
}

static void startWeb() {
  web.on("/", HTTP_GET, [] { web.send_P(200, "text/html; charset=utf-8", WEB_PAGE); });
  web.on("/api/state", HTTP_GET, [] { if (webAllowed()) webState(); });
  web.on("/api/cmd", HTTP_POST, webCmd);
  web.on("/api/stations", HTTP_GET, webStations);
  web.on("/api/stations", HTTP_POST, webSaveStations);
  web.on("/api/genres", HTTP_GET, webGenres);
  web.on("/api/chart", HTTP_GET, webChart);
  web.on("/api/search", HTTP_GET, webSearch);
  web.on("/api/wifi", HTTP_GET, webWiFi);
  web.on("/station_list.txt", HTTP_GET, webDownload);
  web.onNotFound([] { sendError(404, "Not found"); });
  static const char* headers[] = {"X-Radio", "X-Pin"};
  web.collectHeaders(headers, 2);
  web.begin();
  if (MDNS.begin("archyradio")) MDNS.addService("http", "tcp", 80);
  webOn = true;
  String ip = WiFi.localIP().toString();
  logf("[radio] web remote at http://%s/\n", ip.c_str());
  logHeap("web on");
  showToast("Remote: " + ip);
  toastUntil = millis() + 6000;
}

static void webLoop() {
  if (!webOn) {
    if (WiFi.status() == WL_CONNECTED) startWeb();
    return;
  }
  web.handleClient();
  if (rebootAt && (int32_t)(millis() - rebootAt) >= 0) ESP.restart();
}

// ---------------------------------------------------------------- setup/loop

void setup() {
  auto cfg = M5.config();
  M5Cardputer.begin(cfg, true);
  // Give a USB serial monitor a moment to attach so the start-up log isn't lost.
  for (uint32_t t = millis(); !Serial && millis() - t < 1500;) delay(10);
  {
    char b[48];
    snprintf(b, sizeof(b), "start " APP_VERSION " reset %d", (int)esp_reset_reason());
    step(b);
  }
  auto& d = M5Cardputer.Display;
  // Landscape. Newer M5GFX builds the Cardputer's turn into the panel, so
  // rotation 1 there comes out portrait; use whichever one is wide.
  d.setRotation(1);
  if (d.width() < d.height()) d.setRotation(0);
  d.fillScreen(TFT_BLACK);
  d.setFont(&fonts::efontCN_16);
  d.setCursor(0, 2);
  d.setTextColor(d.color565(0, 170, 160));
  d.println(" Archy Radio " APP_VERSION);

  // Big buffers first, while the heap is still in one piece.
  streamBuf = (uint8_t*)malloc(streamBufSize);
  codecSize = codecSizeFull;
  codecSpace = malloc(codecSize);
  if (!codecSpace) { codecSize = mp3CodecSize; codecSpace = malloc(codecSize); }  // MP3 only
  canvas.setColorDepth(4);
  bool canvasOk = canvas.createSprite(240, 135);
  if (!streamBuf || !codecSpace || !canvasOk) { bootLine("Out of memory"); for (;;) delay(1000); }
  canvas.setPaletteColor(BG, 8, 8, 10);         // near-black
  canvas.setPaletteColor(FG, 200, 200, 200);    // soft gray
  canvas.setPaletteColor(DIM, 130, 130, 130);   // dim gray
  canvas.setPaletteColor(TEAL, 0, 170, 160);
  canvas.setPaletteColor(SEL, 0, 90, 96);       // deep teal
  canvas.setPaletteColor(BRIGHT, 235, 235, 235);
  canvas.setPaletteColor(ALERT, 220, 80, 70);
  canvas.setPaletteColor(LINE, 40, 44, 48);

  step("buffers");
  auto spk = M5Cardputer.Speaker.config();
  spk.sample_rate = 48000;
  spk.task_pinned_core = APP_CPU_NUM;
  M5Cardputer.Speaker.config(spk);
  M5Cardputer.Speaker.begin();

  prefs.begin("archyradio", false);
  wifiPrefs.begin("archywifi", false);
  volume = prefs.getInt("vol", 128);
  webPin = prefs.isKey("pin") ? prefs.getString("pin", "") : String();  // no error log on a first start
  applyVolume();
  int startBrightness = d.getBrightness();  // what Launcher left it at, until [ or ] is pressed
  if (startBrightness < 16) startBrightness = 128;
  brightness = std::max(16, std::min(255, (int)prefs.getInt("bri", startBrightness)));
  d.setBrightness(brightness);
  readBattery();

  step("speaker");
  sdReady = mountSD();
  step(sdReady ? "sd ok" : "sd failed");
  bootLine(sdReady ? "SD card ok" : "No SD card: built-in stations");
  loadStations();
  bootLine(String(stations.size()) + " stations");

  step("stations");
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);  // modem sleep makes streams arrive in bursts
  WiFi.setAutoReconnect(true);

  step("wifi on");
  out.setup();
  xTaskCreatePinnedToCore(decodeTask, "decode", 10240, nullptr, 2, nullptr, PRO_CPU_NUM);
  logHeap("setup");
  logf("[radio] screen %dx%d rotation %d\n", (int)d.width(), (int)d.height(), (int)d.getRotation());

  if (autoConnect()) {
    int last = prefs.getInt("st", 0);
    if (!stations.empty()) play(0, last < (int)stations.size() ? last : 0);
  } else {
    openWiFiPicker();
  }
}

void loop() {
  static uint32_t lastBeat = 0, draws = 0;
  bool firstPass = screenSteps;
  if (screenSteps) { screenSteps = false; step("running"); }
  M5Cardputer.update();
  if (firstPass) esp_rom_printf("[radio] loop: update ok\n");
  handleKeys();
  if (firstPass) esp_rom_printf("[radio] loop: keys ok\n");
  webLoop();
  uint32_t now = millis();
  static uint32_t lastBattery = 0;
  if (now - lastBattery >= 10000) { lastBattery = now; readBattery(); }
  if (!screenOff && now - lastDraw >= 100) {
    lastDraw = now;
    scroll += 3;
    drawScreen();
    if (draws == 0) esp_rom_printf("[radio] loop: first draw ok\n");
    draws++;
  }
  if (now - lastBeat >= 5000) {
    lastBeat = now;
    esp_rom_printf("[radio] beat %u s mode=%d draws=%u heap=%u largest=%u wifi=%d bat=%d screen=%s\n",
                   (unsigned)(now / 1000), (int)mode, (unsigned)draws, (unsigned)ESP.getFreeHeap(),
                   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT), (int)WiFi.status(), batteryPct,
                   screenOff ? "off" : "on");
  }
  delay(5);
}
