// ArchyHttp.h
//
// One HTTP GET that follows redirects itself, including ones that switch
// between http and https (HTTPClient's own redirect handling can't change
// the transport). Certificates aren't checked: this only plays public radio.
#pragma once

#include <Arduino.h>
#include <HTTPClient.h>
#include <NetworkClient.h>
#include <NetworkClientSecure.h>

class ArchyHttp {
public:
  ArchyHttp() { tls.setInsecure(); }
  ~ArchyHttp() { end(); }

  // GET `url`; on success the body is ready on stream() and `url` holds the
  // final address. `icy` asks the server for ICY "now playing" metadata.
  bool get(String& url, bool icy = false, uint32_t timeoutMs = 6000) {
    end();
    static const char* hdr[] = {"icy-metaint", "Content-Type", "Location", "icy-name"};
    for (int hop = 0; hop < 6; hop++) {
      bool secure = url.startsWith("https://");
      NetworkClient& c = secure ? (NetworkClient&)tls : plain;
      http.setReuse(false);
      http.useHTTP10(true);  // no chunked transfer: the body is the raw bytes
      http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
      http.setTimeout(timeoutMs);
      http.setConnectTimeout(timeoutMs);
      http.setUserAgent("ArchyRadio/1.1");
      if (!http.begin(c, url)) return false;
      if (icy) http.addHeader("Icy-MetaData", "1");
      http.collectHeaders(hdr, 4);
      code = http.GET();
      if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
        String loc = http.header("Location");
        http.end();
        if (loc.isEmpty()) return false;
        url = resolve(url, loc);
        continue;
      }
      if (code != HTTP_CODE_OK) { http.end(); return false; }
      cur = &c;
      return true;
    }
    return false;
  }

  NetworkClient* stream() { return cur; }
  String header(const char* name) { return http.header(name); }
  int size() { return http.getSize(); }  // -1 when the server didn't say
  int status() const { return code; }
  void end() {
    cur = nullptr;
    http.end();
    plain.stop();
    tls.stop();
  }

  // Reads one line (without the line break). False at the end of the body.
  static bool readLine(NetworkClient* s, String& line, uint32_t timeoutMs = 4000) {
    line = "";
    uint32_t t = millis();
    for (;;) {
      if (s->available()) {
        char ch = s->read();
        if (ch == '\n') break;
        if (ch != '\r' && line.length() < 1024) line += ch;
        t = millis();
      } else if (!s->connected()) {
        return line.length() > 0;
      } else if (millis() - t > timeoutMs) {
        return line.length() > 0;
      } else {
        delay(2);
      }
    }
    return true;
  }

  // A link found inside a page or playlist, made absolute against `base`.
  static String resolve(const String& base, const String& ref) {
    if (ref.startsWith("http://") || ref.startsWith("https://")) return ref;
    int scheme = base.indexOf("//");
    if (ref.startsWith("//")) return base.substring(0, scheme) + ref;
    int pathStart = base.indexOf('/', scheme + 2);
    String origin = pathStart < 0 ? base : base.substring(0, pathStart);
    if (ref.startsWith("/")) return origin + ref;
    int q = base.indexOf('?');
    String path = q < 0 ? base : base.substring(0, q);
    int slash = path.lastIndexOf('/');
    if (slash < scheme + 2) return origin + "/" + ref;
    return path.substring(0, slash + 1) + ref;
  }

private:
  NetworkClient plain;
  NetworkClientSecure tls;
  HTTPClient http;
  NetworkClient* cur = nullptr;
  int code = 0;
};
