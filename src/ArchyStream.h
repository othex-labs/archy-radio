// ArchyStream.h
//
// An ESP8266Audio source for internet radio (Shoutcast/Icecast). Compared
// with the library's AudioFileSourceICYStream it also handles https,
// redirects that switch between http and https, and .m3u/.pls playlist
// links, and it reports the stream's content type so the caller can pick
// the MP3 or AAC decoder. "Now playing" titles (ICY StreamTitle) go to the
// metadata callback. HLS (.m3u8) links are played by ArchyHls instead.
#pragma once

#include <Arduino.h>
#include <AudioFileSource.h>
#include "ArchyHttp.h"

class ArchyStream : public AudioFileSource {
public:
  ~ArchyStream() override { close(); }

  bool open(const char* url) override {
    close();
    needsHls = false;
    String u = url;
    for (int hop = 0; hop < 4; hop++) {
      if (isHlsUrl(u)) { hlsUrl = u; needsHls = true; return false; }
      if (!net.get(u, true)) return false;
      type = net.header("Content-Type");
      type.toLowerCase();
      if (isPlaylist(u, type)) {
        bool hls = false;
        String next = firstUrlIn(net.stream(), &hls);
        net.end();
        if (hls) { hlsUrl = u; needsHls = true; return false; }
        if (next.isEmpty()) return false;
        u = ArchyHttp::resolve(u, next);
        continue;
      }
      metaInt = net.header("icy-metaint").toInt();
      untilMeta = metaInt;
      stream = net.stream();
      finalUrl = u;
      return true;
    }
    return false;
  }

  uint32_t read(void* data, uint32_t len) override { return readInternal((uint8_t*)data, len, false); }
  uint32_t readNonBlock(void* data, uint32_t len) override { return readInternal((uint8_t*)data, len, true); }
  bool seek(int32_t, int) override { return false; }
  bool close() override {
    stream = nullptr;
    net.end();
    return true;
  }
  bool isOpen() override { return stream && stream->connected(); }
  uint32_t getSize() override { return 0; }
  uint32_t getPos() override { return pos; }

  const String& contentType() const { return type; }
  const String& url() const { return finalUrl; }
  // open() failed because the link is HLS: play hlsUrl with ArchyHls.
  bool needsHls = false;
  String hlsUrl;

  // HLS links end in .m3u8.
  static bool isHlsUrl(const String& url) {
    String p = url;
    p.toLowerCase();
    int q = p.indexOf('?');
    if (q >= 0) p = p.substring(0, q);
    return p.endsWith(".m3u8");
  }

private:
  static bool isPlaylist(const String& url, const String& type) {
    if (type.indexOf("mpegurl") >= 0 || type.indexOf("scpls") >= 0 || type.indexOf("x-pls") >= 0) return true;
    if (type.startsWith("audio/mpeg") || type.indexOf("aac") >= 0) return false;
    String p = url;
    p.toLowerCase();
    int q = p.indexOf('?');
    if (q >= 0) p = p.substring(0, q);
    return p.endsWith(".m3u") || p.endsWith(".pls");
  }

  // First link in a small playlist body (m3u lines or pls FileN=).
  static String firstUrlIn(NetworkClient* c, bool* hls) {
    String line;
    for (int n = 0; n < 200 && ArchyHttp::readLine(c, line); n++) {
      line.trim();
      if (line.startsWith("#EXT-X-")) { *hls = true; return String(); }
      if (line.isEmpty() || line[0] == '#' || line[0] == '[') continue;
      int h = line.indexOf("http");
      if (h >= 0) return line.substring(h);
      if (line.indexOf('=') < 0) return line;  // relative link in an m3u
    }
    return String();
  }

  // Wait until n bytes are there or the time runs out.
  bool waitFor(int n, uint32_t ms) {
    uint32_t t = millis();
    while (stream->available() < n) {
      if (!stream->connected() || millis() - t >= ms) return false;
      delay(1);
    }
    return true;
  }

  // Reads one metadata block (length byte already taken) and reports StreamTitle.
  void readMeta(int size) {
    char buf[256];
    int kept = 0;
    while (size > 0) {
      if (!waitFor(1, 2000)) return;
      if (kept < (int)sizeof(buf) - 1) {
        int n = stream->read((uint8_t*)buf + kept, std::min(size, (int)sizeof(buf) - 1 - kept));
        if (n <= 0) return;
        size -= n;
        kept += n;
      } else {  // the title comes first; drop the rest
        uint8_t drop[64];
        int d = stream->read(drop, std::min(size, (int)sizeof(drop)));
        if (d <= 0) return;
        size -= d;
      }
    }
    buf[kept] = 0;
    char* p = strstr(buf, "StreamTitle=");
    if (!p) return;
    p += 12;
    char quote = (*p == '\'' || *p == '"') ? *p++ : 0;
    char* end = nullptr;
    if (quote) {
      char closing[3] = {quote, ';', 0};
      end = strstr(p, closing);
    }
    if (!end) end = strchr(p, ';');
    if (end) *end = 0;
    cb.md("StreamTitle", false, p);
  }

  uint32_t readInternal(uint8_t* data, uint32_t len, bool nonBlock) {
    if (!stream) return 0;
    if (!nonBlock) waitFor(1, 500);
    uint32_t got = 0;
    while (got < len) {
      int avail = stream->available();
      if (avail <= 0) break;
      if (metaInt > 0 && untilMeta == 0) {
        uint8_t m = stream->read();
        if (m) readMeta(m * 16);
        untilMeta = metaInt;
        continue;
      }
      uint32_t want = len - got;
      if ((uint32_t)avail < want) want = avail;
      if (metaInt > 0 && (uint32_t)untilMeta < want) want = untilMeta;
      int n = stream->read(data + got, want);
      if (n <= 0) break;
      got += n;
      pos += n;
      if (metaInt > 0) untilMeta -= n;
    }
    return got;
  }

  ArchyHttp net;
  NetworkClient* stream = nullptr;
  String type, finalUrl;
  int metaInt = 0, untilMeta = 0;
  uint32_t pos = 0;
};
