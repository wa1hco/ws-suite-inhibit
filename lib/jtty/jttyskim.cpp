// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// jttyskim: the streaming JTTY decoder behind WS-MAP's JTTY-wide, one
// process per slice. Reads continuous 12 kHz int16 mono audio on stdin,
// runs lib/jtty's incremental decoder over the whole slice (rjtty_sub /
// jtty_get_updates, the entry points WS itself uses) every half second of
// new audio, and prints each message update as one line:
//
//   UPD <id> <f1 Hz> <tsync s> <eom 0|1> <snr dB> <text>
//
// f1 is the lowest tone of the signal, tsync the start of the message in
// seconds from the buffer start, eom = 1 once the message is complete.
// READY is printed at start, WRAP whenever the 180 s buffer restarts (as
// WS's does: a message across the restart is lost). jt9 would be the
// natural worker, but JTTY has no fixed period and the decoder keeps module
// state (not re-entrant, not thread-safe), hence a process per slice that
// is fed a stream rather than a file per period.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

extern "C" {
void rjtty_sub_(short d2[], int* k, int* nsps, int* nfa, int* nfb, float* f0, float* ftol);
void jtty_get_updates_(char text_blocks[], long long message_ids[], float frequencies[],
                       float start_tsync[], bool eom[], int snr[], int* count, size_t text_len);
}

namespace {
constexpr int RATE = 12000;
constexpr int NMAX = 180 * RATE;      // WS's buffer length
constexpr int CHUNK = RATE / 10;      // 0.1 s per read
constexpr int BATCH = 30;             // jtty_get_updates batch
constexpr int MSGLEN = 80;
}

int main(int argc, char** argv)
{
  int nsps = 384, nfa = 100, nfb = 2900;
  float f0 = 1500.0f, ftol = 1400.0f;   // channel 0 = f0 +- ftol: the whole slice
  double stepS = 0.5;                   // decoder call every this much new audio
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string a = argv[i];
    if (a == "--nsps") nsps = std::atoi(argv[i + 1]);
    else if (a == "--f0") f0 = float(std::atof(argv[i + 1]));
    else if (a == "--ftol") ftol = float(std::atof(argv[i + 1]));
    else if (a == "--nfa") nfa = std::atoi(argv[i + 1]);
    else if (a == "--nfb") nfb = std::atoi(argv[i + 1]);
    else if (a == "--step") stepS = std::atof(argv[i + 1]);
    else { std::fprintf(stderr, "jttyskim: unknown option %s\n", a.c_str()); return 2; }
  }
  if (nsps != 240 && nsps != 320 && nsps != 384 && nsps != 480) {
    std::fprintf(stderr, "jttyskim: nsps must be 240, 320, 384 or 480\n");
    return 2;
  }
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  // A skimmer is background work: the period decoders (jt9) must win the
  // CPU on a small machine, else FT8 periods get skipped. The decoder here
  // is incremental, so being late only delays the text.
  SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
#else
  if (nice(10) < 0) {}   // best effort
#endif
  std::vector<short> buf(NMAX);
  // Diagnostics: JTTYSKIM_TEE_DIR=<dir> writes the audio this process receives
  // to <dir>/jttyskim-<pid>.pcm (12 kHz int16), to look at a slice's spectrum.
  FILE* tee = nullptr;
  if (const char* dir = std::getenv("JTTYSKIM_TEE_DIR")) {
    std::string path = std::string(dir) + "/jttyskim-" + std::to_string(
#ifdef _WIN32
      GetCurrentProcessId()
#else
      getpid()
#endif
      ) + ".pcm";
    tee = std::fopen(path.c_str(), "wb");
  }
  int kz = 0, lastCall = 0;
  const int stepN = int(stepS * RATE);
  std::map<long long, std::string> last;   // id -> last text printed
  std::printf("READY nsps=%d f0=%.0f ftol=%.0f nfa=%d nfb=%d step=%.2f\n", nsps, f0, ftol, nfa, nfb, stepS);
  std::fflush(stdout);
  for (;;) {
    if (kz + CHUNK > NMAX) {
      kz = 0; lastCall = 0; last.clear();
      std::printf("WRAP\n");
      std::fflush(stdout);
    }
    const size_t n = std::fread(buf.data() + kz, sizeof(short), CHUNK, stdin);
    if (n == 0) break;
    if (tee) std::fwrite(buf.data() + kz, sizeof(short), n, tee);
    kz += int(n);
    if (kz - lastCall < stepN) continue;
    lastCall = kz;
    rjtty_sub_(buf.data(), &kz, &nsps, &nfa, &nfb, &f0, &ftol);
    int count = 0;
    do {
      char text[BATCH * MSGLEN];
      long long ids[BATCH];
      float freq[BATCH], tsync[BATCH];
      bool eom[BATCH];
      int snr[BATCH];
      std::memset(text, ' ', sizeof text);
      std::memset(snr, 0, sizeof snr);
      std::memset(ids, 0, sizeof ids);
      std::memset(eom, 0, sizeof eom);
      count = 0;
      jtty_get_updates_(text, ids, freq, tsync, eom, snr, &count, sizeof text);
      for (int i = 0; i < count && i < BATCH; ++i) {
        if (ids[i] <= 0) continue;
        std::string t(text + i * MSGLEN, MSGLEN);
        while (!t.empty() && (t.back() == ' ' || t.back() == '\0')) t.pop_back();
        auto it = last.find(ids[i]);
        if (it != last.end() && it->second == t && !eom[i]) continue;   // nothing new
        last[ids[i]] = t;
        // id as text, not %lld: JTSDK's GCC 8.1 checks printf against msvcrt (-Werror=format)
        std::printf("UPD %s %.1f %.2f %d %d %s\n", std::to_string(ids[i]).c_str(), double(freq[i]), double(tsync[i]), eom[i] ? 1 : 0, snr[i], t.c_str());
        if (eom[i]) last.erase(ids[i]);
      }
    } while (count == BATCH);
    std::fflush(stdout);
  }
  return 0;
}
