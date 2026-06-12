// Copyright 2026 Dolphin Emulator Project / Warp World
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <QColor>
#include <QIcon>
#include <QPainter>
#include <QPen>
#include <QPixmap>

#include "Core/CrowdControl.h"
#include "DolphinQt/Resources.h"

// Windows title bars cannot render colored emoji reliably. Overlay a large colored badge on
// the app icon (bottom-right) so red/yellow/green status is visible in the title bar.
inline QIcon GetCrowdControlStatusIcon(CrowdControl::ConnectionStatus status)
{
  if (status == CrowdControl::ConnectionStatus::Inactive)
    return Resources::GetAppIcon();

  constexpr int icon_size = 128;
  const QPixmap base = Resources::GetAppIcon().pixmap(icon_size, icon_size);
  QPixmap result(base.size());
  result.fill(Qt::transparent);

  QPainter painter(&result);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.drawPixmap(0, 0, base);

  QColor dot;
  switch (status)
  {
  case CrowdControl::ConnectionStatus::Disconnected:
    dot = QColor(220, 50, 50);
    break;
  case CrowdControl::ConnectionStatus::Connecting:
    dot = QColor(230, 200, 40);
    break;
  case CrowdControl::ConnectionStatus::Connected:
    dot = QColor(50, 190, 70);
    break;
  default:
    return Resources::GetAppIcon();
  }

  // Large badge anchored to the bottom-right so the dolphin stays visible in the top-left.
  constexpr int dot_size = 70;
  constexpr int dot_inset = 3;
  painter.setBrush(dot);
  painter.setPen(QPen(Qt::black, 2));
  painter.drawEllipse(base.width() - dot_size - dot_inset, base.height() - dot_size - dot_inset,
                      dot_size, dot_size);
  painter.end();

  return QIcon(result);
}
