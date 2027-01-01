// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// See android_content.h. The JNI half is built into Android builds only; the guard (the compiler's own macro) keeps
// the host-side clang-tidy job, which has no Android Qt headers, from parsing it, as in platform_android.cpp.

#include "platform/android_content.h"

#if defined(__ANDROID__)
#include <QJniEnvironment>
#include <QJniObject>
#endif

namespace ovt::app {

bool isContentUri(const QString& path) {
  return path.startsWith(QLatin1String("content://"));
}

namespace {

#if defined(__ANDROID__)
// ContentFds.<method>(uri) -> descriptor; QJniObject attaches a job thread to the VM, and Qt's class loader finds the
// app's classes from any thread.
int callContentFds(const char* method, const QString& uri) {
  const QJniObject juri = QJniObject::fromString(uri);
  const jint fd = QJniObject::callStaticMethod<jint>("org/openvideotools/studio/ContentFds", method,
                                                     "(Ljava/lang/String;)I", juri.object<jstring>());
  QJniEnvironment env;
  if (env.checkAndClearExceptions()) {
    return -1;
  }
  return static_cast<int>(fd);
}
#endif

}  // namespace

int openContentFd(const QString& uri) {
#if defined(__ANDROID__)
  return callContentFds("openReadFd", uri);
#else
  static_cast<void>(uri);
  return -1;
#endif
}

int openContentWriteFd(const QString& uri) {
#if defined(__ANDROID__)
  return callContentFds("openWriteFd", uri);
#else
  static_cast<void>(uri);
  return -1;
#endif
}

}  // namespace ovt::app
