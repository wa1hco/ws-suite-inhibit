// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "FlexDiscovery.h"

#include "FlexRadioDevice.h"

bool flexParseDiscovery(const QByteArray& datagram, const QHostAddress& sender, FlexRadioFound& found)
{
  FlexRadioDevice::RadioInfo ri;
  if (!FlexRadioDevice::parseDiscovery(datagram, sender, ri)) return false;
  found.ip = ri.ip;
  found.label = ri.label();
  return true;
}
