#ifndef JTTYCHAT_H
#define JTTYCHAT_H

// JTTY Chat (2026-10-08): a reading window for the JTTY skimmer, the way
// WS's JTTY window reads one channel - but over everything JTTY-wide hears.
// A channel is a frequency (+-150 Hz) with corroborated stations; the window
// shows one channel's conversation in time order, with the message being
// received growing in place, or all channels interleaved with the frequency
// in front, or (QSO flow, Uwe 2026-10-24) all channels grouped by frequency
// with each group's messages in time order, so every QSO reads as a whole.
// The stations heard on the channel are listed beside the text;
// a click on one works it the same as a label click. Receive only: WS
// transmits. The same window serves RTTY-wide (mode "RTTY": its own title
// and settings), kept apart from JTTY on purpose: JTTY text is error-
// corrected, RTTY text is raw and can be garbage.

#include <QDialog>
#include <QHash>
#include <QList>
#include <QString>
#include <QStringList>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QListWidget;
class QPushButton;
class QTextEdit;
class QTimer;

class JttyChat : public QDialog
{
  Q_OBJECT
public:
  struct Channel { double rfHz = 0.0; QStringList calls; };

  explicit JttyChat(QString const& settings_filename, QString const& mode = QStringLiteral("JTTY"),
                    QWidget* parent = nullptr);
  ~JttyChat() override;

  // A complete, corroborated message (what WS-MAP's decoded text shows).
  void addMessage(double rfHz, qint64 msgMs, const QString& sender, const QString& text, bool is_cq);
  // The text of a message still being received, by its decoder key; done()
  // when the message completed (or was abandoned).
  void liveText(const QString& key, double rfHz, const QString& text);
  void liveDone(const QString& key);
  // The channels with corroborated stations, newest evidence first.
  void setChannels(const QList<Channel>& channels);
  // With "Follow clicks" on, a click on a JTTY station (label, Band Map,
  // station list) selects that station's channel.
  void followChannel(double rfHz);
  void clearAll();                          // band change
  // The band the stream is on, shown first in the title bar so this window
  // is identifiable at a glance alongside the other per-instance windows.
  void setBand(const QString& band);
  void saveSettings();
  void markShutdown() { m_shuttingDown = true; }
  double squelch() const { return m_squelch; }   // RTTY: the skimmer threshold, dB

signals:
  void stationClicked(const QString& call, double rfHz);
  void squelchChanged(double db);             // RTTY: the skimmer threshold, dB

protected:
  void showEvent(QShowEvent* e) override;
  void closeEvent(QCloseEvent* e) override;
  void moveEvent(QMoveEvent* e) override;
  void resizeEvent(QResizeEvent* e) override;

private:
  QString m_band;
  void    updateWindowTitle();
  struct Msg { double rfHz; qint64 msgMs; QString sender, text; bool is_cq; };
  struct Live { double rfHz; QString text; qint64 sinceMs; };
  void loadSettings();
  void rebuildText();
  void rebuildStations();
  void rebuildChannelCombo();
  bool inChannel(double rfHz) const;        // the selected channel, or all
  void selectChannel(double rfHz);
  static QString callOf(const QString& text, bool* is_cq);

  QString m_settings_filename;
  QString m_mode;                           // "JTTY" or "RTTY"
  QString settingsGroup() const { return m_mode == "JTTY" ? QStringLiteral("JttyChat") : m_mode.left(1) + m_mode.mid(1).toLower() + "Chat"; }
  QComboBox*   m_channelCombo = nullptr;
  QCheckBox*   m_followCheck = nullptr;
  QComboBox*   m_fontCombo = nullptr;
  QLabel*      m_squelchLabel = nullptr;     // RTTY only
  QDoubleSpinBox* m_squelchSpin = nullptr;  // RTTY only
  QPushButton* m_clearButton = nullptr;
  QTextEdit*   m_text = nullptr;
  QListWidget* m_stations = nullptr;
  QLabel*      m_status = nullptr;
  QTimer*      m_geometrySaveTimer = nullptr;
  QTimer*      m_refreshTimer = nullptr;
  QList<Msg>   m_msgs;                      // oldest first, capped
  QHash<QString, Live> m_live;
  QList<Channel> m_channels;
  double m_channelHz = 0.0;                 // 0 = all channels by time, kByFrequency = all by frequency
  static constexpr double kByFrequency = -1.0;
  void rebuildTextByFrequency();
  bool   m_follow = true;
  int    m_fontSize = 12;
  double m_squelch = 0.0;                   // dB, 0 = off (the new decoder's 3 dB floor)
  bool   m_wasOpen = false;
  bool   m_shuttingDown = false;
  bool   m_rebuilding = false;
};

#endif // JTTYCHAT_H
