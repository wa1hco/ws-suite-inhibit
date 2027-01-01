#include "ft8wide.h"
#include "jttywide.h"

#include <fftw3.h>
#include "qt_helpers.hpp"      // SkipEmptyParts for Qt 5.12 (QString::) and 5.15 (Qt::)
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QStringList>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>
#include <QThread>
#include <QtEndian>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <iterator>
#include <vector>

namespace {
  constexpr int OUT_RATE = 12000;                    // jt9 audio rate

  struct ModeParams { const char* name; const char* jt9Flag; double periodS; };
  ModeParams params(WideMode m) {
    if (m == WideMode::FT4) return { "FT4", "-5", 7.5 };
    if (m == WideMode::FT2) return { "FT2", "--ft2", 3.75 };   // jt9's short -2 was never registered
    return { "FT8", "-8", 15.0 };
  }

  // Persistent FFTW plans, one set per mode: the forward plan depends on the
  // IQ rate and the period length, the inverse one on the period length.
  struct Plans {
    int n = 0, outN = 0;
    fftwf_plan fwd = nullptr;
    fftwf_plan inv = nullptr;
    fftwf_complex* in = nullptr;
    fftwf_complex* spec = nullptr;
    fftwf_complex* ybins = nullptr;
    float* y = nullptr;
    ~Plans() { release(); }
    void release() {
      if (fwd) fftwf_destroy_plan(fwd);
      if (inv) fftwf_destroy_plan(inv);
      if (in) fftwf_free(in);
      if (spec) fftwf_free(spec);
      if (ybins) fftwf_free(ybins);
      if (y) fftwf_free(y);
      fwd = inv = nullptr; in = spec = ybins = nullptr; y = nullptr; n = outN = 0;
    }
    void ensure(int N, int outLen) {
      if (n == N && outN == outLen) return;
      release();
      n = N; outN = outLen;
      in    = fftwf_alloc_complex(N);
      spec  = fftwf_alloc_complex(N);
      ybins = fftwf_alloc_complex(outLen / 2 + 1);
      y     = fftwf_alloc_real(outLen);
      fwd = fftwf_plan_dft_1d(N, in, spec, FFTW_FORWARD, FFTW_ESTIMATE);
      inv = fftwf_plan_dft_c2r_1d(outLen, ybins, y, FFTW_ESTIMATE);
    }
  };
  // Allocated once and never destroyed: plans live until the process ends
  // (main() does no FFTW teardown at exit, see there).
  Plans* const g_plans = new Plans[3];
  Plans& plansFor(WideMode m) { return g_plans[m == WideMode::FT4 ? 1 : m == WideMode::FT2 ? 2 : 0]; }

  void writeWav(const QString& path, const float* y, int n) {
    float peak = 1.0f;
    for (int i = 0; i < n; ++i) peak = std::max(peak, std::fabs(y[i]));
    const float scale = 8000.0f / peak;            // moderate level, as the prototype
    std::vector<qint16> s(n);
    for (int i = 0; i < n; ++i) {
      float v = y[i] * scale;
      v = std::max(-32767.0f, std::min(32767.0f, v));
      s[i] = qToLittleEndian(qint16(std::lround(v)));
    }
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return;
    const quint32 dataBytes = quint32(n * 2);
    char hdr[44];
    std::memcpy(hdr, "RIFF", 4);
    qToLittleEndian<quint32>(36 + dataBytes, hdr + 4);
    std::memcpy(hdr + 8, "WAVEfmt ", 8);
    qToLittleEndian<quint32>(16, hdr + 16);
    qToLittleEndian<quint16>(1, hdr + 20);            // PCM
    qToLittleEndian<quint16>(1, hdr + 22);            // mono
    qToLittleEndian<quint32>(OUT_RATE, hdr + 24);
    qToLittleEndian<quint32>(OUT_RATE * 2, hdr + 28);
    qToLittleEndian<quint16>(2, hdr + 32);
    qToLittleEndian<quint16>(16, hdr + 34);
    std::memcpy(hdr + 36, "data", 4);
    qToLittleEndian<quint32>(dataBytes, hdr + 40);
    f.write(hdr, 44);
    f.write(reinterpret_cast<const char*>(s.data()), dataBytes);
  }
}

namespace {
  // False decodes from a 12-slice x 4-per-minute skimmer at depth 3 look like
  // "TU; J7DTT DU1IFQ R 579 2960" or "HQ4QF5QEJQMC" at -21 dB, scattered over
  // the window (first hour of FT4 on 20 m, 2026-09-09: 25 lines, none real).
  // Two cheap tests remove them: an SNR floor a little below each mode's real
  // decode threshold (FT8 -21 dB, FT4 -17.5 dB), and the message must carry a
  // callsign-shaped word where a standard message has one. A hashed call
  // ("<KH1/KH7Z>", or "<...>" when jt9 has not seen it in full) counts, as
  // long as the other call is plain: a Fox and a compound call show up that way.
  bool callShaped(const QString& w)
  {
    static const QRegularExpression call("^([A-Z0-9]{1,4}/)?[A-Z0-9]{1,3}[0-9][A-Z0-9]{0,3}[A-Z](/[A-Z0-9]+)?$");
    return call.match(w).hasMatch();
  }
  bool hashedCall(const QString& w)
  {
    return w.size() >= 3 && w.startsWith('<') && w.endsWith('>');
  }
  bool plausible(const QString& msg, int snr, WideMode mode)
  {
    // FT2 reads about 3 dB low (the stretch halves the noise bandwidth) and
    // is 3 dB behind FT4 anyway: the same floor keeps the same fits out.
    if (snr < (mode == WideMode::FT4 || mode == WideMode::FT2 ? -19 : -24)) return false;
    const QStringList w = msg.split(' ', SkipEmptyParts);   // qt_helpers.hpp: Qt 5.12 and 5.15 forms
    if (w.isEmpty()) return false;
    if (FoxTracker::isDxpedMsg(msg)) return true;    // Fox: "K1ABC RR73; W9XYZ <KH7Z> -11"
    if (w[0].endsWith(';')) return false;            // RTTY-RU / contest exchange (i3=3)
    if (w[0] == "CQ" || w[0] == "QRZ" || w[0] == "DE") {
      for (int k = 1; k < std::min(3, int(w.size())); ++k)
        if (callShaped(w[k])) return true;
      return false;
    }
    if (w.size() < 2) return false;
    const bool c0 = callShaped(w[0]), c1 = callShaped(w[1]);
    return (c0 && c1) || (c0 && hashedCall(w[1])) || (hashedCall(w[0]) && c1);
  }
}

bool FoxTracker::isDxpedMsg(const QString& msg, QString* hashed)
{
  static const QRegularExpression rpt("^[+-][0-9][0-9]$");
  const QStringList w = msg.split(' ', SkipEmptyParts);
  if (w.size() != 5 || w[1] != "RR73;") return false;
  if (!callShaped(w[0]) || !callShaped(w[2]) || !hashedCall(w[3]) || !rpt.match(w[4]).hasMatch()) return false;
  if (hashed) {
    *hashed = w[3].mid(1, w[3].size() - 2);
    if (*hashed == "...") hashed->clear();
  }
  return true;
}

QString FoxTracker::sender(const QString& msg)
{
  const QStringList w = msg.split(' ', SkipEmptyParts);
  if (w.size() >= 2 && w[0] == "CQ") {
    const int k = (w.size() >= 3 && !callShaped(w[1])) ? 2 : 1;   // "CQ DX CALL", "CQ NA CALL"
    return callShaped(w[k]) ? w[k] : QString();
  }
  if (w.size() >= 2 && (callShaped(w[0]) || hashedCall(w[0]))) {
    if (callShaped(w[1])) return w[1];
    if (hashedCall(w[1]) && w[1] != "<...>") return w[1].mid(1, w[1].size() - 2);   // compound call, hashed
  }
  return QString();
}

namespace {
  constexpr qint64 kFoxLifeMs = 10 * 60 * 1000;   // a region lives 10 min after its last sign
  constexpr double kFoxSpanHz = 300.0;            // 5 streams 60 Hz apart, plus the signal width
  constexpr double kFoxMarginHz = 60.0;
  constexpr double kStreamTolHz = 15.0;           // "on a Fox stream": decode frequency jitter
  constexpr int    kAnsweredMax = 30;             // Hounds remembered per region
}

bool FoxTracker::onStream(const Region& r, double rfHz)
{
  for (double s : r.streams)
    if (std::abs(rfHz - s) <= kStreamTolHz) return true;
  return false;
}

const FoxTracker::Region* FoxTracker::find(double rfHz, qint64 nowMs) const
{
  for (const Region& r : m_regions)
    if (nowMs - r.lastMs <= kFoxLifeMs && rfHz >= r.loHz - kFoxMarginHz && rfHz <= r.hiHz + kFoxMarginHz)
      return &r;
  return nullptr;
}

// A Fox sign at rfHz. callRank says how sure the call is: 3 = it sent
// several streams under this call, 2 = jt9 resolved its hash, 1 = a CQ
// inside the region, 0 = unknown. A better rank replaces the call.
FoxTracker::Region& FoxTracker::sign(double rfHz, const QString& call, int callRank, qint64 nowMs)
{
  for (Region& r : m_regions) {
    if (nowMs - r.lastMs > kFoxLifeMs) continue;
    if (rfHz < r.loHz - kFoxSpanHz || rfHz > r.hiHz + kFoxSpanHz) continue;
    r.loHz = std::min(r.loHz, rfHz);
    r.hiHz = std::max(r.hiHz, std::max(rfHz, r.loHz + kFoxSpanHz));
    if (callRank > r.callRank) { r.call = call; r.callRank = callRank; }
    r.lastMs = nowMs;
    if (!onStream(r, rfHz)) r.streams << rfHz;
    return r;
  }
  Region r {rfHz, rfHz + kFoxSpanHz, callRank > 0 ? call : QString(), callRank, nowMs, {}, {}};
  r.streams << rfHz;
  m_regions.append(r);
  return m_regions.last();
}

void FoxTracker::update(const QList<Ft8Decode>& list, qint64 nowMs)
{
  // Several streams from one sender in this period (more than 40 Hz apart:
  // closer copies are the slice overlap, which the merge already folds).
  QHash<QString, QList<double>> bySender;
  for (const Ft8Decode& d : list) {
    QString hashed;
    if (isDxpedMsg(d.msg, &hashed)) {
      Region& r = sign(d.rfHz, hashed, hashed.isEmpty() ? 0 : 2, nowMs);
      const QStringList w = d.msg.split(' ', SkipEmptyParts);   // "K1ABC RR73; W9XYZ <KH7Z> -11"
      for (const QString& h : {w[0], w[2]})
        if (!r.answered.contains(h)) r.answered << h;
      while (r.answered.size() > kAnsweredMax) r.answered.removeFirst();
      continue;
    }
    const QString s = sender(d.msg);
    if (!s.isEmpty() && !d.msg.startsWith("CQ ")) bySender[s] << d.rfHz;
  }
  for (auto it = bySender.cbegin(); it != bySender.cend(); ++it) {
    const QList<double>& f = it.value();
    if (f.size() < 2) continue;
    const auto mm = std::minmax_element(f.begin(), f.end());
    const double spread = *mm.second - *mm.first;
    if (spread < 40.0 || spread > 400.0) continue;
    for (double hz : f) sign(hz, it.key(), 3, nowMs);
  }
  // A Fox whose call is not known yet (its hash unresolved, "<...>") is named
  // only from its own streams - a region is 300 Hz wide and normal stations
  // work inside it (a CQ 100 Hz above a Fox once named the region after it):
  // - rank 2: a standard line from a stream to a Hound its DXpedition lines
  //   answered ("KC3AK FW1P -06" after "... RR73; KC3AK <...> -08");
  // - rank 1: a CQ from a stream.
  for (const Ft8Decode& d : list) {
    const QString s = sender(d.msg);
    if (s.isEmpty() || isDxpedMsg(d.msg)) continue;
    const bool cq = d.msg.startsWith("CQ ");
    const QString to = d.msg.section(' ', 0, 0);
    for (Region& r : m_regions) {
      if (nowMs - r.lastMs > kFoxLifeMs || !onStream(r, d.rfHz)) continue;
      if (!cq && r.callRank < 2 && r.answered.contains(to)) { r.call = s; r.callRank = 2; }
      else if (cq && r.callRank < 1)                         { r.call = s; r.callRank = 1; }
    }
  }
  m_regions.erase(std::remove_if(m_regions.begin(), m_regions.end(),
                                 [nowMs](const Region& r) { return nowMs - r.lastMs > kFoxLifeMs; }),
                  m_regions.end());
}

bool FoxTracker::isFoxDecode(double rfHz, const QString& msg, qint64 nowMs) const
{
  const Region* r = find(rfHz, nowMs);
  if (!r) return false;
  if (isDxpedMsg(msg)) return true;
  return !r->call.isEmpty() && sender(msg) == r->call;
}

double FoxTracker::foxBase(double rfHz, const QString& call, qint64 nowMs) const
{
  const Region* r = find(rfHz, nowMs);
  if (!r) return 0.0;
  if (!call.isEmpty() && call != "FOX" && call != r->call) return 0.0;   // a Hound on its frequency
  return r->loHz;
}

QString FoxTracker::foxCall(double rfHz, qint64 nowMs) const
{
  const Region* r = find(rfHz, nowMs);
  return r ? r->call : QString();
}

QString Ft8Wide::modeName(WideMode mode) { return QString::fromLatin1(params(mode).name); }

namespace {
  struct WideBand { const char* name; double lo, hi, autoCentre, viewCentre, ft8, ft4, dx, ft2, jtty, cLo, cHi; };   // Hz, 0 = none
  // autoCentre = middle of [lowest FT8/FT4/DXpedition dial, highest + 3 kHz]
  // (models/FrequencyList.cpp). 15 m spans 69 kHz and needs a >= 72 kHz window
  // for all of it; on 10 m FT4 (28.180) is left out, FT8 + DXpedition fit.
  // viewCentre = the Wide Graph's default view: middle of FT8 + FT4 (lower dial
  // .. higher dial + 3 kHz) when a 20 kHz view holds both, else FT8 dial + 1.5 kHz
  // (40, 15, 10 m: FT4 is 26-106 kHz away).
  // ft8 / ft4 / dx = the dials of models/FrequencyList.cpp (dx = FT8 DXpedition,
  // on 6 m the intercontinental 50.323), for the Wide Graph's segment brackets.
  // ft2 = WS's provisional FT2 dials (same list; 80 m has only a Region 3
  // entry, left out): the FT2-wide decode window and its bracket.
  // jtty = WS's JTTY dials (WSJT-X 3.3.0-beta1 list: 160/80/40/17 m share the
  // JT9 dial, 6 m 50.160, 2 m 144.160); cLo..cHi = where RTTY contest activity sits
  // (ARRL RTTY Roundup, CQ WW RTTY: 20 m runs 14.080-14.150; 40 m 7.030-7.115,
  // Ed AJ6V's two clusters around FT8 as one range), the window of JTTY-wide's
  // contest option. 0 = no contest span on that band.
  const WideBand kWideBands[] = {
    {"160m",    1800000.0,    2000000.0,    1841500.0,    1841500.0,    1840000.0,          0.0,          0.0,    1843000.0,    1839000.0,          0.0,          0.0},
    {"80m",     3500000.0,    4000000.0,    3572500.0,    3575500.0,    3573000.0,    3575000.0,    3567000.0,          0.0,    3572000.0,    3570000.0,    3600000.0},
    {"60m",     5300000.0,    5450000.0,    5358500.0,    5358500.0,    5357000.0,    5357000.0,          0.0,    5357000.0,          0.0,          0.0,          0.0},
    {"40m",     7000000.0,    7300000.0,    7062250.0,    7075500.0,    7074000.0,    7047500.0,    7056000.0,    7052000.0,    7078000.0,    7030000.0,    7115000.0},
    {"30m",    10100000.0,   10150000.0,   10137000.0,   10139500.0,   10136000.0,   10140000.0,   10131000.0,   10144000.0,   10140000.0,          0.0,          0.0},
    {"20m",    14000000.0,   14350000.0,   14083500.0,   14078500.0,   14074000.0,   14080000.0,   14090000.0,   14084000.0,   14090000.0,   14080000.0,   14150000.0},
    {"17m",    18068000.0,   18168000.0,   18101000.0,   18103500.0,   18100000.0,   18104000.0,   18095000.0,   18108000.0,   18104000.0,          0.0,          0.0},
    {"15m",    21000000.0,   21450000.0,   21108500.0,   21075500.0,   21074000.0,   21140000.0,   21091000.0,   21144000.0,   21090000.0,   21080000.0,   21110000.0},
    {"12m",    24890000.0,   24990000.0,   24916500.0,   24918500.0,   24915000.0,   24919000.0,   24911000.0,   24923000.0,   24920000.0,          0.0,          0.0},
    {"10m",    28000000.0,   29700000.0,   28084000.0,   28075500.0,   28074000.0,   28180000.0,   28091000.0,   28184000.0,   28090000.0,   28080000.0,   28110000.0},
    {"6m",     50000000.0,   54000000.0,   50319500.0,   50317000.0,   50313000.0,   50318000.0,   50323000.0,   50320000.0,   50160000.0,          0.0,          0.0},
    {"4m",     70000000.0,   70500000.0,   70155500.0,   70155500.0,   70154000.0,          0.0,          0.0,          0.0,          0.0,          0.0,          0.0},
    {"2m",    144000000.0,  148000000.0,  144173500.0,  144173500.0,  144174000.0,  144170000.0,          0.0,  144177000.0,  144160000.0,          0.0,          0.0},
    {"70cm",  420000000.0,  450000000.0,  432175500.0,  432175500.0,  432174000.0,          0.0,          0.0,          0.0,          0.0,          0.0,          0.0},
    {"23cm", 1240000000.0, 1300000000.0, 1296175500.0, 1296175500.0, 1296174000.0,          0.0,          0.0,          0.0,          0.0,          0.0,          0.0},
  };
}

QString Ft8Wide::bandOf(double fcenterHz, int rateHz)
{
  // By overlap, not by the centre: the bridge's stream on 30 m (10.100 + 128 kHz)
  // is centred outside the 50 kHz band.
  const double lo = fcenterHz - 0.5*rateHz, hi = fcenterHz + 0.5*rateHz;
  for (const WideBand& b : kWideBands)
    if (hi > b.lo && lo < b.hi) return QString::fromLatin1(b.name);
  return QString();
}

double Ft8Wide::viewCentreHz(const QString& band)
{
  for (const WideBand& b : kWideBands)
    if (band == QLatin1String(b.name)) return b.viewCentre;
  return 0.0;
}

QList<Ft8Wide::Segment> Ft8Wide::modeSegments(const QString& band, bool rttyContest, bool jttyContest)
{
  QList<Segment> out;
  for (const WideBand& b : kWideBands) {
    if (band != QLatin1String(b.name)) continue;
    if (b.ft8 > 0.0) out.append({"FT8", b.ft8, b.ft8 + 3000.0});
    if (b.ft4 > 0.0) out.append({"FT4", b.ft4, b.ft4 + 3000.0});
    if (b.ft2 > 0.0) out.append({"FT2", b.ft2, b.ft2 + 3000.0});
    if (b.jtty > 0.0) {   // the window JTTY wide lays its slices over (MainWindow::updateJttyWindow)
      double lo = b.jtty - 200.0, hi = b.jtty + 3000.0;
      if (jttyContest && b.cHi > b.cLo) { lo = b.cLo; hi = b.cHi; }
      out.append({"JTTY", lo, JttyWide::coveredHiHz(lo, hi)});
    }
    if (b.dx  > 0.0) out.append({"DX",  b.dx,  b.dx  + 3000.0});
  }
  for (const auto& r : rttyRangesHz(band, rttyContest))
    out.append({"RTTY", r.first, JttyWide::coveredHiHz(r.first, r.second)});
  return out;
}

namespace
{
  // RTTY ranges, kHz: everyday n1/n2 and contest c1/c2, 0 = none.
  // Everyday = WS's RTTY dial .. + 3 kHz (models/FrequencyList.cpp; 160 m 1.835,
  // 20 m 14.087 and 17 m 18.106 clear of the other digital modes, Uwe 5a8abe8):
  // 30 m to 10.146 (three slices, received to 10.148): RTTY there runs 10.143-10.147 (Uwe 2026-11-04).
  // RTTY wide looks where WS works RTTY, like JTTY wide around the JTTY dial.
  // Contest = where the major RTTY contests (CQ WW RTTY) cluster, from Ed AJ6V
  // (2026-10-23): 80 m 3.570-3.600 (US), DX up to 3.620, secondarily 3.550-3.570;
  // 40 m 7.030-7.074 and secondarily 7.078-7.115, around the FT8 segment;
  // 20 m 14.078-14.145; 15 m 21.078-21.135; 10 m 28.078-28.135. No beacon gaps:
  // contesters work across 14.100, and a steady carrier is a junk spot anyway.
  // A band without contest ranges keeps its dial window with the contest option.
  struct RttyBand { const char* name; double n1lo, n1hi, n2lo, n2hi, c1lo, c1hi, c2lo, c2hi; };
  const RttyBand kRttyBands[] = {
    {"160m",  1835.0,  1838.0,     0.0,     0.0,     0.0,     0.0,     0.0,     0.0},
    {"80m",   3580.0,  3583.0,     0.0,     0.0,  3550.0,  3620.0,     0.0,     0.0},
    {"40m",   7040.0,  7043.0,     0.0,     0.0,  7030.0,  7074.0,  7078.0,  7115.0},
    {"30m",  10140.0, 10146.0,     0.0,     0.0,     0.0,     0.0,     0.0,     0.0},
    {"20m",  14087.0, 14090.0,     0.0,     0.0, 14078.0, 14145.0,     0.0,     0.0},
    {"17m",  18106.0, 18109.0,     0.0,     0.0,     0.0,     0.0,     0.0,     0.0},
    {"15m",  21080.0, 21083.0,     0.0,     0.0, 21078.0, 21135.0,     0.0,     0.0},
    {"12m",  24920.0, 24923.0,     0.0,     0.0,     0.0,     0.0,     0.0,     0.0},
    {"10m",  28080.0, 28083.0,     0.0,     0.0, 28078.0, 28135.0,     0.0,     0.0},
  };
}

QList<QPair<double, double>> Ft8Wide::rttyRangesHz(const QString& band, bool contest, bool* listed)
{
  QList<QPair<double, double>> out;
  if (listed) *listed = false;
  for (const RttyBand& b : kRttyBands) {
    if (band != QLatin1String(b.name)) continue;
    if (listed) *listed = true;
    const bool c = contest && b.c1hi > b.c1lo;     // no contest ranges: the dial window
    const double r[2][2] = {{c ? b.c1lo : b.n1lo, c ? b.c1hi : b.n1hi},
                            {c ? b.c2lo : b.n2lo, c ? b.c2hi : b.n2hi}};
    for (const auto& x : r)
      if (x[1] > x[0]) out.append(qMakePair(x[0] * 1000.0, x[1] * 1000.0));
  }
  return out;
}

double Ft8Wide::jttyDialHz(const QString& band)
{
  for (const WideBand& b : kWideBands)
    if (band == QLatin1String(b.name)) return b.jtty;
  return 0.0;
}

bool Ft8Wide::jttyContestHz(const QString& band, double* lo, double* hi)
{
  for (const WideBand& b : kWideBands)
    if (band == QLatin1String(b.name) && b.cHi > b.cLo) { *lo = b.cLo; *hi = b.cHi; return true; }
  return false;
}

double Ft8Wide::autoCentreHz(const QString& band, double windowHz)
{
  for (const WideBand& b : kWideBands) {
    if (band != QLatin1String(b.name)) continue;
    if (windowHz <= 0.0 || b.ft8 <= 0.0) return b.autoCentre;
    double lo = b.ft8, hi = b.ft8;
    for (double d : {b.ft4, b.dx}) if (d > 0.0) { lo = std::min(lo, d); hi = std::max(hi, d); }
    if (hi + 3000.0 - lo <= windowHz) return b.autoCentre;       // the whole span fits
    // It does not (15 m: FT8 21.074 .. FT4 21.143 = 69 kHz): FT8 + DXpedition, as
    // the 10 m entry already is. The table centre 21.1085 put a 48 kHz window at
    // 21.0845-21.1325, the FT8 segment outside it - nothing decoded with the
    // radio on 21.091 (DG2YCB 2026-10-21).
    const double bottom = b.dx > 0.0 ? std::min(b.ft8, b.dx) : b.ft8;
    const double top = std::max(b.ft8, b.dx) + 3000.0;
    return 0.5*(bottom + top);
  }
  return 0.0;
}
double  Ft8Wide::periodSeconds(WideMode mode) { return params(mode).periodS; }
// FT2 quarters start at :00 / :03.75 / :07.5 / :11.25 and WS stamps them
// truncated (:00 :03 :07 :11, qt_truncate_date_time_to); rounding would make
// the first two :04 / :08. Every stamp here lands in the same quarter either
// way, so truncating all of them keeps ALL.TXT and all_qmap.txt alike.
QString Ft8Wide::stamp(const QDateTime& periodStart) { return periodStart.toString("HHmmss"); }

// Status text goes to the status bar (signal) and to stderr, like the other
// "[qmap] ..." traces, so a headless or logged run shows what happened.
void Ft8Wide::say(const QString& text)
{
  std::fprintf(stderr, "[qmap-ft8] %s\n", text.toUtf8().constData());
  std::fflush(stderr);
  emit status(text);
}

Ft8Wide::Ft8Wide(QObject* parent) : QObject(parent)
{
  m_tempRoot = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation))
                 .absoluteFilePath(QString("qmap-ft8-%1").arg(QCoreApplication::applicationPid()));
  QDir().mkpath(m_tempRoot);
}

void Ft8Wide::setInstanceId(int id)
{
  if (m_memFt8.isAttached()) m_memFt8.detach();
  m_ft8Shm = nullptr;
  const QString key = (id <= 1) ? QStringLiteral("mem_qmap_ft8") : QString("mem_qmap_ft8_%1").arg(id);
  m_memFt8.setKey(key);
  if (!m_memFt8.attach()) {
    if (m_memFt8.create(sizeof(QmapFt8Fwd))) {
      m_memFt8.lock(); std::memset(m_memFt8.data(), 0, sizeof(QmapFt8Fwd)); m_memFt8.unlock();
    }
  }
  if (m_memFt8.isAttached()) m_ft8Shm = static_cast<QmapFt8Fwd*>(m_memFt8.data());
  std::fprintf(stderr, "[qmap-ft8] handoff segment %s attached=%d\n",
               key.toUtf8().constData(), m_memFt8.isAttached());
}

void Ft8Wide::publish(const QList<Ft8Decode>& list, const QDateTime& periodStart)
{
  if (!m_ft8Shm || !m_memFt8.isAttached() || list.isEmpty()) return;
  const QString st = stamp(periodStart);
  // Lock-free on purpose.  QSharedMemory::lock() is a system semaphore that
  // a dying holder never releases: WSJT-X crashed mid-read and QMAP then sat
  // in lock() forever (2026-09-09, waterfall frozen for good).  With one
  // writer and a monotonic counter no lock is needed: fill the slot, then
  // publish it by bumping write_seq behind a release fence; the reader only
  // touches slots below the counter it has seen.
  volatile int* seqp = &m_ft8Shm->write_seq;
  int seq = *seqp;
  for (const Ft8Decode& d : list) {
    const QByteArray line = QString("%1 %2 %3 %4 %5 %6")
        .arg(st).arg(d.snr).arg(d.dt, 0, 'f', 1).arg(qint64(std::llround(d.rfHz)))
        .arg(d.mode.isEmpty() ? QStringLiteral("FT8") : d.mode).arg(d.msg).toLatin1();
    const int idx = ((seq % QMAPFT8_CAP) + QMAPFT8_CAP) % QMAPFT8_CAP;
    std::memset(m_ft8Shm->lines[idx], 0, QMAPFT8_LINE);
    std::memcpy(m_ft8Shm->lines[idx], line.constData(), std::min<size_t>(line.size(), QMAPFT8_LINE - 1));
    std::atomic_thread_fence(std::memory_order_release);
    *seqp = ++seq;
  }
}

Ft8Wide::~Ft8Wide()
{
  // Workers stop silently: waitForFinished() delivers finished() synchronously,
  // and workerFinished() would publish decodes into the closing MainWindow and
  // edit m_running while this loop walks it.
  const QList<QProcess*> running = m_running;
  for (QProcess* p : running) { p->disconnect(this); p->kill(); p->waitForFinished(500); }
  qDeleteAll(m_jobs);
  m_jobs.clear();
  QDir(m_tempRoot).removeRecursively();
}

QString Ft8Wide::jt9Executable() const
{
  const QString exe =
#ifdef Q_OS_WIN
    "jt9.exe";
#else
    "jt9";
#endif
  QStringList candidates;
  if (!m_cfg.jt9Path.isEmpty()) candidates << m_cfg.jt9Path;
  const QDir app(QCoreApplication::applicationDirPath());
  candidates << app.absoluteFilePath(exe);
  candidates << QDir(app.absolutePath() + "/..").absoluteFilePath(exe);   // build tree: build/qmap/qmap, build/jt9
  for (const QString& c : candidates)
    if (QFileInfo(c).isExecutable()) return QFileInfo(c).absoluteFilePath();
  return QString();
}

bool Ft8Wide::busy(WideMode mode) const
{
  for (const Job* j : m_jobs) if (j->mode == mode) return true;
  return false;
}

bool Ft8Wide::decodePeriod(WideMode mode, const float* iq, int nsamples, int rateHz,
                           double fcenterHz, const QDateTime& periodStart,
                           double onlyLoHz, double onlyHiHz, int silentSamples)
{
  const ModeParams mp = params(mode);
  const QString name = QString::fromLatin1(mp.name);
  if (busy(mode)) {
    int left = 0;
    for (const Job* j : m_jobs) if (j->mode == mode) left += j->pending.size() + j->running;
    say(QString("%1: period %2 skipped, previous decode still running (%3 slices left)")
                .arg(name).arg(stamp(periodStart)).arg(left));
    return false;
  }
  const QString jt9 = jt9Executable();
  if (jt9.isEmpty()) {
    say(name + ": jt9 not found (put jt9 next to WS-MAP, or set its path in FT8 settings)");
    return false;
  }
  if (rateHz <= 0) return false;
  const double nExact = mp.periodS * rateHz;
  const int N = int(std::lround(nExact));
  if (std::fabs(nExact - N) > 1e-6) return false;         // period must be a whole number of samples
  const int OUT_N = int(std::lround(mp.periodS * OUT_RATE));
  const double center = m_cfg.centerHz > 0.0 ? m_cfg.centerHz : fcenterHz;
  const double lo = center - m_cfg.widthHz / 2.0;
  const double hi = center + m_cfg.widthHz / 2.0;
  if (lo < fcenterHz - rateHz / 2.0 || hi > fcenterHz + rateHz / 2.0) {
    say(QString("%1: window %2-%3 MHz is outside the IQ stream (%4 MHz +/- %5 kHz)")
                .arg(name).arg(lo / 1e6, 0, 'f', 4).arg(hi / 1e6, 0, 'f', 4)
                .arg(fcenterHz / 1e6, 0, 'f', 4).arg(rateHz / 2000.0, 0, 'f', 0));
    return false;
  }

  Plans& P = plansFor(mode);
  P.ensure(N, OUT_N);
  const int have = std::max(0, std::min(nsamples, N));
  // The bridge sends the Linrad stream as (-1)^n * conj(x): spectrum
  // conjugated and rotated by half the sample rate, which is what QMAP's
  // symspec expects (backward FFT, bin 0 = bottom edge of the window, see
  // getcand2's fpk = i0*df).  Conjugating here and taking the forward FFT
  // yields the true spectrum with bin k at offset (k - N/2)*df from the
  // centre, upright and not time-reversed.  Without this the slices came
  // out mirrored about the centre and the audio inverted: nothing decoded
  // on air although the segment was 20-40 dB above the floor (2026-09-09).
  const int silent = std::max(0, std::min(silentSamples, have));
  for (int i = 0; i < silent; ++i) { P.in[i][0] = 0.0f; P.in[i][1] = 0.0f; }
  for (int i = silent; i < have; ++i) { P.in[i][0] = iq[2 * i]; P.in[i][1] = -iq[2 * i + 1]; }
  for (int i = have; i < N; ++i) { P.in[i][0] = 0.0f; P.in[i][1] = 0.0f; }
  fftwf_execute(P.fwd);

  // Slice grid.  Bin resolution is rate/N = 1/period Hz on both sides, so
  // bins copy 1:1 into the 12 kHz one-sided output spectrum (q65b's trick).
  const double df = double(rateHz) / N;
  const int nb = int(std::lround(m_cfg.sliceHz / df));
  const int nt = int(std::lround(200.0 / df));           // edge taper, 200 Hz
  // FT2: the decoder's search floor is 400 Hz real (the FT4 candidate finder
  // clamps at 200 Hz in the stretched domain) and a signal is 167 Hz wide,
  // so the usual 500 Hz overlap leaves a hole between slices; 900 Hz does not.
  const double overlap = mode == WideMode::FT2 ? std::max(m_cfg.overlapHz, 900.0) : m_cfg.overlapHz;
  const double step = m_cfg.sliceHz - overlap;
  Job* job = new Job;
  job->mode = mode;
  job->start = periodStart;
  job->band = bandOf(fcenterHz, rateHz);
  job->fcenterHz = fcenterHz;
  const QString st = periodStart.addMSecs(500).toString("yyMMdd_HHmmss");
  int idx = 0;
  for (double f = lo; f < hi - 1.0; f += step, ++idx) {
    if (onlyHiHz > onlyLoHz && (f + m_cfg.sliceHz <= onlyLoHz || f >= onlyHiHz)) continue;   // outside the wanted range
    const double rel = f - fcenterHz;                   // Hz relative to the stream centre
    long k0 = std::lround(rel / df) + N / 2;            // bin N/2 = centre, 0 = bottom edge
    k0 %= N; if (k0 < 0) k0 += N;
    for (int j = 0; j <= OUT_N / 2; ++j) { P.ybins[j][0] = 0.0f; P.ybins[j][1] = 0.0f; }
    for (int j = 0; j < nb && j < OUT_N / 2; ++j) {
      const long k = (k0 + j) % N;
      float w = 1.0f;
      if (nt > 0 && j < nt) w = 0.5f * (1.0f - std::cos(float(M_PI) * j / nt));
      if (nt > 0 && j >= nb - nt) w = 0.5f * (1.0f - std::cos(float(M_PI) * (nb - 1 - j) / nt));
      P.ybins[j][0] = P.spec[k][0] * w;
      P.ybins[j][1] = P.spec[k][1] * w;
    }
    P.ybins[0][0] = 0.0f; P.ybins[0][1] = 0.0f;
    fftwf_execute(P.inv);
    Slice s;
    s.index = idx; s.rfLo = f;
    // One directory per mode and slice: jt9 writes its scratch files there,
    // and an FT4 half may decode while the FT8 period is still running.
    s.dir = QDir(m_tempRoot).absoluteFilePath(QString("%1_s%2").arg(name.toLower()).arg(idx, 2, 10, QChar('0')));
    QDir().mkpath(s.dir);
    s.wav = QDir(s.dir).absoluteFilePath(st + ".wav");
    writeWav(s.wav, P.y, OUT_N);
    job->pending << s;
  }
  job->nslices = job->pending.size();
  if (job->nslices == 0) { delete job; return false; }
  job->wall.start();
  m_jobs << job;
  while (startNext()) {}
  const int workers = m_cfg.workers > 0 ? m_cfg.workers : std::max(1, QThread::idealThreadCount());
  say(QString("%1: %2 slices of %3 kHz over %4-%5 MHz, depth %6, %7 workers")
              .arg(name).arg(job->nslices).arg(m_cfg.sliceHz / 1000.0, 0, 'f', 1)
              .arg(lo / 1e6, 0, 'f', 4).arg(hi / 1e6, 0, 'f', 4).arg(m_cfg.depth).arg(workers));
  return true;
}

// Start one worker on the oldest job that still has slices waiting.
// Returns false when nothing was started (no free worker or nothing pending).
bool Ft8Wide::startNext()
{
  const int workers = m_cfg.workers > 0 ? m_cfg.workers : std::max(1, QThread::idealThreadCount());
  if (m_running.size() >= workers) return false;
  Job* job = nullptr;
  for (Job* j : m_jobs) if (!j->pending.isEmpty()) { job = j; break; }
  if (!job) return false;
  Slice s = job->pending.takeFirst();
  QProcess* p = new QProcess(this);
  p->setWorkingDirectory(s.dir);
  p->setProcessChannelMode(QProcess::SeparateChannels);
  connect(p, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, &Ft8Wide::workerFinished);
  m_sliceOf.insert(p, qMakePair(job, s));
  m_running << p;
  job->running++;
  p->setProperty("t0", QDateTime::currentMSecsSinceEpoch());
  seedHashCalls(s.dir, job->band);
  // jt9 decodes only up to ~4.9 kHz audio; state the band explicitly anyway.
  p->start(jt9Executable(), QStringList()
           << params(job->mode).jt9Flag << "-d" << QString::number(m_cfg.depth) << "-m" << "1"
           << "-L" << "100" << "-H" << QString::number(int(m_cfg.sliceHz))
           << "-a" << s.dir << "-t" << s.dir << QFileInfo(s.wav).fileName());
  return true;
}

void Ft8Wide::workerFinished(int exitCode, QProcess::ExitStatus st)
{
  QProcess* p = qobject_cast<QProcess*>(sender());
  if (!p) return;
  const QPair<Job*, Slice> js = m_sliceOf.take(p);
  Job* job = js.first;
  const Slice s = js.second;
  m_running.removeAll(p);
  if (!job) { p->deleteLater(); return; }
  job->running--;
  job->cpuSec += (QDateTime::currentMSecsSinceEpoch() - p->property("t0").toLongLong()) / 1000.0;
  if (st != QProcess::NormalExit || exitCode != 0) ++job->failed;
  // jt9 line: "HHMMSS SNR DT FREQ ~  MESSAGE"  (FT4 lines carry "+", FT2 "*" instead of "~")
  static const QRegularExpression re("^(\\d{6})\\s+(-?\\d+)\\s+(-?\\d+\\.\\d)\\s+(\\d+)\\s+[~+*]\\s+(.*?)\\s*$");
  static const QRegularExpression annot("^(a[1-6]|q[0-9]|\\?)$");
  const QString out = QString::fromLatin1(p->readAllStandardOutput());
  learnHashCalls(s.dir, job->band);
  for (const QString& line : out.split('\n')) {
    const auto m = re.match(line);
    if (!m.hasMatch()) continue;
    Ft8Decode d;
    d.utc = m.captured(1);
    d.snr = m.captured(2).toInt();
    d.dt = m.captured(3).toDouble();
    d.rfHz = s.rfLo + m.captured(4).toDouble();
    d.fcenterHz = job->fcenterHz;
    d.slice = s.index;
    d.mode = modeName(job->mode);
    // jt9 appends its decode annotation after the message: "a1".."a6" for
    // an a-priori decode, "?" for low confidence.  Strip it; drop the "?"
    // ones as WSJT-X does before spotting (DecodedText::isLowConfidence).
    QStringList words = m.captured(5).split(' ', SkipEmptyParts);
    bool lowConf = false;
    while (!words.isEmpty() && annot.match(words.last()).hasMatch()) {
      if (words.last() == "?") lowConf = true;
      words.removeLast();
    }
    if (lowConf || words.isEmpty()) { ++job->lowConf; continue; }
    d.msg = words.join(' ');
    // A hashed call jt9 could not resolve (not seen in full on this band
    // yet, see seedHashCalls) shows as "<...>"; those carry no station to
    // report, and at depth 3 they are also where the noise-fits land
    // ("<...> 2YJWAQAXWUT").
    // A Fox's DXpedition-mode line keeps its "<...>": the line itself is the
    // Fox sign (see FoxTracker), and the region supplies the call.
    if (d.msg.contains("<...>") && !FoxTracker::isDxpedMsg(d.msg)) { ++job->hashOnly; continue; }
    if (!plausible(d.msg, d.snr, job->mode)) { ++job->lowConf; continue; }
    job->collected << d;
  }
  p->deleteLater();
  QFile::remove(s.wav);
  startNext();
  if (job->pending.isEmpty() && job->running == 0) finishJob(job);
}

// jt9 keeps up to 1000 calls (packjt77 MAXHASH): hand it the newest, oldest first.
void Ft8Wide::seedHashCalls(const QString& dir, const QString& band) const
{
  QList<QPair<qint64, QString>> calls;
  const auto it = m_hashCalls.constFind(band);
  if (it != m_hashCalls.constEnd())
    for (auto c = it->constBegin(); c != it->constEnd(); ++c) calls << qMakePair(c.value(), c.key());
  std::sort(calls.begin(), calls.end());
  if (calls.size() > 1000) calls = calls.mid(calls.size() - 1000);
  QFile f(QDir(dir).absoluteFilePath("hashcalls.txt"));
  if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) return;
  QTextStream ts(&f);
  for (const auto& c : calls) ts << c.second << '\n';
}

// The table jt9 wrote back, oldest first: seeded calls keep their order,
// the ones this slice saw in full come last (newest).
void Ft8Wide::learnHashCalls(const QString& dir, const QString& band)
{
  QFile f(QDir(dir).absoluteFilePath("hashcalls.txt"));
  if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;
  QHash<QString, qint64>& known = m_hashCalls[band];
  while (!f.atEnd()) {
    const QString c = QString::fromLatin1(f.readLine()).trimmed();
    // K1ABC / W9XYZ are jt9's own placeholder MyCall / DX call, not stations.
    if (c.size() >= 3 && c != "K1ABC" && c != "W9XYZ") known.insert(c, ++m_hashSeq);
  }
  if (known.size() > 3000) {            // keep it bounded: drop the oldest third
    QList<qint64> seen = known.values();
    std::sort(seen.begin(), seen.end());
    const qint64 cut = seen.at(seen.size() / 3);
    for (auto c = known.begin(); c != known.end();) c = c.value() < cut ? known.erase(c) : std::next(c);
  }
}

void Ft8Wide::finishJob(Job* job)
{
  // De-dupe across overlapping slices: same message within 3 Hz, keep best SNR.
  // A Fox line one slice resolved ("<KH7Z>") and another did not ("<...>")
  // is the same message: keep the resolved copy.
  std::sort(job->collected.begin(), job->collected.end(),
            [](const Ft8Decode& a, const Ft8Decode& b) { return a.rfHz < b.rfHz; });
  static const QRegularExpression hashed("<[^<>]*>");
  QList<Ft8Decode> uniq;
  for (const Ft8Decode& d : job->collected) {
    bool dup = false;
    const QString key = QString(d.msg).replace(hashed, "<>");
    for (Ft8Decode& u : uniq) {
      if (QString(u.msg).replace(hashed, "<>") == key && std::fabs(u.rfHz - d.rfHz) <= 3.0) {
        const bool dOpen = d.msg.contains("<...>"), uOpen = u.msg.contains("<...>");
        if ((uOpen && !dOpen) || (uOpen == dOpen && d.snr > u.snr)) u = d;
        dup = true; break;
      }
    }
    if (!dup) uniq << d;
  }
  const double wall = job->wall.elapsed() / 1000.0;
  const QString name = modeName(job->mode);
  m_jobs.removeAll(job);
  emit decodes(uniq, job->start, name, job->nslices, wall, job->cpuSec);
  say(QString("%1: %2 decodes (%3 raw) in %4 s wall, %5 CPU-s%6")
              .arg(name).arg(uniq.size()).arg(job->collected.size()).arg(wall, 0, 'f', 1).arg(job->cpuSec, 0, 'f', 1)
              .arg((job->hashOnly ? QString(", %1 hash-only dropped").arg(job->hashOnly) : QString())
                   + (job->lowConf ? QString(", %1 low-confidence dropped").arg(job->lowConf) : QString())
                   + (job->failed ? QString(", %1 slice(s) failed").arg(job->failed) : QString())));
  delete job;
}
