#ifndef DISPLAY_MANUAL_HPP__
#define DISPLAY_MANUAL_HPP__

#include <QObject>

#include "pimpl_h.hpp"

class QNetworkAccessManager;
class QDir;
class QUrl;
class QString;

class DisplayManual
  : public QObject
{
public:
  DisplayManual (QNetworkAccessManager *, QObject * = nullptr);
  ~DisplayManual ();
  // open <name_we>_<lang>.html, falling back to <name_we>_<language>.html
  // (lang without the country) and then to <name_we>_en.html; a fragment
  // of url (the chapter) is kept
  void display_html_url (QUrl const& url, QString const& name_we, QString const& lang);
  void display_html_file (QDir const& dir, QString const& name_we, QString const& lang);
  // the language picked in WS's Language menu, read (only) from the ini of
  // the WS instance <rig_name>; with no rig name, or none picked there, from
  // the WS ini saved last (default or any instance: the WS in use); "en"
  // when there is none, as WS itself. For WS-MAP and EME65, which have no
  // Language menu of their own.
  static QString ws_ui_language (QString const& rig_name = QString {});

private:
  class impl;
  pimpl<impl> m_;
};

#endif
