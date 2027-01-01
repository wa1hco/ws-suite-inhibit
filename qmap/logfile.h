// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// WS-MAP's diagnostics - the radio connection ([Flex]), the SDR inputs and
// the decoders' period summaries - all go to stderr, which a program started
// from the Start menu does not have. This sends stderr (Qt, C and the
// Fortran decoder alike) to wsmap.log beside all_qmap.txt, keeps the previous
// session as wsmap.log.1 and starts a new file past 20 MB. File > Write log
// file switches it, live.
#ifndef WSMAP_LOGFILE_H
#define WSMAP_LOGFILE_H

#include <QString>

namespace wsmaplog {

// Where the log goes. Call once at startup, before start(); it also notes
// whether stderr already had a target of its own.
void setPath(QString const& path);
QString path();

// Send stderr to the log. False, and nothing changed, when stderr already went
// to a console, a file or a pipe when WS-MAP started (a terminal, a start
// script's 2>): that target is left alone.
bool start();

// Stop writing: stderr goes nowhere again.
void stop();

bool active();

}  // namespace wsmaplog

#endif // WSMAP_LOGFILE_H
