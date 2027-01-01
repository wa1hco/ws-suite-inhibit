#include "TransceiverFactory.hpp"

#include <QMetaType>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QTcpSocket>
#include <QElapsedTimer>
#include <QThread>
#include <QDebug>
#include <stdexcept>

#include "HamlibTransceiver.hpp"
#include "TCITransceiver.hpp"
#include "FlexRadioTransceiver.hpp"
#include "DXLabSuiteCommanderTransceiver.hpp"
#include "HRDTransceiver.hpp"
#include "EmulateSplitTransceiver.hpp"

#if defined (WIN32)
#include "OmniRigTransceiver.hpp"
#if defined (WSJT_OMNIRIG2)
#include "OmniRig2Transceiver.hpp"
#endif
#endif

#include "moc_TransceiverFactory.cpp"

// we use the hamlib "Hamlib Dummy" transceiver for non-CAT radios,
// this allows us to still use the hamlib PTT control features for a
// unified PTT control solution

char const * const TransceiverFactory::basic_transceiver_name_ = "None";

namespace
{
  enum				// supported non-hamlib radio interfaces
    {
      NonHamlibBaseId = 99899
      , TCI1Id
      , TCI2Id
      , CommanderId
      , HRDId
      , OmniRigOneId
      , OmniRigTwoId
      , OmniRig2OneId
      , OmniRig2TwoId
      , OmniRig2ThreeId
      , OmniRig2FourId
      , FlexRadioId
    };
}

TransceiverFactory::TransceiverFactory ()
  : logger_ (boost::log::keywords::channel = "RIGCTRL")
{
  HamlibTransceiver::register_transceivers (&logger_, &transceivers_);
  TCITransceiver::register_transceivers (&logger_, &transceivers_, TCI1Id, TCI2Id);
  FlexRadioTransceiver::register_transceivers (&logger_, &transceivers_, FlexRadioId);
  DXLabSuiteCommanderTransceiver::register_transceivers (&logger_, &transceivers_, CommanderId);
  HRDTransceiver::register_transceivers (&logger_, &transceivers_, HRDId);
  
#if defined (WIN32)
  // OmniRig is ActiveX/COM server so only on Windows
  OmniRigTransceiver::register_transceivers (&logger_, &transceivers_, OmniRigOneId, OmniRigTwoId);
#if defined (WSJT_OMNIRIG2)
  // OmniRig 2.x COM server with up to four rigs (MultiRig.Net)
  OmniRig2Transceiver::register_transceivers (&logger_, &transceivers_, OmniRig2OneId, OmniRig2TwoId, OmniRig2ThreeId, OmniRig2FourId);
#endif
#endif
}

TransceiverFactory::~TransceiverFactory ()
{
  stop_rig_server ();
  HamlibTransceiver::unregister_transceivers ();
}

auto TransceiverFactory::supported_transceivers () const -> Transceivers const&
{
  return transceivers_;
}

auto TransceiverFactory::CAT_port_type (QString const& name) const -> Capabilities::PortType
{
  return supported_transceivers ()[name].port_type_;
}

bool TransceiverFactory::has_CAT_PTT (QString const& name) const
{
  return
    supported_transceivers ()[name].has_CAT_PTT_
    || supported_transceivers ()[name].model_number_ > NonHamlibBaseId;
}

bool TransceiverFactory::has_CAT_PTT_mic_data (QString const& name) const
{
  return supported_transceivers ()[name].has_CAT_PTT_mic_data_;
}

bool TransceiverFactory::has_CAT_indirect_serial_PTT (QString const& name) const
{
  return supported_transceivers ()[name].has_CAT_indirect_serial_PTT_;
}

bool TransceiverFactory::has_asynchronous_CAT (QString const& name) const
{
  return supported_transceivers ()[name].asynchronous_;
}

bool TransceiverFactory::can_share_rig (QString const& name) const
{
  auto model = supported_transceivers ()[name].model_number_;
  return model < NonHamlibBaseId && HamlibTransceiver::can_share (model);
}

namespace
{
  bool rig_server_answers (int port, int timeout_ms)
  {
    QTcpSocket socket;
    socket.connectToHost (QStringLiteral ("127.0.0.1"), port);
    auto up = socket.waitForConnected (timeout_ms);
    socket.abort ();
    return up;
  }
}

// N6NU: start rigctld-ws for this rig unless it already runs with the
// same settings. If another program (a second WS that shares the rig,
// or a rigctld the user started) already serves the port, use that.
void TransceiverFactory::start_rig_server (unsigned model, ParameterPack const& params)
{
  QStringList args {"-m", QString::number (model)
      , "-t", QString::number (params.share_rig_port)
      , "-T", "127.0.0.1"};
  auto confs = HamlibTransceiver::rig_server_confs (model, params);
  if (confs.size ())
    {
      args << "-C" << confs.join (',');
    }

  if (rig_server_ && QProcess::NotRunning != rig_server_->state ())
    {
      if (args == rig_server_args_)
        {
          return;               // already serving this rig
        }
      stop_rig_server ();       // rig settings changed
    }

  if (rig_server_answers (params.share_rig_port, 300))
    {
      qDebug () << "rig server already running on port" << params.share_rig_port;
      return;
    }

  auto exe = QDir {QCoreApplication::applicationDirPath ()}.absoluteFilePath ("rigctld-ws");
#if defined (WIN32)
  exe += ".exe";
#endif
  if (!QFileInfo {exe}.isExecutable ())
    {
      exe = "rigctld-ws";       // from PATH
    }

  rig_server_.reset (new QProcess);
  rig_server_->setProcessChannelMode (QProcess::MergedChannels);
  rig_server_output_.clear ();
  auto server = rig_server_.get ();
  connect (server, &QProcess::readyReadStandardOutput, this, [this, server] () {
      rig_server_output_ = (rig_server_output_ + server->readAllStandardOutput ()).right (2048);
    });
  rig_server_args_ = args;
  qDebug () << "starting rig server:" << exe << args;
  rig_server_->start (exe, args);
  if (!rig_server_->waitForStarted (3000))
    {
      auto msg = tr ("Rig server %1 failed to start: %2").arg (exe).arg (rig_server_->errorString ());
      rig_server_.reset ();
      throw std::runtime_error {msg.toStdString ()};
    }

  // rigctld opens the rig before it listens
  QElapsedTimer timer;
  timer.start ();
  while (!rig_server_answers (params.share_rig_port, 200))
    {
      if (rig_server_->waitForFinished (100) || timer.elapsed () > 10000)
        {
          rig_server_output_ += rig_server_->readAllStandardOutput ();
          auto msg = tr ("Rig server did not start on port %1:\n%2")
            .arg (params.share_rig_port)
            .arg (QString::fromLocal8Bit (rig_server_output_).trimmed ());
          stop_rig_server ();
          throw std::runtime_error {msg.toStdString ()};
        }
    }
}

void TransceiverFactory::stop_rig_server ()
{
  if (rig_server_)
    {
      rig_server_->disconnect (this);
      if (QProcess::NotRunning != rig_server_->state ())
        {
          rig_server_->terminate ();  // no console on Windows, so this ends up as kill
          if (!rig_server_->waitForFinished (1000))
            {
              rig_server_->kill ();
              rig_server_->waitForFinished (1000);
            }
        }
      rig_server_.reset ();
      rig_server_args_.clear ();
    }
}

std::unique_ptr<Transceiver> TransceiverFactory::create (ParameterPack const& params, QThread * target_thread)
{
  std::unique_ptr<Transceiver> result;
  auto shared = params.share_rig && can_share_rig (params.rig_name);
  if (!shared)
    {
      stop_rig_server ();
    }
  switch (supported_transceivers ()[params.rig_name].model_number_)
    {
    case TCI1Id:
      {
        std::unique_ptr<TransceiverBase> basic_transceiver;

        // wrap the basic Transceiver object instance with a decorator object that talks to TCI Commander
        result.reset (new TCITransceiver {&logger_, std::move (basic_transceiver), "0", params.tci_port, PTT_method_CAT == params.ptt_type, params.poll_interval});
        if (target_thread)
          {
            result->moveToThread (target_thread);
          }
      }
      break;

    case TCI2Id:
      {
        std::unique_ptr<TransceiverBase> basic_transceiver;

        // wrap the basic Transceiver object instance with a decorator object that talks to TCI Commander
        result.reset (new TCITransceiver {&logger_, std::move (basic_transceiver), "1", params.tci_port, PTT_method_CAT == params.ptt_type, params.poll_interval});
        if (target_thread)
          {
            result->moveToThread (target_thread);
          }
      }
      break;

    case FlexRadioId:
      {
        // WS's own FlexRadio client: audio and PTT are the radio's (DAX
        // over the network), so there is nothing to wrap
        result.reset (new FlexRadioTransceiver {&logger_, params.network_port, params.poll_interval});
        if (target_thread)
          {
            result->moveToThread (target_thread);
          }
      }
      break;

    case CommanderId:
      {
        std::unique_ptr<TransceiverBase> basic_transceiver;
        if (PTT_method_CAT != params.ptt_type)
          {
            // we start with a dummy HamlibTransceiver object instance that can support direct PTT
            basic_transceiver.reset (new HamlibTransceiver {&logger_, params.ptt_type, params.ptt_port, params.enable_tx_inhibit});
            if (target_thread)
              {
                basic_transceiver.get ()->moveToThread (target_thread);
              }
          }

        // wrap the basic Transceiver object instance with a decorator object that talks to DX Lab Suite Commander
        result.reset (new DXLabSuiteCommanderTransceiver {&logger_, std::move (basic_transceiver), params.network_port, PTT_method_CAT == params.ptt_type, params.poll_interval});
        if (target_thread)
          {
            result->moveToThread (target_thread);
          }
      }
      break;

    case HRDId:
      {
        std::unique_ptr<TransceiverBase> basic_transceiver;
        if (PTT_method_CAT != params.ptt_type)
          {
            // we start with a dummy HamlibTransceiver object instance that can support direct PTT
            basic_transceiver.reset (new HamlibTransceiver {&logger_, params.ptt_type, params.ptt_port, params.enable_tx_inhibit});
            if (target_thread)
              {
                basic_transceiver.get ()->moveToThread (target_thread);
              }
          }

        // wrap the basic Transceiver object instance with a decorator object that talks to ham Radio Deluxe
        result.reset (new HRDTransceiver {&logger_, std::move (basic_transceiver), params.network_port, PTT_method_CAT == params.ptt_type, params.audio_source, params.poll_interval});
        if (target_thread)
          {
            result->moveToThread (target_thread);
          }
      }
      break;

#if defined (WIN32)
    case OmniRigOneId:
      {
        std::unique_ptr<TransceiverBase> basic_transceiver;
        if (PTT_method_CAT != params.ptt_type && "CAT" != params.ptt_port)
          {
            // we start with a dummy HamlibTransceiver object instance that can support direct PTT
            basic_transceiver.reset (new HamlibTransceiver {&logger_, params.ptt_type, params.ptt_port, params.enable_tx_inhibit});
            if (target_thread)
              {
                basic_transceiver.get ()->moveToThread (target_thread);
              }
          }

        // wrap the basic Transceiver object instance with a decorator object that talks to OmniRig rig one
        result.reset (new OmniRigTransceiver {&logger_, std::move (basic_transceiver), OmniRigTransceiver::One, params.ptt_type, params.ptt_port});
        if (target_thread)
          {
            result->moveToThread (target_thread);
          }
      }
      break;

    case OmniRigTwoId:
      {
        std::unique_ptr<TransceiverBase> basic_transceiver;
        if (PTT_method_CAT != params.ptt_type && "CAT" != params.ptt_port)
          {
            // we start with a dummy HamlibTransceiver object instance that can support direct PTT
            basic_transceiver.reset (new HamlibTransceiver {&logger_, params.ptt_type, params.ptt_port, params.enable_tx_inhibit});
            if (target_thread)
              {
                basic_transceiver.get ()->moveToThread (target_thread);
              }
          }

        // wrap the basic Transceiver object instance with a decorator object that talks to OmniRig rig two
        result.reset (new OmniRigTransceiver {&logger_, std::move (basic_transceiver), OmniRigTransceiver::Two, params.ptt_type, params.ptt_port});
        if (target_thread)
          {
            result->moveToThread (target_thread);
          }
      }
      break;

#if defined (WSJT_OMNIRIG2)
    case OmniRig2OneId:
    case OmniRig2TwoId:
    case OmniRig2ThreeId:
    case OmniRig2FourId:
      {
        std::unique_ptr<TransceiverBase> basic_transceiver;
        if (PTT_method_CAT != params.ptt_type && "CAT" != params.ptt_port)
          {
            // we start with a dummy HamlibTransceiver object instance that can support direct PTT
            basic_transceiver.reset (new HamlibTransceiver {&logger_, params.ptt_type, params.ptt_port, params.enable_tx_inhibit});
            if (target_thread)
              {
                basic_transceiver.get ()->moveToThread (target_thread);
              }
          }

        // map the transceiver id to the OmniRig 2.x rig number (1..4)
        auto rig_number = OmniRig2Transceiver::One;
        switch (supported_transceivers ()[params.rig_name].model_number_)
          {
          case OmniRig2TwoId: rig_number = OmniRig2Transceiver::Two; break;
          case OmniRig2ThreeId: rig_number = OmniRig2Transceiver::Three; break;
          case OmniRig2FourId: rig_number = OmniRig2Transceiver::Four; break;
          default: break;
          }

        // wrap the basic Transceiver object instance with a decorator object that talks to OmniRig 2.x
        result.reset (new OmniRig2Transceiver {&logger_, std::move (basic_transceiver), rig_number, params.ptt_type, params.ptt_port});
        if (target_thread)
          {
            result->moveToThread (target_thread);
          }
      }
      break;
#endif
#endif

    default:
      if (shared)
        {
          // N6NU: the rig server owns the rig (and the RTS/DTR PTT
          // line); WS is a NET rigctl client of it like everyone else
          start_rig_server (supported_transceivers ()[params.rig_name].model_number_, params);
          auto client = params;
          client.network_port = QString {"127.0.0.1:%1"}.arg (params.share_rig_port);
          if (PTT_method_DTR == params.ptt_type || PTT_method_RTS == params.ptt_type)
            {
              client.ptt_type = PTT_method_CAT;
            }
          // TX Inhibit stays on: WS's own PTT goes to the server by CAT and
          // the gate holds it while inhibited (Uwe, 2026-11-15). Programs that
          // key the shared rig themselves are not covered.
          client.enable_tx_inhibit = params.enable_tx_inhibit;
          result.reset (new HamlibTransceiver {&logger_, HamlibTransceiver::net_rigctl_model (), client});
        }
      else
        {
          result.reset (new HamlibTransceiver {&logger_, supported_transceivers ()[params.rig_name].model_number_, params});
        }
      if (target_thread)
        {
          result->moveToThread (target_thread);
        }
      break;
    }

  if (split_mode_emulate == params.split_mode)
    {
      // wrap the Transceiver object instance with a decorator that emulates split mode
      result.reset (new EmulateSplitTransceiver {&logger_, std::move (result)});
      if (target_thread)
        {
          result->moveToThread (target_thread);
        }
    }

  return result;
}

ENUM_QDATASTREAM_OPS_IMPL (TransceiverFactory, DataBits);
ENUM_QDATASTREAM_OPS_IMPL (TransceiverFactory, StopBits);
ENUM_QDATASTREAM_OPS_IMPL (TransceiverFactory, Handshake);
ENUM_QDATASTREAM_OPS_IMPL (TransceiverFactory, PTTMethod);
ENUM_QDATASTREAM_OPS_IMPL (TransceiverFactory, TXAudioSource);
ENUM_QDATASTREAM_OPS_IMPL (TransceiverFactory, SplitMode);

ENUM_CONVERSION_OPS_IMPL (TransceiverFactory, DataBits);
ENUM_CONVERSION_OPS_IMPL (TransceiverFactory, StopBits);
ENUM_CONVERSION_OPS_IMPL (TransceiverFactory, Handshake);
ENUM_CONVERSION_OPS_IMPL (TransceiverFactory, PTTMethod);
ENUM_CONVERSION_OPS_IMPL (TransceiverFactory, TXAudioSource);
ENUM_CONVERSION_OPS_IMPL (TransceiverFactory, SplitMode);
