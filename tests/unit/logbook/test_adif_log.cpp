// Unit tests of logbook/AdifLog: reading, editing and writing back an ADIF log.
#include "logbook/AdifLog.hpp"

#include <cstdio>

namespace
{
  int failures = 0;

  void check (bool ok, char const * what)
  {
    if (!ok)
      {
        ++failures;
        std::printf ("FAILED: %s\n", what);
      }
  }

  QByteArray const wsLog {
    "ADIF Export\r\n<adif_ver:5>3.1.8\r\n<created_timestamp:15>20261221 120000\r\n"
    "<programid:6>WSJT-X\r\n<programversion:5>3.3.0\r\n<eoh>\r\n"
    "<call:6>DL1ABC <gridsquare:4>JO62 <mode:3>FT8 <rst_sent:3>-10 <rst_rcvd:3>-12 "
    "<qso_date:8>20261220 <time_on:6>101500 <qso_date_off:8>20261220 <time_off:6>101600 "
    "<band:3>20m <freq:9>14.075500 <station_callsign:4>N6NU <my_gridsquare:6>CM87ab "
    "<comment:12>a <eor> here <eor>\r\n"
    "<call:5>K1ABC <mode:4>MFSK <submode:3>Q65 <qso_date:8>20261221 <time_on:6>003000 "
    "<band:2>2m <name:6>J\xfcrgen <eor>\r\n"
    "\r\n"
    "<call:5>W1AW  <mode:2>CW <qso_date:8>20261221 <time_on:4>0100 <band:3>40m "
    "<name:7>J\xc3\xbcrgen <sat_name:3:S>AO7 <eor>\r\n"};
}

int main ()
{
  auto log = AdifLog::parse (wsLog);
  check (log.records.size () == 3, "three records");
  check (log.header.endsWith ("<eoh>\r\n"), "header with its line end");
  check (log.eol == "\r\n", "CRLF detected");
  check (AdifLog::serialize (log) == wsLog, "unchanged log written back byte for byte");

  auto const& r0 = log.records[0];
  check (r0.value ("CALL") == "DL1ABC", "call");
  check (r0.value ("comment") == "a <eor> here", "\"<eor>\" inside a value is text");
  check (r0.modeName () == "FT8", "mode without submode");
  check (log.records[1].modeName () == "Q65", "submode wins");
  check (log.records[1].value ("NAME") == QString::fromUtf8 ("J\xc3\xbcrgen"), "Latin-1 value");
  check (log.records[2].value ("NAME") == QString::fromUtf8 ("J\xc3\xbcrgen"), "UTF-8 value");
  check (log.records[2].value ("CALL") == "W1AW ", "length counts, trailing space kept");
  check (log.records[2].fields.last ().type == "S", "type letter kept");
  check (r0.duplicateKey () == "DL1ABC|20261220|1015|20M|FT8", "duplicate key");

  // editing one record changes only that record's bytes
  log.records[1].setValue ("GRIDSQUARE", "FN42");
  log.records[1].setValue ("NAME", QString::fromUtf8 ("J\xc3\xbcrgen"));   // same text: stays as read
  check (!log.records[0].raw.isEmpty () && !log.records[2].raw.isEmpty (), "others untouched");
  check (log.records[1].raw.isEmpty (), "edited record regenerated");
  auto const written = AdifLog::serialize (log);
  check (written.contains ("<gridsquare:4>FN42 <eor>\r\n"), "new field appended, CRLF");
  check (written.contains ("<name:7>J\xc3\xbcrgen "), "edited record writes UTF-8 with byte length");
  check (written.startsWith (wsLog.left (wsLog.indexOf ("<call:5>K1ABC"))), "first part unchanged");
  auto const again = AdifLog::parse (written);
  check (again.records.size () == 3 && again.records[1].value ("GRIDSQUARE") == "FN42", "written log reads back");
  check (again.records[1].value ("NAME") == log.records[1].value ("NAME"), "name survives the rewrite");

  // removing a field, deleting a record
  log.records[0].setValue ("COMMENT", QString {});
  check (log.records[0].value ("COMMENT").isEmpty () && log.records[0].raw.isEmpty (), "field removed");
  log.records.remove (2);
  auto const shorter = AdifLog::parse (AdifLog::serialize (log));
  check (shorter.records.size () == 2 && !AdifLog::serialize (log).contains ("W1AW"), "record deleted");

  // no header; LF line ends; an unfinished record at the end
  auto const bare = AdifLog::parse ("<call:4>N6NU <band:2>6m <eor>\n<call:5>K9XX <band:2>2m ");
  check (bare.header.isEmpty () && bare.records.size () == 1 && bare.eol == "\n", "no header, LF");
  check (bare.trailing == "<call:5>K9XX <band:2>2m ", "unfinished record kept");
  check (AdifLog::serialize (bare) == "<call:4>N6NU <band:2>6m <eor>\n<call:5>K9XX <band:2>2m ", "bare log written back");

  // garbage and a length past the end never crash
  auto const junk = AdifLog::parse ("x < y <call:2>AB <bad tag> <:3>abc <eor><foo:-1><band:99>2m");
  check (junk.records.size () == 1 && junk.records[0].fields.size () == 1, "junk: one record, one field");
  check (junk.trailing == "<foo:-1><band:99>2m", "junk: length past the end");
  auto const empty = AdifLog::parse (QByteArray {});
  check (empty.records.isEmpty () && AdifLog::serialize (empty).isEmpty (), "empty file");

  // export header
  auto const header = AdifLog::newHeader ("3.3.0.261221d", "\r\n");
  auto const exported = AdifLog::parse (header + AdifLog::recordBytes (r0, "\r\n"));
  check (exported.header == header && exported.records.size () == 1, "export header + record");
  check (exported.records[0].value ("TIME_ON") == "101500", "exported record reads back");

  if (failures) std::printf ("test_adif_log: %d failure(s)\n", failures);
  else std::printf ("test_adif_log: all checks passed\n");
  return failures ? 1 : 0;
}
