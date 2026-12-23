// Speech in, sound out, and the timeline the talking motion runs on. Protocol and reasons: firmware/TALKING.md.
//
// Three parties share this file's state:
//   the stream task   reads the sender's frames, writes audio into the ring and sentences into the queue;
//   the audio task    plays the ring through I2S and counts what it played (the clock);
//   voicePoll()       runs in the motion's tick, turns the clock into cues and retires played sentences.
// A spinlock guards the counters and the queue's indices; the bulk copies run outside it.
#include "voice.h"

#include <Arduino.h>
#include <WiFi.h>
#include <freertos/queue.h>

#include "driver/i2s_std.h"
#include "pins.h"

// ---------------------------------------------------------------- numbers
static const uint32_t RING_SAMPLES = 32768;          // 1.49 s at 22050 Hz, 64 kB: the sender stays this far ahead
static const uint32_t DMA_DESC = 4, DMA_FRAMES = 256;
static const uint32_t DMA_LAT = DMA_DESC * DMA_FRAMES;   // samples between "handed to I2S" and "heard": 46 ms
static const float LEAD_S = 0.22f;      // a phrase's gesture starts this long before its first sound (TALKING.md 1)
static const float PREROLL_S = 0.30f;   // silence put before an answer that starts from quiet, so the lead fits
static const float SETTLE_S = 0.9f;     // settle this long after the answer's last phrase
static const uint32_t UNDERRUN_END_MS = 3000;   // the sender went quiet mid-answer this long: call the answer over
static const uint32_t I2S_IDLE_MS = 2000;       // stop the I2S clock after this much quiet: the amp shuts down
static const int MAX_PHRASES = 24, MAX_ENV = 1500, QN = 8;   // per sentence: 24 phrases, 30 s of envelope
static const int ENV_HZ = 50;
static const uint32_t MAX_SAY = 4 + 8 * MAX_PHRASES + MAX_ENV;
static const uint64_t NO_END = UINT64_MAX;

struct Phrase { float t0, t1; int8_t swing, roll, gx, gy; };
struct Sentence {
  uint32_t seq;          // the sender's count of sentences on this connection, for its "play"/"done" events
  uint64_t start, end;   // timeline samples; end = NO_END while its audio is still arriving
  uint8_t n, fired;
  bool played;           // its "play" event went out
  uint16_t nEnv;
  Phrase ph[MAX_PHRASES];
  uint8_t env[MAX_ENV];
};

// ---------------------------------------------------------------- shared state
static int16_t ring[RING_SAMPLES];
static uint64_t wTotal = 0, rTotal = 0;   // samples ever written / ever handed to I2S
static Sentence sq[QN];
static uint32_t qHead = 0, qTail = 0;     // sq[qHead % QN .. qTail % QN) are live
static bool answerOpen = false;           // a sentence came and the sender has not ended the answer yet
static bool discardAudio = false;         // after a stop: drop audio until the next sentence
static volatile bool holdPlay = false, stopReq = false, toneReq = false, wakeReq = false, sleepReq = false;
static volatile bool connected = false;
static volatile uint16_t gainQ15 = 0;
static char peer[48] = "";
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static QueueHandle_t events;              // lines for the sender: "play 3", "done 3", "idle"
static i2s_chan_handle_t tx;
static volatile uint32_t lastWriteUs = 0;   // micros() of the audio task's last hand-over to I2S

#define LOCKED(stmt) do { portENTER_CRITICAL(&mux); stmt; portEXIT_CRITICAL(&mux); } while (0)

static uint64_t ringFill() { uint64_t f; LOCKED(f = wTotal - rTotal); return f; }

static void event(const char *fmt, uint32_t n = 0) {
  char line[24];
  snprintf(line, sizeof line, fmt, (unsigned)n);
  xQueueSend(events, line, 0);   // a full queue drops the line: the sender is not reading, nothing to tell it
}

// ---------------------------------------------------------------- the audio task
static volatile uint32_t underruns = 0, starvedMs = 0;   // diagnostics: gaps where the ring ran dry mid-sound

static void audioTask(void *) {
  static int16_t buf[DMA_FRAMES];
  bool on = false, starving = false;
  uint32_t starveAt = 0;
  uint32_t quietSince = millis();
  for (;;) {
    uint64_t r, avail;
    LOCKED(r = rTotal; avail = wTotal - rTotal);
    if (holdPlay || avail == 0) {   // the DMA plays zeros on its own (auto_clear)
      if (on && avail == 0 && !holdPlay && !starving) { starving = true; starveAt = millis(); }
      if (on && millis() - quietSince > I2S_IDLE_MS) { i2s_channel_disable(tx); on = false; }
      vTaskDelay(pdMS_TO_TICKS(2));
      continue;
    }
    if (starving) {   // the ring ran dry and refilled soon after: a gap in the middle of the sound
      uint32_t gap = millis() - starveAt;
      if (gap < 1500) { underruns++; starvedMs += gap; }
      starving = false;
    }
    if (!on) { i2s_channel_enable(tx); on = true; }
    uint32_t at = r % RING_SAMPLES;
    uint32_t n = min<uint64_t>(avail, min<uint32_t>(DMA_FRAMES, RING_SAMPLES - at));
    int32_t g = gainQ15;
    for (uint32_t i = 0; i < n; i++) buf[i] = (int16_t)((ring[at + i] * g) >> 15);
    size_t done = 0;
    i2s_channel_write(tx, buf, n * 2, &done, portMAX_DELAY);   // blocks while the DMA is full: paces this task
    LOCKED(if (rTotal == r) rTotal += n);   // a stop meanwhile moved rTotal on: leave it there
    lastWriteUs = micros();
    quietSince = millis();
  }
}

static void startI2s() {
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  cc.dma_desc_num = DMA_DESC;
  cc.dma_frame_num = DMA_FRAMES;
  cc.auto_clear = true;   // an empty DMA sends silence, not its last buffer over and over
  ESP_ERROR_CHECK(i2s_new_channel(&cc, &tx, nullptr));
  i2s_std_config_t sc = {};
  sc.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(VOICE_RATE);
  sc.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO);
  sc.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;   // the same sample in both slots: the amp's (L+R)/2 gets it whole
  sc.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  sc.gpio_cfg.bclk = (gpio_num_t)I2S_BCLK_PIN;
  sc.gpio_cfg.ws = (gpio_num_t)I2S_LRC_PIN;
  sc.gpio_cfg.dout = (gpio_num_t)I2S_DIN_PIN;
  sc.gpio_cfg.din = I2S_GPIO_UNUSED;
  ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx, &sc));
}

// ---------------------------------------------------------------- producing: sentences and audio
static uint32_t seqNext = 0;

// a new sentence: from quiet it gets the preroll first; then it starts where the audio written so far ends
static bool beginSentence(const uint8_t *p, uint32_t len) {
  Sentence s = {};
  if (len >= 4) {
    if (p[0] != 1) return false;   // protocol version
    s.n = p[1];
    s.nEnv = p[2] | p[3] << 8;
    if (s.n > MAX_PHRASES || s.nEnv > MAX_ENV || len != 4 + 8u * s.n + s.nEnv) return false;
    const uint8_t *q = p + 4;
    for (int i = 0; i < s.n; i++, q += 8) {
      s.ph[i].t0 = (q[0] | q[1] << 8) / 1000.0f;
      s.ph[i].t1 = (q[2] | q[3] << 8) / 1000.0f;
      s.ph[i].swing = (int8_t)q[4];
      s.ph[i].roll = (int8_t)q[5];
      s.ph[i].gx = (int8_t)q[6];
      s.ph[i].gy = (int8_t)q[7];
    }
    memcpy(s.env, q, s.nEnv);
  } else if (len) {
    return false;
  }
  if (ringFill() == 0) {   // from quiet: silence first, so the first gesture can lead its word
    uint32_t pre = PREROLL_S * VOICE_RATE;
    uint64_t w;
    LOCKED(w = wTotal);
    for (uint32_t i = 0; i < pre; i++) ring[(w + i) % RING_SAMPLES] = 0;
    LOCKED(wTotal += pre);
  }
  s.seq = seqNext++;
  s.end = NO_END;
  portENTER_CRITICAL(&mux);
  if (qTail != qHead) sq[(qTail - 1) % QN].end = wTotal;   // the one before is complete
  s.start = wTotal;
  sq[qTail % QN] = s;   // a struct copy inside the lock: about 1.7 kB, a few microseconds
  qTail++;
  answerOpen = true;
  discardAudio = false;
  portEXIT_CRITICAL(&mux);
  return true;
}

static void endAnswer() {
  LOCKED(if (qTail != qHead && sq[(qTail - 1) % QN].end == NO_END) sq[(qTail - 1) % QN].end = wTotal;
         answerOpen = false);
}

// up to n samples into the ring; returns how many fitted
static uint32_t putAudio(const int16_t *x, uint32_t n) {
  uint64_t w, fill;
  bool drop;
  LOCKED(w = wTotal; fill = wTotal - rTotal; drop = discardAudio || qTail == qHead);
  if (drop) return n;   // no sentence to hold it (or a stop): swallow
  n = min<uint64_t>(n, RING_SAMPLES - fill);
  for (uint32_t i = 0; i < n; i++) ring[(w + i) % RING_SAMPLES] = x[i];
  LOCKED(if (wTotal == w) wTotal += n);
  return n;
}

static bool queueFull() { bool f; LOCKED(f = qTail - qHead >= QN); return f; }

// the speaker test: 0.8 s of 440 Hz with soft ends, as a sentence with no gestures.
// Integer only: the C3 has no FPU, and a sinf per sample fell behind the I2S (51 gaps in one 0.8 s beep).
static void playTone() {
  static int16_t sine[256];   // one period, amplitude 12000
  if (!sine[64]) for (int i = 0; i < 256; i++) sine[i] = (int16_t)(12000 * sinf(2 * PI * i / 256));
  if (!beginSentence(nullptr, 0)) return;
  const uint32_t n = VOICE_RATE * 8 / 10, ramp = VOICE_RATE / 50;
  const uint32_t step = (uint32_t)(440ull * (1ull << 32) / VOICE_RATE);   // phase per sample, of 2^32
  uint32_t phase = 0;
  int16_t chunk[256];
  for (uint32_t i = 0; i < n;) {
    uint32_t k = min<uint32_t>(256, n - i);
    for (uint32_t m = 0; m < k; m++, phase += step) {
      uint32_t t = i + m;
      int32_t env = min(ramp, min(t, n - t));   // 0..ramp
      chunk[m] = (int16_t)(sine[phase >> 24] * env / (int32_t)ramp);
    }
    uint32_t put = 0;
    while (put < k) {
      put += putAudio(chunk + put, k - put);
      if (put < k) vTaskDelay(pdMS_TO_TICKS(10));
    }
    i += k;
  }
  endAnswer();
}

// ---------------------------------------------------------------- the stream task
// Frames: 1 byte type, 4 bytes little-endian payload length, the payload. See TALKING.md, "The voice port".
static void streamTask(void *) {
  static WiFiServer srv(VOICE_PORT);
  static uint8_t say[MAX_SAY];
  WiFiClient cl;
  uint8_t hdr[5];
  uint32_t hdrGot = 0, left = 0, sayGot = 0;
  int carry = -1;   // an odd byte of audio waiting for its other half
  srv.begin();
  srv.setNoDelay(true);
  for (;;) {
    if (srv.hasClient()) {   // a new sender takes over from the old one
      if (cl) { cl.stop(); endAnswer(); }
      cl = srv.accept();
      cl.setNoDelay(true);
      hdrGot = left = sayGot = 0;
      carry = -1;
      seqNext = 0;
      xQueueReset(events);
      snprintf(peer, sizeof peer, "%s", cl.remoteIP().toString().c_str());
      connected = true;
      char hello[48];
      snprintf(hello, sizeof hello, "glados voice 1 rate=%u\n", (unsigned)VOICE_RATE);
      cl.print(hello);
      Serial.printf("voice: sender %s\n", peer);
    }
    if (connected && !cl.connected()) {
      cl.stop();
      connected = false;
      peer[0] = 0;
      endAnswer();   // a closed connection ends the answer
      Serial.println("voice: sender gone");
    }
    if (!connected) {
      if (toneReq) { toneReq = false; playTone(); }
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    char line[24];
    while (xQueueReceive(events, line, 0) == pdTRUE) cl.print(line);

    bool progress = false;
    if (hdrGot < 5) {
      int k = cl.read(hdr + hdrGot, 5 - hdrGot);
      if (k > 0) {
        hdrGot += k;
        progress = true;
        if (hdrGot == 5) { left = hdr[1] | hdr[2] << 8 | hdr[3] << 16 | (uint32_t)hdr[4] << 24; sayGot = 0; }
      }
    }
    if (hdrGot == 5) {
      char type = hdr[0];
      bool done = false;
      if (type == 'A') {   // audio: as much as the ring takes now; the rest waits in TCP (backpressure)
        int16_t s[256];
        uint8_t *b = (uint8_t *)s;
        uint32_t have = 0;
        if (carry >= 0) { b[0] = carry; have = 1; }
        uint32_t want = min<uint32_t>(left, sizeof s - have);
        uint64_t fill = ringFill();
        uint32_t room = (RING_SAMPLES - fill) * 2;
        if (room >= sizeof s || discardAudio) {
          int k = want ? cl.read(b + have, want) : 0;
          if (k > 0) {
            left -= k;
            have += k;
            progress = true;
            uint32_t n = have / 2;
            carry = (have & 1) ? b[have - 1] : -1;
            uint32_t put = 0;
            while (put < n) {   // room was checked: this fits
              put += putAudio(s + put, n - put);
              if (put < n) vTaskDelay(1);
            }
          }
        }
        done = left == 0;
      } else if (type == 'S') {   // a sentence's gestures and envelope; its audio follows in A frames
        if (left > MAX_SAY) {
          Serial.println("voice: sentence header too big, closing");
          cl.stop();
          continue;
        }
        if (sayGot < left) {
          int k = cl.read(say + sayGot, left - sayGot);
          if (k > 0) { sayGot += k; progress = true; }
        }
        if (sayGot == left && !queueFull()) {
          if (!beginSentence(say, left)) {
            Serial.println("voice: bad sentence header, closing");
            cl.stop();
            continue;
          }
          carry = -1;
          done = true;
        }
      } else {   // control frames carry no payload; skip one if the sender sent it anyway
        if (left) {
          uint8_t junk[64];
          int k = cl.read(junk, min<uint32_t>(left, sizeof junk));
          if (k > 0) { left -= k; progress = true; }
        }
        if (!left) {
          done = true;
          if (type == 'E') endAnswer();
          else if (type == 'X') voiceStop();
          else if (type == 'W') wakeReq = true;
          else if (type == 'Z') sleepReq = true;
        }
      }
      if (done) hdrGot = 0;
    }
    if (!progress) vTaskDelay(pdMS_TO_TICKS(2));
  }
}

// ---------------------------------------------------------------- the clock and the cues
// Timeline samples heard so far: those handed to I2S, less what still waits in the DMA. Once the ring runs dry the
// DMA plays its last samples out (and then zeros), so the lag shrinks to nothing.
static int64_t clockNow() {
  uint64_t r, fill;
  LOCKED(r = rTotal; fill = wTotal - rTotal);
  int64_t lag = DMA_LAT;
  if (fill == 0) lag = max<int64_t>(0, DMA_LAT - (int64_t)((micros() - lastWriteUs) * (uint64_t)VOICE_RATE / 1000000));
  return (int64_t)r - lag;
}

void voicePoll(VoiceCues &c) {
  static int64_t lastPhraseEnd = 0;   // timeline sample where the latest fired phrase ends
  static bool settled = true, idleSent = true;
  static uint32_t quietMs = 0;        // millis() when the ring ran dry, 0 while it plays
  static int64_t quietClock = 0;
  c = VoiceCues();
  if (stopReq) {   // voiceStop() already emptied the queue
    stopReq = false;
    c.settle = true;
    settled = true;
  }
  int64_t P = clockNow();
  int64_t lead = LEAD_S * VOICE_RATE;
  bool open, drained;
  uint32_t head, tail;
  uint64_t r;
  LOCKED(open = answerOpen; drained = wTotal == rTotal; r = rTotal; head = qHead; tail = qTail);
  if (open) idleSent = false;
  for (uint32_t i = head; i != tail; i++) {
    Sentence &s = sq[i % QN];   // the producer only appends and sets end: reading the live ones is safe
    int64_t start = s.start;
    if (!s.played && P >= start) { s.played = true; event("play %u\n", s.seq); }
    while (s.fired < s.n && P + lead >= start + (int64_t)(s.ph[s.fired].t0 * VOICE_RATE)) {
      const Phrase &p = s.ph[s.fired++];
      c.target = true;   // several due in one tick: the last one wins
      c.swing = p.swing; c.roll = p.roll; c.gx = p.gx; c.gy = p.gy;
      lastPhraseEnd = start + (int64_t)(p.t1 * VOICE_RATE);
      settled = false;
    }
    uint64_t end;
    LOCKED(end = s.end);
    if (P >= start && (end == NO_END || P < (int64_t)end) && s.nEnv) {
      float f = (P - start) * (float)ENV_HZ / VOICE_RATE;
      int k = (int)f;
      if (k + 1 < s.nEnv) c.syl = (s.env[k] + (s.env[k + 1] - s.env[k]) * (f - k)) / 255.0f;
      else if (k < s.nEnv) c.syl = s.env[k] / 255.0f;
    }
  }
  for (;;) {   // retire the sentences that have played out
    bool retire = false;
    uint32_t seq = 0;
    LOCKED(if (qHead != qTail) {
      Sentence &s = sq[qHead % QN];
      if (s.end != NO_END && P >= (int64_t)s.end && s.fired == s.n) { retire = true; seq = s.seq; qHead++; }
    });
    if (!retire) break;
    event("done %u\n", seq);
  }
  if (!drained) quietMs = 0;
  else if (!quietMs) { quietMs = millis() | 1; quietClock = P; }
  // the sender went quiet mid-answer: after a while call the answer over
  if (open && quietMs && millis() - quietMs > UNDERRUN_END_MS) { endAnswer(); open = false; }
  if (!open && quietMs) {
    if (!idleSent && P >= (int64_t)r) { idleSent = true; event("idle\n"); }   // the last sample is heard
    // settle SETTLE_S after the answer's last phrase, on the wall clock (the audio clock stops when the ring is dry)
    float wait = (lastPhraseEnd + SETTLE_S * VOICE_RATE - quietClock) / (float)VOICE_RATE;
    if (!settled && millis() - quietMs >= max(0.0f, wait) * 1000) { c.settle = true; settled = true; }
  }
  c.pending = open || !drained;
  if (wakeReq) { wakeReq = false; c.wake = true; }
  if (sleepReq) { sleepReq = false; c.sleep = true; }
}

// ---------------------------------------------------------------- the rest of the interface
void voiceBegin() {
  events = xQueueCreate(16, 24);
  startI2s();
  xTaskCreate(audioTask, "audio", 3072, nullptr, 5, nullptr);
  xTaskCreate(streamTask, "voice", 6144, nullptr, 2, nullptr);
}

void voiceHold(bool hold) { holdPlay = hold; }

void voiceStop() {
  LOCKED(rTotal = wTotal; qHead = qTail; answerOpen = false; discardAudio = true);
  stopReq = true;
}

bool voiceTestTone() {
  if (connected) return false;
  toneReq = true;
  return true;
}

void voiceSetVolume(uint8_t pct) {
  float v = min<uint8_t>(pct, 100) / 100.0f;
  gainQ15 = (uint16_t)(v * v * 32767);   // squared: the slider feels even to the ear
}

bool voiceConnected() { return connected; }
bool voiceSpeaking() { return ringFill() > 0; }
uint32_t voiceUnderruns() { return underruns; }
uint32_t voiceStarvedMs() { return starvedMs; }
const char *voicePeer() { return peer; }
