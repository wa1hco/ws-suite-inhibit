#include "AdifLog.hpp"

#include <QDateTime>
#include <QStringList>

namespace AdifLog
{
  namespace
  {
    bool tagChar (char c)
    {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    }

    bool validUtf8 (QByteArray const& bytes)
    {
      int i = 0;
      int const n = bytes.size ();
      while (i < n)
        {
          auto const c = static_cast<unsigned char> (bytes[i]);
          int follow = 0;
          if (c < 0x80) follow = 0;
          else if (c >= 0xC2 && c <= 0xDF) follow = 1;
          else if (c >= 0xE0 && c <= 0xEF) follow = 2;
          else if (c >= 0xF0 && c <= 0xF4) follow = 3;
          else return false;
          if (i + follow >= n && follow) return false;
          for (int k = 1; k <= follow; ++k)
            if ((static_cast<unsigned char> (bytes[i + k]) & 0xC0) != 0x80) return false;
          i += follow + 1;
        }
      return true;
    }

    // a tag at lt: "<NAME>", "<NAME:LENGTH>" or "<NAME:LENGTH:TYPE>"
    struct Tag
    {
      bool ok {false};
      QByteArray name;
      int length {-1};          // -1: no length
      QByteArray type;
      int end {0};              // just after '>'
    };

    Tag readTag (QByteArray const& bytes, int lt)
    {
      Tag tag;
      int const gt = bytes.indexOf ('>', lt + 1);
      if (gt < 0) return tag;
      auto const inner = bytes.mid (lt + 1, gt - lt - 1);
      auto const parts = inner.split (':');
      if (parts.isEmpty () || parts[0].isEmpty () || parts.size () > 3) return tag;
      for (char c : parts[0]) if (!tagChar (c)) return tag;
      if (parts.size () >= 2)
        {
          bool ok = false;
          tag.length = parts[1].toInt (&ok);
          if (!ok || tag.length < 0) return tag;
          for (char c : parts[1]) if (c < '0' || c > '9') return tag;
        }
      if (parts.size () == 3)
        {
          if (parts[2].size () != 1) return tag;
          tag.type = parts[2];
        }
      tag.name = parts[0];
      tag.end = gt + 1;
      tag.ok = true;
      return tag;
    }

    int skipLineEnd (QByteArray const& bytes, int position)
    {
      if (position < bytes.size () && bytes[position] == '\r') ++position;
      if (position < bytes.size () && bytes[position] == '\n') ++position;
      return position;
    }
  }

  QString decode (QByteArray const& bytes)
  {
    return validUtf8 (bytes) ? QString::fromUtf8 (bytes) : QString::fromLatin1 (bytes);
  }

  QString Record::value (QString const& name) const
  {
    for (auto const& field : fields)
      if (QString::fromLatin1 (field.name).compare (name, Qt::CaseInsensitive) == 0)
        return decode (field.value);
    return {};
  }

  void Record::setValue (QString const& name, QString const& value)
  {
    for (int i = 0; i < fields.size (); ++i)
      if (QString::fromLatin1 (fields[i].name).compare (name, Qt::CaseInsensitive) == 0)
        {
          if (decode (fields[i].value) == value) return;
          if (value.isEmpty ()) fields.remove (i);
          else
            {
              fields[i].value = value.toUtf8 ();
              fields[i].type.clear ();
            }
          raw.clear ();
          return;
        }
    if (value.isEmpty ()) return;
    fields.append ({name.toLower ().toLatin1 (), value.toUtf8 (), {}});
    raw.clear ();
  }

  QString Record::modeName () const
  {
    auto const submode = value ("SUBMODE").trimmed ();
    return submode.isEmpty () ? value ("MODE").trimmed () : submode;
  }

  QString Record::duplicateKey () const
  {
    return QStringList {value ("CALL").trimmed (), value ("QSO_DATE").trimmed (),
                        value ("TIME_ON").trimmed ().left (4), value ("BAND").trimmed (),
                        modeName ()}.join (QLatin1Char {'|'}).toUpper ();
  }

  Log parse (QByteArray const& bytes)
  {
    Log log;
    log.eol = bytes.contains ("\r\n") || !bytes.contains ('\n') ? QByteArray {"\r\n"} : QByteArray {"\n"};
    int const n = bytes.size ();

    // the header ends at an <eoh> met before any <eor>; a file without one
    // starts with its first record
    int position = 0;
    int start = 0;
    while (true)
      {
        int const lt = bytes.indexOf ('<', position);
        if (lt < 0) break;
        auto const tag = readTag (bytes, lt);
        if (!tag.ok) {position = lt + 1; continue;}
        if (tag.name.toUpper () == "EOR") break;
        if (tag.name.toUpper () == "EOH")
          {
            start = skipLineEnd (bytes, tag.end);
            log.header = bytes.left (start);
            break;
          }
        position = tag.length >= 0 ? qMin (n, tag.end + tag.length) : tag.end;
      }

    Record record;
    position = start;
    int recordStart = start;
    while (true)
      {
        int const lt = bytes.indexOf ('<', position);
        if (lt < 0) break;
        auto const tag = readTag (bytes, lt);
        if (!tag.ok) {position = lt + 1; continue;}
        auto const upper = tag.name.toUpper ();
        if (upper == "EOR")
          {
            int const end = skipLineEnd (bytes, tag.end);
            if (!record.fields.isEmpty ())
              {
                record.raw = bytes.mid (recordStart, end - recordStart);
                log.records.append (record);
              }
            else
              {
                // an empty record: its bytes go with the next one
                position = end;
                continue;
              }
            record = Record {};
            recordStart = position = end;
            continue;
          }
        if (tag.length >= 0 && upper != "EOH")
          {
            int const length = qMin (tag.length, n - tag.end);
            record.fields.append ({tag.name, bytes.mid (tag.end, length), tag.type});
            position = tag.end + length;
          }
        else position = tag.end;
      }
    if (recordStart < n) log.trailing = bytes.mid (recordStart);
    return log;
  }

  QByteArray recordBytes (Record const& record, QByteArray const& eol)
  {
    QByteArray out;
    for (auto const& field : record.fields)
      {
        out += '<' + field.name + ':' + QByteArray::number (field.value.size ());
        if (!field.type.isEmpty ()) out += ':' + field.type;
        out += '>' + field.value + ' ';
      }
    out += "<eor>" + eol;
    return out;
  }

  QByteArray serialize (Log const& log)
  {
    QByteArray out {log.header};
    for (auto const& record : log.records)
      out += record.raw.isEmpty () ? recordBytes (record, log.eol) : record.raw;
    out += log.trailing;          // an unfinished record, or white space
    return out;
  }

  QByteArray newHeader (QString const& programVersion, QByteArray const& eol)
  {
    auto const ts = QDateTime::currentDateTimeUtc ().toString ("yyyyMMdd HHmmss").toLatin1 ();
    auto const version = programVersion.toUtf8 ();
    return "ADIF Export" + eol
      + "<adif_ver:5>3.1.8" + eol
      + "<created_timestamp:15>" + ts + eol
      + "<programid:2>WS" + eol
      + "<programversion:" + QByteArray::number (version.size ()) + '>' + version + eol
      + "<eoh>" + eol;
  }
}
