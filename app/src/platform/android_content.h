// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// `content://` documents for the file-open chain on Android (WI-A.452b; chapter 11 §11.5.6).

#ifndef OVT_APP_PLATFORM_ANDROID_CONTENT_H
#define OVT_APP_PLATFORM_ANDROID_CONTENT_H

#include <QString>

namespace ovt::app {

// True for a `content://` URI (the form a Storage Access Framework document keeps in the Project, §11.2.6).
[[nodiscard]] bool isContentUri(const QString& path);

// A read descriptor of the `content://` document `uri`, owned by the caller, or -1 when it cannot be opened or is not a
// regular file. Android only (ContentFds.openReadFd through JNI; any thread); -1 elsewhere.
[[nodiscard]] int openContentFd(const QString& uri);

// A write descriptor of the `content://` document `uri` (truncated), owned by the caller, or -1 when it cannot be opened
// (WI-A.452c: ContentFds.openWriteFd through JNI; any thread). Android only; -1 elsewhere.
[[nodiscard]] int openContentWriteFd(const QString& uri);

}  // namespace ovt::app

#endif  // OVT_APP_PLATFORM_ANDROID_CONTENT_H
