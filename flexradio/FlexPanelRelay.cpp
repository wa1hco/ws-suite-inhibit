// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Andreas Junge, N6NU
#include "FlexPanelRelay.h"

#include <QCoreApplication>

FlexPanelRelay::FlexPanelRelay()
{
  qRegisterMetaType<FlexPanelState>("FlexPanelState");   // crosses from the rig thread
}

FlexPanelRelay* FlexPanelRelay::instance()
{
  // Created on first use; owned by the application so it outlives the rig
  // thread's last publish and is gone with the GUI.
  static FlexPanelRelay* relay = nullptr;
  if (!relay) {
    relay = new FlexPanelRelay;
    if (QCoreApplication::instance()) {
      relay->moveToThread(QCoreApplication::instance()->thread());
      relay->setParent(QCoreApplication::instance());
    }
  }
  return relay;
}
