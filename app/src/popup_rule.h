// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The popup rule of the NATIVE picture (chapter 11 §11.5.5 item 3), shared by NativeSurfaceHost and the Android shell
// (Platform.popupHidesPicture). Header-only, so that every target that needs it gets it without another library.
//
//   - Desktop (SPEC-ASSUMPTION(#702)): only an item of Overlay.overlay that overlaps the picture counts.
//   - Android (`any_popup`, WI-A.454): any shown item counts (a Popup, Menu, Dialog, a modal dimmer), wherever it is;
//     SPEC-ASSUMPTION(#1764): a ToolTip counts only when it overlaps the picture, so a hover tip never switches the
//     picture's brightness.
//
// A popup's item in the overlay has the popup as its QObject parent (QQuickPopupItem), which is how a ToolTip is told
// apart. `picture` and the items' rects are in scene coordinates (the overlay fills the window).

#ifndef OVT_APP_POPUP_RULE_H
#define OVT_APP_POPUP_RULE_H

#include <QObject>
#include <QQuickItem>
#include <QRectF>

#include <algorithm>

namespace ovt::app {

inline bool popup_hides_picture(const QQuickItem* overlay, const QRectF& picture, bool any_popup) {
  if (overlay == nullptr) {
    return false;
  }
  const QList<QQuickItem*> children = overlay->childItems();
  return std::ranges::any_of(children, [&picture, any_popup](const QQuickItem* item) {
    if (!item->isVisible() || item->width() <= 0 || item->height() <= 0) {
      return false;
    }
    const QObject* owner = item->parent();
    const bool tool_tip = owner != nullptr && owner->inherits("QQuickToolTip");
    if (any_popup && !tool_tip) {
      return true;
    }
    const QRectF rect = item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
    // An empty picture rect (not laid out yet) counts every popup as over it, as the desktop rule always did.
    return picture.isEmpty() || rect.intersects(picture);
  });
}

}  // namespace ovt::app

#endif  // OVT_APP_POPUP_RULE_H
