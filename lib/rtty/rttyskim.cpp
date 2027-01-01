// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// rttyskim: the streaming RTTY decoder behind WS-MAP's RTTY-wide, one process
// per slice - jttyskim's twin (lib/jtty/jttyskim.cpp, same stdin/stdout
// contract, so JttyWide drives either). Reads continuous 12 kHz int16 mono
// audio on stdin, runs lib/rtty's RttyMultiDemod (45.45 Bd, 170 Hz: a
// demodulator on every mark/space pair it finds in the slice) and prints each
// message update as one line:
//
//   UPD <id> <tone Hz> <tsync s> <eom 0|1> <snr dB> <text>
//
// tone is the LOWER tone (space; audio Hz in the slice, which rises with RF):
// the RTTY frequency of the whole suite, as WS's Rx/Tx and the left goal post
// of every mode (2026-10-25; it was the mark tone). tsync is the start of the message in
// seconds from the first sample, eom = 1 once the message is complete (no
// new text for idleS seconds). Text runs on one line: CR/LF become spaces.
// READY is printed at start. Unlike jttyskim there is no buffer to restart,
// so there is no WRAP.

#include "rtty_multi_demod.hpp"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifdef _OPENMP
#include <omp.h>
#endif
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {
constexpr int RATE = 12000;
constexpr int CHUNK = RATE / 10;      // 0.1 s per read
constexpr int MIN_CHARS = 3;          // one or two characters are mostly noise

constexpr long long JUNK_WINDOW = 300LL * RATE;   // junk messages counted over 5 minutes
constexpr int JUNK_LIMIT = 3;                     // this many there, nothing plausible: exclude
constexpr long long EXCLUDE_FOR = 600LL * RATE;   // for 10 minutes

struct Message
{
  long long id = 0;
  int generation = -1;                // RttyMultiDemod::generation the text came from
  long long startSample = 0;
  long long lastTextSample = 0;
  double centerHz = 0.0;              // where the modem sits (the demodulator's frequency)
  double toneHz = 0.0;   // the lower tone
  double snr = 0.0;
  std::string text;
  bool active = false;
  bool shown = false;                 // an update went out: the final one must too
};

// A spot that yields only junk: a steady non-RTTY signal with two lines one
// shift apart (data modes, a carrier pair), whose idle bits the modem reads as
// letter soup ("VIOOOOVV", "OVVVV" at 14.0806, 2026-10-22).
struct JunkSpot
{
  double centerHz = 0.0;
  int count = 0;
  long long lastSample = 0;
  long long excludedUntil = 0;
};

std::string oneLine(std::string s)
{
  for (char& c : s) if (c == '\r' || c == '\n' || c == '\t') c = ' ';
  std::string out;
  for (char c : s) if (!(c == ' ' && !out.empty() && out.back() == ' ')) out += c;   // squeeze blanks
  while (!out.empty() && out.front() == ' ') out.erase(out.begin());
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

// What RTTY traffic carries, and letter soup does not: a callsign-like token
// (letters and a digit), a number of two or more digits (RST, serial, zone),
// 5NN, or one of the usual words. Used only to recognise a junk spot (see
// below): a weak real station gets one of these through now and then.
bool plausible(std::string const& text)
{
  static char const* const words[] = {
    "CQ", "TEST", "DE", "TU", "QRZ", "AGN", "PSE", "QSL", "TNX", "TKS", "NR", "BK", "KN", "SK",
    "73", "5NN", "RR", "RRR", "QRL", "UR", "RST", "NAME", "QTH", "CFM", "CONTEST", "WPX", "RU",
    "DX", "QSY", "NIL", "OK", "HW", "CPY", "FB", "GL", "GM", "GA", "GE",
    "QRV", "QTC", "QSO", "QRT", "QRP", "QRM", "QRN", "QSB", "WAE"};   // "R U QRV" (WAE 2026-11-15)
  std::string tok;
  auto check = [] (std::string const& t) {
    if (t.empty()) return false;
    for (char const* w : words) if (t == w) return true;
    int letters = 0, digits = 0, other = 0;
    for (char c : t) {
      if (c >= 'A' && c <= 'Z') ++letters;
      else if (c >= '0' && c <= '9') ++digits;
      else if (c != '/') ++other;
    }
    if (other) return false;
    if (digits >= 2 && letters == 0) return true;                                  // 599, 014
    return letters >= 1 && digits >= 1 && t.size() >= 3 && t.size() <= 10;         // DL1ABC, K1ABC/P
  };
  for (char c : text) {
    if (c == ' ') { if (check(tok)) return true; tok.clear(); }
    else tok += char(c >= 'a' && c <= 'z' ? c - 32 : c);
  }
  return check(tok);
}

// Letter soup: two characters make up 80 % or more of the text, and nothing
// in it is plausible(). Fed a steady or slowly keyed non-RTTY signal, the
// modem prints one or two Baudot codes over and over ("FYSSSSSYYYSSSSSSSY",
// "ZSSSSSSS" at 14.0918, Uwe 2026-11-04); no call can be read out of that, so
// it is not shown. RYRYRY test text goes the same way.
constexpr int SOUP_MIN = 6;           // characters (blanks not counted) before judging
bool soup(std::string const& text)
{
  int count[256] = {};
  int n = 0;
  for (char c : text) if (c != ' ') { ++count[static_cast<unsigned char>(c)]; ++n; }
  if (n < SOUP_MIN || plausible(text)) return false;
  int first = 0, second = 0;
  for (int v : count) {
    if (v > first) { second = first; first = v; }
    else if (v > second) second = v;
  }
  return first + second >= 0.8 * n;
}

int nonBlank(std::string const& text)
{
  int n = 0;
  for (char c : text) if (c != ' ') ++n;
  return n;
}
}

int main(int argc, char** argv)
{
  double nfa = 100.0, nfb = 2900.0, baud = 45.4545, shift = 170.0, idleS = 1.5, threshold = 5.0;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string a = argv[i];
    if (a == "--nfa") nfa = std::atof(argv[i + 1]);
    else if (a == "--nfb") nfb = std::atof(argv[i + 1]);
    else if (a == "--baud") baud = std::atof(argv[i + 1]);
    else if (a == "--shift") shift = std::atof(argv[i + 1]);
    else if (a == "--idle") idleS = std::atof(argv[i + 1]);
    else if (a == "--threshold") threshold = std::atof(argv[i + 1]);
    else if (a == "--f0" || a == "--ftol" || a == "--nsps" || a == "--step") {}   // jttyskim's, ignored
    else { std::fprintf(stderr, "rttyskim: unknown option %s\n", a.c_str()); return 2; }
  }
#ifdef _OPENMP
  omp_set_num_threads(1);             // one process per slice already spreads the load
#endif
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);   // jt9 must win the CPU
#else
  if (nice(10) < 0) {}
#endif
  Rtty::RttyMultiDemod demod(baud, shift, RATE);
  demod.setBandpass(nfa, nfb);
  demod.setSquelch(threshold);

  std::vector<short> buf(CHUNK);
  std::vector<Message> msgs(Rtty::RttyMultiDemod::MAX_CHANNELS);
  long long nextId = 1;
  long long k = 0;
  const long long idleN = static_cast<long long>(idleS * RATE);
  std::printf("READY baud=%.2f shift=%.0f nfa=%.0f nfb=%.0f\n", baud, shift, nfa, nfb);
  std::fflush(stdout);

  // Every message goes out, mangled or not: the RTTY console shows raw text,
  // operators read calls out of it (WS-MAP gates only what it spots). But a
  // spot giving JUNK_LIMIT messages within JUNK_WINDOW with nothing
  // plausible() at all is a steady non-RTTY signal, not a weak station (that
  // gets a call fragment or a number through now and then): it is excluded
  // from the search for EXCLUDE_FOR, else it fills the console with soup.
  std::vector<JunkSpot> junk;
  auto updateExcluded = [&] () {
    std::vector<double> centers;
    for (JunkSpot const& j : junk) if (j.excludedUntil > k) centers.push_back(j.centerHz);
    demod.setExcluded(centers);
  };
  auto finish = [&] (Message& m) {    // the message is complete
    std::string const t = oneLine(m.text);
    bool const ok = int(t.size()) >= MIN_CHARS && plausible(t);
    JunkSpot* spot = nullptr;
    for (JunkSpot& j : junk) if (std::abs(j.centerHz - m.centerHz) < Rtty::RttyMultiDemod::excludeHz) spot = &j;
    if (ok) {
      if (spot) spot->count = 0;
    } else {
      if (!spot) { junk.push_back(JunkSpot()); spot = &junk.back(); spot->centerHz = m.centerHz; }
      if (k - spot->lastSample > JUNK_WINDOW) spot->count = 0;
      spot->lastSample = k;
      if (++spot->count >= JUNK_LIMIT && spot->excludedUntil <= k) {
        spot->excludedUntil = k + EXCLUDE_FOR;
        updateExcluded();
        std::fprintf(stderr, "excluded %.1f Hz for %d min: %d junk messages, the last \"%s\"\n",
                     m.centerHz, int(EXCLUDE_FOR / RATE / 60), spot->count, t.c_str());
        std::fflush(stderr);
      }
    }
    // ids as text, not %lld: JTSDK's GCC 8.1 checks printf against msvcrt (-Werror=format)
    if (int(t.size()) >= MIN_CHARS && (m.shown || !soup(t)))
      std::printf("UPD %s %.1f %.2f 1 %d %s\n", std::to_string(m.id).c_str(), m.toneHz, m.startSample / double(RATE),
                  int(m.snr < 0.0 ? m.snr - 0.5 : m.snr + 0.5), t.c_str());
    m.active = false;
  };

  for (;;) {
    size_t const n = std::fread(buf.data(), sizeof(short), CHUNK, stdin);
    if (n == 0) break;
    demod.rxProcess(buf.data(), int(n));
    k += static_cast<long long>(n);
    bool any = false;
    for (auto const& d : demod.takeDecodes()) {
      Message& m = msgs[size_t(d.channelId)];
      int const generation = demod.generation(d.channelId);
      if (m.active && m.generation != generation) { finish(m); any = true; }   // channel moved on
      if (!m.active) {
        m = Message();
        m.active = true;
        m.id = nextId++;
        m.generation = generation;
        m.startSample = k - static_cast<long long>(n);
      }
      m.text += d.text;
      m.lastTextSample = k;
      m.centerHz = d.frequency;
      m.toneHz = d.frequency - shift / 2.0;   // the modem tracks the centre; the suite uses the lower tone
      m.snr = d.snr;
      std::string const t = oneLine(m.text);
      // A message is shown once it is long enough to tell from soup (or
      // plausible sooner); the short ones ("TU", "QRZ?") come with eom.
      if (int(t.size()) >= MIN_CHARS && (m.shown || plausible(t) || (nonBlank(t) >= SOUP_MIN && !soup(t)))) {
        m.shown = true;
        std::printf("UPD %s %.1f %.2f 0 %d %s\n", std::to_string(m.id).c_str(), m.toneHz, m.startSample / double(RATE),
                    int(m.snr < 0.0 ? m.snr - 0.5 : m.snr + 0.5), t.c_str());
        any = true;
      }
    }
    for (Message& m : msgs) {
      if (m.active && k - m.lastTextSample > idleN) { finish(m); any = true; }
    }
    bool expired = false;
    for (std::size_t i = junk.size(); i-- > 0;) {
      JunkSpot const& j = junk[i];
      if (j.excludedUntil > 0 && j.excludedUntil <= k) expired = true;
      if ((j.excludedUntil > 0 && j.excludedUntil <= k) || (j.excludedUntil == 0 && k - j.lastSample > JUNK_WINDOW))
        junk.erase(junk.begin() + std::ptrdiff_t(i));
    }
    if (expired) updateExcluded();
    if (any) std::fflush(stdout);
  }
  for (Message& m : msgs) if (m.active) finish(m);
  std::fflush(stdout);
  return 0;
}
