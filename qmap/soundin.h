#ifndef SOUNDIN_H
#define SOUNDIN_H

#include <QtCore>
#include <atomic>
#include <functional>
#include <QtNetwork/QUdpSocket>
#include <QDebug>
#include <valarray>

// Thread gets audio data from soundcard and signals when a buffer of
// specified size is available.
class SoundInThread : public QThread
{
  Q_OBJECT
  bool quitExecution;           // if true, thread exits gracefully
  double m_rate;                // sample rate
  unsigned bufSize;             // user's buffer size

protected:
  virtual void run();

public:
  bool m_dataSinkBusy;

  SoundInThread():
    quitExecution(false),
    m_rate(0),
    bufSize(0),
    m_dataSinkBusy(false)
  {
  }

  void setScale(qint32 n);
  void setPort(qint32 n);
  void setRate(double rate);
  void setBufSize(unsigned bufSize);
  void setNetwork(bool b);
  void setMonitoring(bool b);
  void setFadd(double x);
  void setNrx(int n);
  void setPeriod(int n);
  int  nrx();
  int  mhsym();
  // The IQ buffer index the last T/R period ended at (set just before k
  // restarts at 0): what a continuous consumer still has to take from the
  // old period after dataSink's last look at it (the JTTY feed).
  int  periodEndK() const { return m_kPeriodEnd.load(std::memory_order_relaxed); }
  // Wide modes with Save on (set by MainWindow): every complete T/R period
  // is handed over as periodComplete just before the buffer restarts.
  void setPeriodCopy(bool on) { m_periodCopy.store(on, std::memory_order_relaxed); }
  // Playback (QmPlayer): while set, the datagrams come from it, and the live
  // input is read and dropped. Any thread; empty = back to the live input.
  void setPlayback(std::function<int(char* buf, int maxBytes)> source)
  { QMutexLocker lock(&m_playMutex); m_playback = std::move(source); }
  // When set, the Linrad datagrams come from an in-process radio driver (the
  // built-in FlexRadio input) instead of the UDP socket: same layout, so
  // nothing past the read changes. Returns a datagram's size, 0 if none waits.
  void setPacketSource(std::function<int(char* buf, int maxBytes)> source)
  { if (!isRunning()) m_packetSource = std::move(source); }

signals:
  void bufferAvailable(std::valarray<qint16> samples, double rate);
  void readyForFFT(int k);
  // A complete period: interleaved I/Q floats at rate Hz, its centre (MHz)
  // and its start (UTC, seconds since the epoch).
  void periodComplete(QByteArray iq, int rate, double fcenterMHz, qint64 startSecs);
  void error(const QString& message);
  void status(const QString& message);

public slots:
  void quit();

private:
  void inputUDP();

  double m_fAdd;
  bool   m_net;
  bool   m_monitoring;
  qint32 m_nrx;
  qint32 m_hsym;
  qint32 m_udpPort;
  qint32 m_TRperiod;
  qint32 m_TRperiod0;
  qint32 m_dB;
  std::atomic<int> m_kPeriodEnd {0};
  std::atomic<bool> m_periodCopy {false};

  QUdpSocket *udpSocket;
  std::function<int(char*, int)> m_packetSource;
  QMutex m_playMutex;
  std::function<int(char*, int)> m_playback;
};

extern "C" {
  void recvpkt_(int* nsam, quint16* iblk, qint8* nrx, int* k,
                double s1[], double s2[], int* ndb);
}

// Wall-clock ms (QDateTime::currentMSecsSinceEpoch) of the most recent
// successful UDP datagram read in inputUDP(). Used by WideGraph to flag
// "no stream" when the bridge stops feeding (timer polls every 1s).
// Returns 0 until the first packet arrives.
qint64 soundinLastUdpPacketMs();

#endif // SOUNDIN_H
