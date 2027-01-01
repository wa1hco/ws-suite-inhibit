#include "soundin.h"
#include <math.h>
#include <atomic>
#include <cstdio>

#ifdef Q_OS_WIN32
#include <windows.h>
#else
#include <sys/socket.h>
#endif

#include "qmap_runtime_config.h"

namespace {
// Updated by inputUDP() on each successful readDatagram(); read by
// WideGraph's 1 Hz no-stream poll. Atomic so the poll thread (GUI)
// doesn't need a mutex against the SoundIn thread.
std::atomic<qint64> g_lastUdpPacketMs{0};
}

qint64 soundinLastUdpPacketMs()
{
  return g_lastUdpPacketMs.load(std::memory_order_relaxed);
}

#define NFFT 32768
#define FRAMES_PER_BUFFER 1024

// COMMON-block dimensions sized at qmap_runtime::MAX_* (256 kHz upper
// bound). Local NFFT (above) still controls loop bounds; only allocation
// changes here. Must match qmap_params.f90 and commons.h.

extern "C"
{
  struct
  {
    double d8[60*qmap_runtime::MAX_IQ_RATE_HZ]; //This is "common/datcom/..." in fortran (sized for wide-mode max)
    float ss[400*qmap_runtime::MAX_NFFT];
    float savg[qmap_runtime::MAX_NFFT];   //Avg spectra at 0,45,90,135 deg pol
    double fcenter;                   //Center freq from Linrad (MHz)
    int nutc;                         //UTC as integer, HHMM
    float fselected;                  //Selected frequency for nagain decodes
    int mousedf;                      //User-selected DF
    int mousefqso;                    //User-selected QSO freq (kHz)
    int nagain;                       //1 ==> decode only at fQSO +/- Tol
    int ndepth;                       //How much hinted decoding to do?
    int ndiskdat;                     //1 ==> data read from *.iq file
    int ntx60;                        //Number of seconds transmitted in Q65-60x
    int newdat;                       //1 ==> new data, must do long FFT
    int nfa;                          //Low decode limit (kHz)
    int nfb;                          //High decode limit (kHz)
    int nfcal;                        //Frequency correction, for calibration (Hz)
    int nfshift;                      //Shift of displayed center freq (kHz)
    int ntx30a;                       //Number of seconds transmitted in first half minute , Q65-30x
    int ntx30b;                       //Number of seconds transmitted in second half minute, Q65-30x
    int ntol;                         //+/- decoding range around fQSO (Hz)
    int junk5;                        //
    int nCFOM;                        //1 ==> apply self-Doppler IQ pre-shift before fftbig
    int nfsample;                     //Input sample rate
    int junk3;                        //
    int nBaseSubmode;                 //Base submode for Q65-60x (aka m_modeQ65)
    int ndop00;                       //EME Self Doppler
    int nsave;                        //Number of s3(64,63) spectra saved
    int max_drift;                    //Maximum Q65 drift: units symbol_rate/TxT
    int offset;                       //Offset in Hz
    int nhsym;                        //Number of available JT65 half-symbols
    char mycall[12];
    char mygrid[6];
    char hiscall[12];
    char hisgrid[6];
    char datetime[20];
    int junk1;                        //Used to test extent of copy to shared memory
    int junk2;
    bool bAlso30;                     //Process for 30-second submode as well as 60-second
  } datcom_;
}

namespace
{
  struct COMWrapper
  {
    explicit COMWrapper ()
    {
#ifdef Q_OS_WIN32
      // required because Qt only does this for GUI thread
      CoInitializeEx (nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
#endif
    }
    ~COMWrapper ()
    {
#ifdef Q_OS_WIN32
      CoUninitialize ();
#endif
    }
  };
}

void SoundInThread::run()                           //SoundInThread::run()
{
  quitExecution = false;

  if (m_net) {
    inputUDP();
    return;
  }
}

void SoundInThread::setScale(qint32 n)
{
  m_dB=n;
}
void SoundInThread::setPort(int n)                              //setPort()
{
  if (isRunning()) return;
  this->m_udpPort=n;
}

void SoundInThread::setRate(double rate)                         //setRate()
{
  if (isRunning()) return;
  this->m_rate = rate;
}

void SoundInThread::setBufSize(unsigned n)                      //setBufSize()
{
  if (isRunning()) return;
  this->bufSize = n;
}

void SoundInThread::setFadd(double x)
{
  m_fAdd=x;
}


void SoundInThread::quit()                                       //quit()
{
  quitExecution = true;
}

void SoundInThread::setNetwork(bool b)                          //setNetwork()
{
  m_net = b;
}

void SoundInThread::setMonitoring(bool b)                    //setMonitoring()
{
  m_monitoring = b;
}

void SoundInThread::setNrx(int n)                              //setNrx()
{
  m_nrx = n;
}

int SoundInThread::nrx()
{
  return m_nrx;
}

int SoundInThread::mhsym()
{
  return m_hsym;
}

void SoundInThread::setPeriod(int n)
{
  m_TRperiod=n;
}

//--------------------------------------------------------------- inputUDP()
void SoundInThread::inputUDP()
{
  udpSocket = nullptr;
  if (!m_packetSource) {        // a built-in radio needs no socket
  udpSocket = new QUdpSocket();
  if(!udpSocket->bind(m_udpPort,QUdpSocket::ShareAddress) )
  {
    emit error(tr("UDP Socket bind failed."));
    return;
  }

  // Set this socket's total buffer space for received UDP packets
  udpSocket->setSocketOption (QUdpSocket::ReceiveBufferSizeSocketOption, 141600);
  }

  bool qe = quitExecution;
  // Payload sized at the wide-mode upper bound to match the bridge's
  // LinradRaw16Packet (LINRAD_MAX_PAIRS_PER_PACKET = 1024 → 4096 bytes
  // = 512 doubles). Active prefix per packet = iz IQ pairs, computed
  // from readDatagram()'s actual byte count.
  static const int LINRAD_HEADER_BYTES = 24;
  static const int LINRAD_MAX_PAYLOAD_DOUBLES = 512;   // 1024 IQ pairs
  struct linradBuffer {
    double cfreq;
    int msec;
    float userfreq;
    int iptr;
    quint16 iblk;
    qint8 nrx;
    char iusb;
    double d8[LINRAD_MAX_PAYLOAD_DOUBLES];
  } b;

  int ntr0=99;
  int k=0;
  int nsec;
  int ntr;
  int nhsym0=0;
  int iz=174;
  // Per-period stream accounting, for the log. On a network bridge nothing
  // described the stream itself, so a log could not say whether the bridge was
  // sending what its TCP handshake advertised -- and a rate that disagrees is
  // the classic cause of "the waterfall runs but nothing decodes".
  // DL1SUZ, 2026-10-31.
  int npkt=0;      // packets taken in this period
  int nshort=0;    // datagrams below the Linrad header size
  int nbad=0;      // packets whose pair count came out <= 0
  int ndrop=0;     // packets refused because the period buffer was full
  int nrxSeen=0;   // the nrx mode flag the bridge is sending
  // A packet used to land wherever the previous one ended, so a gap in the
  // stream did not cost its own samples: it slid everything after it EARLIER
  // by the length of the gap. fftbig/q65b take dd(:,1) as t=0 of the minute,
  // so the whole period then carried a DT no sync search covers, and one
  // 4.8 s hole was enough to turn a period of 27 decodes into 50 candidates
  // and none of them (DL1SUZ 2026-11-01, 1296.100 at 128 kHz). Each packet
  // is now placed at the offset its ARRIVAL time gives it and the hole is
  // zero-filled, so a gap costs only the samples it swallowed. The reference
  // is this period's first packet, not the period boundary: the bridge's
  // end-to-end latency then stays in DT exactly where it has always been, so
  // a healthy stream is placed sample-for-sample as before. DL1SUZ, 2026-11-01.
  qint64 t0ms=-1;  // arrival of this period's first packet; -1 = none yet
  int npad=0;      // samples zero-filled to hold the timeline
  int ngap=0;      // gaps that needed it

  // Main loop for input of UDP packets over the network:
  while (!qe) {
    qe = quitExecution;
    if (qe) break;
    // Playback: the live input is drained and dropped meanwhile.
    bool played = false;
    int nBytesRead = 0;
    {
      QMutexLocker lock(&m_playMutex);
      if (m_playback) {
        played = true;
        char drop[sizeof(b)];
        if (m_packetSource) { while (m_packetSource(drop, sizeof(drop)) > 0) {} }
        else { while (udpSocket->hasPendingDatagrams()) udpSocket->readDatagram(drop, sizeof(drop)); }
        nBytesRead = m_playback((char *)&b, sizeof(b));
      }
    }
    if (!played) nBytesRead = m_packetSource ? m_packetSource((char *)&b, sizeof(b)) : 0;
    if ((played || m_packetSource) ? nBytesRead <= 0 : !udpSocket->hasPendingDatagrams()) {
//      msleep(2);                  // Sleep if no packet available
      QObject().thread()->usleep(2000);
    } else {
      // Read whatever the bridge sends; legacy = 1416 bytes (348 i*2
      // pairs at 96 kHz), wide-mode up to 24+1024*4 = 4120.
      if (!played && !m_packetSource) nBytesRead = udpSocket->readDatagram((char *)&b, sizeof(b));
      if (nBytesRead < LINRAD_HEADER_BYTES) {
        qDebug() << "UDP Read Error: short datagram" << nBytesRead;
        ++nshort;
        continue;
      }
      const int payload_bytes = nBytesRead - LINRAD_HEADER_BYTES;
      g_lastUdpPacketMs.store(QDateTime::currentMSecsSinceEpoch(),
                              std::memory_order_relaxed);

      qint64 ms = QDateTime::currentMSecsSinceEpoch() % 86400000;
      nsec = ms/1000;             // Time according to this computer
      ntr = nsec % m_TRperiod;

// Reset buffer pointer and symbol number at start of minute
      // A recording plays with Monitor off: it counts as input all the same.
      const bool input = m_monitoring || played;
      if(ntr < ntr0 or !input or m_TRperiod!=m_TRperiod0) {
        // Wide modes, Save on: a copy of the period that just ended, before
        // the buffer restarts (dataSink only saw it up to its last look).
        // Only a whole one: the first period after Monitor starts where
        // Monitor went on, not at the period's start, and would play back
        // misplaced.
        if(ntr < ntr0 && m_monitoring && m_TRperiod == m_TRperiod0
           && m_periodCopy.load(std::memory_order_relaxed)
           && k >= qmap_runtime::activeRateHz() * (m_TRperiod - 1)) {
          const qint64 start = (QDateTime::currentSecsSinceEpoch() / m_TRperiod - 1) * m_TRperiod;
          emit periodComplete(QByteArray(reinterpret_cast<const char*>(datcom_.d8), int(k * 2 * sizeof(float))),
                              qmap_runtime::activeRateHz(), datcom_.fcenter, start);
        }
        m_kPeriodEnd.store(k, std::memory_order_relaxed);
        // One line per period describing what actually arrived. The samples
        // and the period length give the rate the bridge is REALLY sending;
        // when that disagrees with the active rate the decoder is working on
        // a time-scaled minute and decodes nothing, which is invisible
        // otherwise. Drops mean the period buffer filled early -- the
        // signature of a stream faster than the rate we were told.
        if(npkt > 0 && m_TRperiod > 0) {
          // Count what the BRIDGE sent, not what the buffer holds: the
          // zero-fill below would otherwise report a full 128 kHz for a
          // period the bridge spent half asleep, hiding the very thing this
          // line exists to show.
          const int krecv = k - npad;
          const double implied = double(krecv) / double(m_TRperiod);
          QByteArray trouble;
          if(nshort || nbad || ndrop) {
            trouble = QStringLiteral(" -- %1 short, %2 malformed, %3 dropped "
                                     "(buffer full)")
                          .arg(nshort).arg(nbad).arg(ndrop).toUtf8();
          }
          if(ngap) {
            trouble += QStringLiteral("%1 %2 gap%3 bridged, %4 s zero-filled")
                           .arg(trouble.isEmpty() ? " --" : ",")
                           .arg(ngap).arg(ngap==1 ? "" : "s")
                           .arg(double(npad)/qmap_runtime::activeRateHz(),
                                0, 'f', 1)
                           .toUtf8();
          }
          std::fprintf(stderr, "[wsmap] stream: %d packets, nrx=%d, %d pairs, "
                               "%d samples in %d s = %.0f Hz (active %d)%s\n",
                       npkt, nrxSeen, iz, krecv, m_TRperiod, implied,
                       qmap_runtime::activeRateHz(), trouble.constData());
        }
        npkt=0; nshort=0; nbad=0; ndrop=0; npad=0; ngap=0; t0ms=-1;
        k=0;
        nhsym0=0;
        m_TRperiod0=m_TRperiod;
      }

      ntr0=ntr;

      if(input) {
        m_nrx=b.nrx;
        // iz = IQ pairs in this datagram, derived from payload byte count
        // and the nrx mode flag. Was hardcoded for the 1416-byte 96 kHz
        // packet; now scales with the bridge's pairs_per_packet.
        if(m_nrx == +1) iz = payload_bytes / 4;       // i*2: 4 bytes per pair
        if(m_nrx == -1 or m_nrx == +2) iz = payload_bytes / 8;  // r*4: 8 bytes per pair
        if(m_nrx == -2) iz = payload_bytes / 16;     // r*4 dual-channel: 16 bytes per pair
        if(iz <= 0) { ++nbad; continue; }             // malformed
        ++npkt;
        nrxSeen=m_nrx;

        // Tell recvpkt how many pairs this packet carries (per-packet,
        // pushed via qmap_params::iz_packet_active).
        if(m_nrx == +1 or m_nrx == -1) qmap_set_iz_packet_active(iz);

        // Place this packet in the minute by its arrival time. The first
        // packet of the period sets the reference and keeps k=0; after that a
        // packet that arrives later than the samples in hand account for has
        // sat behind a gap, so dd() is zero-filled up to where it belongs.
        // The threshold is a quarter second: well above datagram jitter and
        // the few ms a minute that a bridge clock drifts against the PC's,
        // well below anything that costs a decode. Never rewinds -- a burst
        // of catch-up packets from a bridge that buffered through the gap
        // still lands where it fits, and overflows as "dropped" as before.
        const int rate = qmap_runtime::activeRateHz();
        if(t0ms < 0) {
          t0ms = ms;
        } else if(ms > t0ms) {
          const qint64 want = (ms - t0ms) * qint64(rate) / 1000;
          if(want - k > rate/4) {
            const int room = 60*rate - iz;
            const int to = int(qMin(want, qint64(room)));
            if(to > k) {
              for(int i=k; i<to; ++i) datcom_.d8[i]=0.0;
              npad += to - k;
              ++ngap;
              k = to;
            }
          }
        }

        // If buffer will not overflow, move data into datcom_
        if ((k+iz) <= 60*qmap_runtime::activeRateHz()) {
          int nsam=-1;
          recvpkt_(&nsam, &b.iblk, &b.nrx, &k, b.d8, b.d8, &m_dB);
          datcom_.fcenter=b.cfreq + m_fAdd;
        } else {
          ++ndrop;                                    // period buffer full
        }
        // Half-symbol stride = 0.15 s of samples = 0.15 * activeRateHz.
        // 2048 = startup latency offset (post-FFT timf2 setup in symspec).
        m_hsym=(k-2048) / (qmap_runtime::activeRateHz() * 15 / 100);   // was: /14400 = 0.15*96000
        // One half-symbol per look, and only when dataSink actually took it.
        // symspec() advances its own clock -- ss()'s time axis, ihsym, and
        // with it every decode trigger -- by exactly one step per call, so a
        // half-symbol it never sees is one the period never gets back: the
        // zero-fill above would have re-timed dd() while ss() stayed behind
        // it, starving getcand2 of the candidates fftbig could then decode.
        // Marking nhsym0 done while the sink was busy had the same effect on
        // a loaded PC, which is why a period could reach 49.5 s and never
        // reach 58.5 s. The backlog is bounded by the period reset, and a
        // catch-up step costs one dataSink call, so it closes in ms while the
        // socket keeps being read. DL1SUZ, 2026-11-01.
        if(m_hsym < nhsym0) nhsym0=m_hsym;             // defensive resync
        if(m_hsym > nhsym0 and !m_dataSinkBusy) {
          m_dataSinkBusy=true;
          ++nhsym0;
          emit readyForFFT(k);           //Signal to compute new FFTs
        }
      }
    }
  }
  delete udpSocket;
}
