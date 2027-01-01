#ifndef XVTRBANDS_H
#define XVTRBANDS_H

#include <QMap>
#include <QString>
#include <QStringList>
#include <cmath>

// Fadd per band for an RTL-SDR / SDRplay on a transverter IF (DL1SUZ: an RSP
// in the 28 MHz RX line of the K3S serves 2 m, 70 cm and an SHF band). Each
// ticked band has its own Fadd (RF = SDR + Fadd), the band of the dial picks
// it: a band change in WS retunes the SDR to the IF and the spectrum shows the
// RF. A band that is not ticked uses the single Fadd, as before.
namespace xvtrbands
{
  struct Band
  {
    const char* name;
    int base;           // band start (MHz), mapped to the IF start
    double lo, hi;      // dials (MHz) this row serves
  };

  inline const Band* bands(int* n)
  {
    // 13 cm has a US, a European and a Japanese start, 9 cm a US and a
    // European one; where two ticked rows overlap, the nearer start wins.
    // 2400 is its own row although 2320's range covers it: Fadd is derived
    // from the row's base, so on a 28 MHz IF the 2320 row would put 2400.090
    // at 108.090 instead of 28.090 -- a JA 13 cm transverter has its own LO.
    static const Band b[] = {
      {"6m",       50,    49.0,    55.0},
      {"4m",       70,    69.0,    72.0},
      {"2m",      144,   140.0,   150.0},
      {"1.25m",   222,   218.0,   227.0},
      {"70cm",    432,   415.0,   455.0},
      {"33cm",    902,   895.0,   935.0},
      {"23cm",   1296,  1230.0,  1310.0},
      {"13cm",   2304,  2290.0,  2320.0},
      {"13cm",   2320,  2300.0,  2460.0},
      {"13cm",   2400,  2360.0,  2470.0},
      {"9cm",    3400,  3300.0,  3456.0},
      {"9cm",    3456,  3400.0,  3500.0},
      {"6cm",    5760,  5650.0,  5925.0},
      {"3cm",   10368, 10000.0, 10500.0},
      {"1.2cm", 24048, 24000.0, 24250.0},
      {"6mm",   47088, 47000.0, 47200.0},
    };
    *n = int(sizeof b / sizeof b[0]);
    return b;
  }

  // Ticked bands: base MHz -> Fadd MHz, stored as "144=116;432=404".
  inline QMap<int, double> parse(const QString& s)
  {
    QMap<int, double> m;
    for (const QString& kv : s.split(';')) {
      const int eq = kv.indexOf('=');
      if (eq <= 0) continue;
      bool ok1 = false, ok2 = false;
      const int base = kv.left(eq).trimmed().toInt(&ok1);
      const double fadd = kv.mid(eq + 1).trimmed().toDouble(&ok2);
      if (ok1 && ok2) m.insert(base, fadd);
    }
    return m;
  }

  inline QString format(const QMap<int, double>& m)
  {
    QStringList l;
    for (auto it = m.constBegin(); it != m.constEnd(); ++it)
      l << QStringLiteral("%1=%2").arg(it.key()).arg(it.value(), 0, 'f', 6);
    return l.join(';');
  }

  // The ticked band that serves dial hz (its base MHz), 0 = none.
  inline int bandFor(const QMap<int, double>& ticked, qint64 hz)
  {
    const double mhz = hz / 1e6;
    int n = 0, best = 0;
    double bestD = 0.0;
    const Band* b = bands(&n);
    for (int i = 0; i < n; ++i) {
      if (!ticked.contains(b[i].base) || mhz < b[i].lo || mhz > b[i].hi) continue;
      const double d = std::fabs(mhz - b[i].base);
      if (best == 0 || d < bestD) { best = b[i].base; bestD = d; }
    }
    return best;
  }
}

#endif // XVTRBANDS_H
