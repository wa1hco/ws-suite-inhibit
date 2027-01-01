// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
//
// The FlexRadio discovery broadcast (UDP 4992) for code that must not see
// the driver header: WS's Settings dialog lists the radios on the LAN in
// its port box. C++11.
#ifndef FLEXDISCOVERY_H
#define FLEXDISCOVERY_H

#include <QByteArray>
#include <QHostAddress>
#include <QString>

struct FlexRadioFound
{
  QString ip;
  QString label;   // "FLEX-8600 "Garage"  192.168.0.155  (In_Use by RYZEN)"
};

constexpr quint16 kFlexDiscoveryPort = 4992;

// One discovery datagram -> the radio it announces. False when it is not one.
bool flexParseDiscovery(const QByteArray& datagram, const QHostAddress& sender, FlexRadioFound& found);

#endif // FLEXDISCOVERY_H
