// ArchyHls.h
//
// Plays HLS radio (.m3u8): the kind BBC, Al Jazeera and many newer stations
// use. A background task reads the playlist, downloads the audio segments
// one after another and pulls the audio out of them: MPEG-TS segments are
// demuxed to their AAC (ADTS) or MP3 frames, plain .aac/.mp3 segments pass
// through (their ID3 tag skipped). The audio lands in a ring buffer that the
// decoder reads from, so slow segment downloads never stall decoding.
#pragma once

#include <Arduino.h>
#include <AudioFileSource.h>
#include <freertos/stream_buffer.h>
#include <atomic>
#include <deque>
#include "ArchyHttp.h"

class ArchyHls : public AudioFileSource {
public:
  // `ring` (ringSize bytes) is the buffer the audio waits in; the caller owns it.
  ArchyHls(uint8_t* ring, size_t ringSize) {
    sb = xStreamBufferCreateStatic(ringSize - 1, 1, ring, &sbStruct);
  }
  ~ArchyHls() override { close(); }

  bool open(const char* url) override {
    close();
    String u = url;
    // A master playlist lists variants; take the first (they're all audio here).
    for (int depth = 0; depth < 3; depth++) {
      if (!net.get(u)) return false;
      String line, variant;
      bool nextIsVariant = false, media = false;
      while (ArchyHttp::readLine(net.stream(), line)) {
        line.trim();
        if (line.startsWith("#EXT-X-STREAM-INF")) { nextIsVariant = true; continue; }
        if (line.startsWith("#EXTINF") || line.startsWith("#EXT-X-TARGETDURATION")) media = true;
        if (nextIsVariant && line.length() && line[0] != '#') { variant = line; break; }
      }
      net.end();
      if (variant.length()) { u = ArchyHttp::resolve(u, variant); continue; }
      if (!media) return false;
      mediaUrl = u;
      stopReq = false;
      done = false;
      xTaskCreatePinnedToCore(taskMain, "hls", 8192, this, 1, nullptr, PRO_CPU_NUM);
      return true;
    }
    return false;
  }

  uint32_t read(void* data, uint32_t len) override { return take(data, len, 1000); }
  uint32_t readNonBlock(void* data, uint32_t len) override { return take(data, len, 0); }
  bool seek(int32_t, int) override { return false; }
  bool close() override {
    if (!done) {
      stopReq = true;
      while (!done) delay(5);  // the task's network timeouts bound this wait
    }
    xStreamBufferReset(sb);
    return true;
  }
  bool isOpen() override { return !done || xStreamBufferBytesAvailable(sb) > 0; }
  uint32_t getSize() override { return 0; }
  uint32_t getPos() override { return pos; }

  uint32_t fillLevel() { return xStreamBufferBytesAvailable(sb); }
  // "audio/aac" or "audio/mpeg" once the first audio has arrived.
  String contentType() const { return codec == 1 ? "audio/aac" : codec == 2 ? "audio/mpeg" : ""; }
  const String& url() const { return mediaUrl; }

private:
  struct Seg { uint32_t seq; String url; };

  uint32_t take(void* data, uint32_t len, uint32_t waitMs) {
    size_t n = xStreamBufferReceive(sb, data, len, pdMS_TO_TICKS(waitMs));
    pos += n;
    return n;
  }

  static void taskMain(void* self) {
    ((ArchyHls*)self)->run();
    vTaskDelete(nullptr);
  }

  void run() {
    std::deque<Seg> queue;
    bool first = true;
    int failures = 0;
    while (!stopReq && failures < 6) {
      if (queue.empty()) {
        if (!loadMedia(queue, first)) { failures++; pause(2000); continue; }
        first = false;
        if (queue.empty()) { pause(std::min<uint32_t>(targetSec * 500, 3000)); continue; }
      }
      Seg s = queue.front();
      queue.pop_front();
      if (fetchSegment(s.url)) failures = 0;
      else failures++;
    }
    net.end();
    done = true;
  }

  void pause(uint32_t ms) {
    for (uint32_t t = 0; t < ms && !stopReq; t += 50) delay(50);
  }

  // Reads the media playlist and queues the segments not played yet.
  bool loadMedia(std::deque<Seg>& queue, bool first) {
    String u = mediaUrl;
    if (!net.get(u, false, 4000)) return false;
    std::deque<Seg> recent;
    uint32_t seq = 0;
    String line;
    while (ArchyHttp::readLine(net.stream(), line)) {
      line.trim();
      if (line.isEmpty()) continue;
      if (line.startsWith("#EXT-X-MEDIA-SEQUENCE:")) seq = line.substring(22).toInt();
      else if (line.startsWith("#EXT-X-TARGETDURATION:")) targetSec = std::max(1L, line.substring(22).toInt());
      else if (line[0] != '#') {
        recent.push_back({seq++, ArchyHttp::resolve(u, line)});
        if (recent.size() > 10) recent.pop_front();
      }
    }
    net.end();
    if (recent.empty()) return false;
    // Start three segments back from live; later, only what's new. If we fell
    // behind the playlist window, pick up at its start.
    size_t from = first ? (recent.size() > 3 ? recent.size() - 3 : 0) : 0;
    for (size_t i = from; i < recent.size(); i++)
      if (first || recent[i].seq >= nextSeq || nextSeq > recent.back().seq + 1) queue.push_back(recent[i]);
    nextSeq = recent.back().seq + 1;
    return true;
  }

  bool fetchSegment(const String& url) {
    String u = url;
    if (!net.get(u, false, 4000)) return false;
    NetworkClient* s = net.stream();
    int remaining = net.size();
    pktLen = 0;
    mode = 0;  // 0 = not known yet, 1 = MPEG-TS, 2 = plain audio
    skip = 0;
    uint32_t idle = millis();
    while (!stopReq && remaining != 0) {
      int avail = s->available();
      if (avail <= 0) {
        if (!s->connected() || millis() - idle > 4000) break;
        delay(2);
        continue;
      }
      idle = millis();
      int want = std::min<int>(avail, sizeof(chunk));
      if (remaining > 0) want = std::min(want, remaining);
      int n = s->read(chunk, want);
      if (n <= 0) break;
      if (remaining > 0) remaining -= n;
      feed(chunk, n);
    }
    net.end();
    return remaining <= 0 || remaining == -1;
  }

  void feed(const uint8_t* p, int n) {
    if (mode == 0) {
      if (p[0] == 0x47) mode = 1;
      else {
        mode = 2;
        if (n >= 10 && p[0] == 'I' && p[1] == 'D' && p[2] == '3')  // skip the ID3 timestamp tag
          skip = 10 + ((p[6] & 0x7F) << 21 | (p[7] & 0x7F) << 14 | (p[8] & 0x7F) << 7 | (p[9] & 0x7F));
      }
    }
    if (mode == 2) {
      int s = std::min(skip, n);
      skip -= s;
      if (n > s) emit(p + s, n - s);
      return;
    }
    while (n > 0) {
      int c = std::min(188 - pktLen, n);
      memcpy(pkt + pktLen, p, c);
      pktLen += c;
      p += c;
      n -= c;
      if (pktLen == 188) { packet(); pktLen = 0; }
    }
  }

  // One 188-byte MPEG-TS packet: pass on the payload of the audio stream.
  void packet() {
    if (pkt[0] != 0x47) return;
    bool start = pkt[1] & 0x40;
    int pid = ((pkt[1] & 0x1F) << 8) | pkt[2];
    int afc = (pkt[3] >> 4) & 3;
    int off = 4;
    if (afc & 2) off += 1 + pkt[4];
    if (!(afc & 1) || off >= 188) return;
    uint8_t* p = pkt + off;
    int n = 188 - off;
    if (start) {
      // A new PES packet: audio streams have ids 0xC0-0xDF.
      if (n < 9 || p[0] != 0 || p[1] != 0 || p[2] != 1) return;
      if (audioPid < 0 && p[3] >= 0xC0 && p[3] <= 0xDF) audioPid = pid;
      if (pid != audioPid) return;
      int h = 9 + p[8];
      if (h < n) emit(p + h, n - h);
    } else if (pid == audioPid) {
      emit(p, n);
    }
  }

  void emit(const uint8_t* p, int n) {
    if (codec == 0) {
      for (int i = 0; i + 1 < n; i++)
        if (p[i] == 0xFF && (p[i + 1] & 0xE0) == 0xE0) {
          codec = ((p[i + 1] & 0x06) == 0) ? 1 : 2;  // layer bits 00 = ADTS AAC
          break;
        }
    }
    while (n > 0 && !stopReq) {
      size_t sent = xStreamBufferSend(sb, p, n, pdMS_TO_TICKS(100));
      p += sent;
      n -= sent;
    }
  }

  ArchyHttp net;
  StreamBufferHandle_t sb;
  StaticStreamBuffer_t sbStruct;
  String mediaUrl;
  std::atomic<bool> stopReq{false};
  std::atomic<bool> done{true};
  std::atomic<int> codec{0};
  uint32_t nextSeq = 0;
  long targetSec = 6;
  uint32_t pos = 0;
  uint8_t chunk[1504];
  uint8_t pkt[188];
  int pktLen = 0, mode = 0, skip = 0, audioPid = -1;
};
