// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "logfile.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTimer>

#include <cstdio>

#ifdef Q_OS_WIN
#include <io.h>
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace wsmaplog {

namespace {

constexpr qint64 kMaxBytes = 20 * 1024 * 1024;

#ifdef Q_OS_WIN
const char* const kNull = "NUL";
#else
const char* const kNull = "/dev/null";
#endif

QString g_path;
bool g_userTarget = false;      // stderr had a target at startup: leave it alone
bool g_active = false;
QTimer* g_sizeCheck = nullptr;

// A console, a file or a pipe somebody set up.
bool stderrHasTarget()
{
#ifdef Q_OS_WIN
  HANDLE const h = GetStdHandle(STD_ERROR_HANDLE);
  if (!h || h == INVALID_HANDLE_VALUE) return false;
  DWORD const type = GetFileType(h);
  return type == FILE_TYPE_DISK || type == FILE_TYPE_PIPE || type == FILE_TYPE_CHAR;
#else
  struct stat st;
  return isatty(2) || (fstat(2, &st) == 0 && S_ISREG(st.st_mode));
#endif
}

// Point the stderr stream and descriptor 2 at file: the Fortran runtime
// writes to the descriptor directly.
bool redirect(const char* file, const char* mode)
{
  std::fflush(stderr);
  if (!std::freopen(file, mode, stderr)) return false;
  std::setvbuf(stderr, nullptr, _IONBF, 0);
#ifdef Q_OS_WIN
  int const fd = _fileno(stderr);
  if (fd >= 0 && fd != 2) _dup2(fd, 2);
  SetStdHandle(STD_ERROR_HANDLE, reinterpret_cast<HANDLE>(_get_osfhandle(2)));
#else
  int const fd = fileno(stderr);
  if (fd >= 0 && fd != 2) dup2(fd, 2);
#endif
  return true;
}

// The previous file becomes wsmap.log.1, and a new one starts with a header.
bool openFresh()
{
  QString const previous = g_path + QStringLiteral(".1");
  QFile::remove(previous);
  QFile::rename(g_path, previous);
  if (!redirect(QFile::encodeName(g_path).constData(), "w")) return false;
  std::fprintf(stderr, "[log] %s WS-MAP %s, %s\n",
               QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toUtf8().constData(),
               QCoreApplication::applicationVersion().toUtf8().constData(),
               QDir::toNativeSeparators(g_path).toUtf8().constData());
  return true;
}

}  // namespace

void setPath(QString const& path)
{
  g_path = path;
  g_userTarget = stderrHasTarget();
}

QString path() { return g_path; }

bool active() { return g_active; }

bool start()
{
  if (g_active) return true;
  if (g_path.isEmpty() || g_userTarget || !openFresh()) return false;
  g_active = true;
  if (!g_sizeCheck) {
    g_sizeCheck = new QTimer(QCoreApplication::instance());
    QObject::connect(g_sizeCheck, &QTimer::timeout, [] {
      if (!g_active || QFileInfo(g_path).size() <= kMaxBytes) return;
      redirect(kNull, "w");                 // Windows renames no open file
      if (!openFresh()) g_active = false;
    });
    g_sizeCheck->start(60000);
  }
  return true;
}

void stop()
{
  if (!g_active) return;
  std::fprintf(stderr, "[log] %s log switched off\n",
               QDateTime::currentDateTimeUtc().toString(Qt::ISODate).toUtf8().constData());
  redirect(kNull, "w");
  g_active = false;
}

}  // namespace wsmaplog
