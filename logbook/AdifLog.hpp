#ifndef WSJTX_LOGBOOK_ADIF_LOG_HPP
#define WSJTX_LOGBOOK_ADIF_LOG_HPP

#include <QByteArray>
#include <QString>
#include <QVector>

//! An ADIF log (.adi) read for viewing and editing, and written back.
//!
//! Every record keeps the bytes it was read from. A record that was not
//! edited is written back byte for byte, so saving a log after deleting or
//! changing a few QSOs changes only those QSOs in the file: fields this
//! program does not know, other programs' formatting, line ends and text
//! between records all stay. ADIF counts a field's length in bytes; a value
//! is shown as UTF-8 when it is valid UTF-8, else as Latin-1 (what older
//! loggers, and WS on Windows, write), and an edited value is written as
//! UTF-8.
namespace AdifLog
{
  struct Field
  {
    QByteArray name;            //!< as read ("call", "CALL" ...)
    QByteArray value;           //!< raw bytes
    QByteArray type;            //!< the optional data type letter, usually empty
  };

  struct Record
  {
    QVector<Field> fields;
    QByteArray raw;             //!< the bytes read, up to the line end after <eor>; empty once edited

    //! The value of a field (name case ignored), empty if there is none.
    QString value (QString const& name) const;
    //! Set a field; an empty value removes it. Marks the record as edited
    //! when the value changes.
    void setValue (QString const& name, QString const& value);
    //! SUBMODE if there is one (FT8, Q65 ...), else MODE (CW, MFSK ...).
    QString modeName () const;
    //! Same QSO for import: call, date, time (hhmm), band and mode.
    QString duplicateKey () const;
  };

  struct Log
  {
    QByteArray header;          //!< up to and with <eoh> and its line end; empty if the file has none
    QVector<Record> records;
    QByteArray trailing;        //!< what follows the last <eor> (an unfinished record), kept as it is
    QByteArray eol {"\r\n"};    //!< the file's line end, used for new and edited records
  };

  //! Read an ADIF file's bytes. Never fails: what cannot be read as a tag
  //! is skipped.
  Log parse (QByteArray const& bytes);

  //! The file's bytes: header, records (unedited ones as read), trailing text.
  QByteArray serialize (Log const&);

  //! One record as WS writes it: "<call:5>K1ABC <band:3>20m ... <eor>" + eol.
  QByteArray recordBytes (Record const&, QByteArray const& eol);

  //! A header for a new file (export), as WS writes it.
  QByteArray newHeader (QString const& programVersion, QByteArray const& eol);

  //! Bytes as text: UTF-8 if they are valid UTF-8, else Latin-1.
  QString decode (QByteArray const&);
}

#endif
