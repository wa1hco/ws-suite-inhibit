// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// Who is running on an Instance ID (1..4): WS-MAP, EME65 and the WS instances
// connected to them sign in here once a second, and WS lists them under
// Decode > WS-MAP/EME65 source.
//
// A shared memory segment of its own per ID, "mem_ws_running_<ID>": the
// segments that carry the data (mem_qmap ...) are cleared when a WS connects,
// so WS must not open those of a source it does not use. Reading this one
// disturbs nobody. Header only, used by all three programs.
#ifndef WS_SOURCE_PRESENCE_HPP__
#define WS_SOURCE_PRESENCE_HPP__

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QList>
#include <QSharedMemory>
#include <QString>

#include <cstring>

namespace source_presence
{
  enum Kind {Source = 1, Ws = 2};         // WS-MAP or EME65; a connected WS
  enum Flag {SendsNothing = 1};           // EME65 with "Send data to WS" off

  struct Entry
  {
    int  pid;                             // 0 = free
    int  kind;
    int  alive;                           // seconds since the epoch, low 31 bits
    int  flags;
    char name[64];                        // UTF-8, "EME65 - 432"
  };
  struct Layout {Entry e[8];};

  inline int now () {return int (QDateTime::currentSecsSinceEpoch () & 0x7fffffff);}
  inline bool fresh (Entry const& e, int t) {return e.pid && t - e.alive >= -5 && t - e.alive <= 5;}
  inline QString key (int id) {return QString {"mem_ws_running_%1"}.arg (id);}

  // Our own entry. Call publish() often; it writes once a second.
  class Publisher
  {
  public:
    ~Publisher () {withdraw ();}

    void publish (int id, Kind kind, QString const& name, int flags = 0)
    {
      int const t = now ();
      if (id == id_ && t == last_ && flags == flags_) return;
      if (id != id_)
        {
          withdraw ();
          shm_.setKey (key (id));
          if (!shm_.attach () && !shm_.create (sizeof (Layout))) shm_.attach ();
        }
      id_ = id;
      last_ = t;
      flags_ = flags;
      if (!shm_.isAttached () || shm_.size () < int (sizeof (Layout)) || !shm_.lock ()) return;
      auto * const l = static_cast<Layout *> (shm_.data ());
      Entry * const mine = find (l, t);
      if (mine)
        {
          Entry e;
          std::memset (&e, 0, sizeof e);
          e.pid = int (QCoreApplication::applicationPid ());
          e.kind = kind;
          e.alive = t;
          e.flags = flags;
          QByteArray const n = name.toUtf8 ().left (int (sizeof e.name) - 1);
          std::memcpy (e.name, n.constData (), size_t (n.size ()));
          *mine = e;
        }
      shm_.unlock ();
    }

    void withdraw ()
    {
      if (shm_.isAttached ())
        {
          if (shm_.size () >= int (sizeof (Layout)) && shm_.lock ())
            {
              auto * const l = static_cast<Layout *> (shm_.data ());
              for (Entry& e : l->e)
                if (e.pid == int (QCoreApplication::applicationPid ())) std::memset (&e, 0, sizeof e);
              shm_.unlock ();
            }
          shm_.detach ();
        }
      id_ = 0;
    }

  private:
    static Entry * find (Layout * l, int t)    // our entry, else a free or dead one
    {
      for (Entry& e : l->e) if (e.pid == int (QCoreApplication::applicationPid ())) return &e;
      for (Entry& e : l->e) if (!fresh (e, t)) return &e;
      return nullptr;
    }

    QSharedMemory shm_;
    int id_ {0};
    int last_ {0};
    int flags_ {0};
  };

  // The programs running on `id` now, without ourselves.
  inline QList<Entry> running (int id)
  {
    QList<Entry> found;
    QSharedMemory shm {key (id)};
    if (!shm.attach (QSharedMemory::ReadOnly)) return found;     // nobody there
    if (shm.size () < int (sizeof (Layout)) || !shm.lock ()) return found;
    Layout l;
    std::memcpy (&l, shm.constData (), sizeof l);
    shm.unlock ();
    int const t = now ();
    for (Entry& e : l.e)
      if (fresh (e, t) && e.pid != int (QCoreApplication::applicationPid ()))
        {
          e.name[sizeof e.name - 1] = 0;
          found << e;
        }
    return found;
  }
}

#endif
