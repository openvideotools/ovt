// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/analysis_host.h"

#include <utility>

namespace ovt::app {

void AnalysisHost::attach(JobsModel* jobs, FrameAnalyzer* analyzer, const QString& owner) {
  store_ = std::make_unique<FrameAnalysisStore>(jobs, analyzer, owner);
  Q_EMIT storeChanged();
}

void AnalysisHost::detach() {
  if (store_) {
    store_.reset();
    Q_EMIT storeChanged();
  }
}

void AnalysisHost::analyseFrame(int decode_index) {
  if (store_) {
    FrameId frame;
    frame.decode_index = decode_index;
    store_->setCurrentFrame(frame);
    store_->request(frame, /*immediate=*/true);
  }
}

void AnalysisHost::reanalyseFrame(int decode_index) {
  if (store_) {
    FrameId frame;
    frame.decode_index = decode_index;
    store_->setCurrentFrame(frame);
    if (store_->contains(frame)) {
      store_->reanalyse(frame);
    } else {
      store_->request(frame, /*immediate=*/true);
    }
  }
}

void AnalysisHost::setCurrentFrame(int decode_index) {
  if (store_) {
    FrameId frame;
    frame.decode_index = decode_index;
    store_->setCurrentFrame(frame);
  }
}

}  // namespace ovt::app
