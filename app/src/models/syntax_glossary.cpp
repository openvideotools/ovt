// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later

#include "models/syntax_glossary.h"

#include <QFile>
#include <QStringList>

#include <algorithm>
#include <array>

namespace ovt::app {

namespace {

const QString kDash = QStringLiteral(" — ");

QString strip_markup(QString text) {
  text.remove(QLatin1Char('`'));
  text.remove(QStringLiteral("**"));
  return text.trimmed();
}

// True when the ". " at `dot` ends an abbreviation ("e.g.", "i.e.", "etc.", "vs.").
bool abbreviation_before(QStringView text, qsizetype dot) {
  static constexpr std::array<QLatin1StringView, 5> kAbbreviations = {
      QLatin1StringView("e.g"), QLatin1StringView("i.e"), QLatin1StringView("etc"), QLatin1StringView("vs"),
      QLatin1StringView("cf")};
  return std::ranges::any_of(kAbbreviations, [&](QLatin1StringView abbr) {
    const qsizetype start = dot - abbr.size();
    return start >= 0 && text.sliced(start, abbr.size()) == abbr && (start == 0 || !text.at(start - 1).isLetter());
  });
}

}  // namespace

QString SyntaxGlossary::first_sentence(QStringView definition) {
  qsizetype end = definition.size();
  for (const QLatin1StringView bracket : {QLatin1StringView(" [Spec:"), QLatin1StringView(" [OVT:")}) {
    const qsizetype at = definition.indexOf(bracket);
    if (at >= 0 && at < end) {
      end = at;
    }
  }
  bool in_code = false;
  for (qsizetype i = 0; i + 1 < end; ++i) {
    const QChar c = definition.at(i);
    if (c == QLatin1Char('`')) {
      in_code = !in_code;
    } else if (!in_code && (c == QLatin1Char('.') || c == QLatin1Char(';')) &&
               definition.at(i + 1) == QLatin1Char(' ') &&
               (c == QLatin1Char(';') || !abbreviation_before(definition, i))) {
      end = i;
      break;
    }
  }
  QString sentence = strip_markup(definition.first(end).toString());
  while (sentence.endsWith(QLatin1Char('.')) || sentence.endsWith(QLatin1Char(';'))) {
    sentence.chop(1);
  }
  return sentence.isEmpty() ? sentence : sentence + QLatin1Char('.');
}

SyntaxGlossary SyntaxGlossary::from_markdown(const QString& text) {
  SyntaxGlossary g;
  const QStringList lines = text.split(QLatin1Char('\n'));
  for (const QString& line : lines) {
    if (!line.startsWith(QLatin1String("- **"))) {
      continue;
    }
    const qsizetype term_end = line.indexOf(QLatin1String("**"), 4);
    const qsizetype dash = line.indexOf(kDash, term_end < 0 ? 0 : term_end);
    if (term_end < 0 || dash < 0) {
      continue;
    }
    const QString term = line.sliced(4, term_end - 4).trimmed();
    QString aliases = line.sliced(term_end + 2, dash - term_end - 2).trimmed();
    if (aliases.startsWith(QLatin1Char('(')) && aliases.endsWith(QLatin1Char(')'))) {
      aliases = aliases.sliced(1, aliases.size() - 2);
    }
    Entry e;
    e.key = term.toLower();
    e.key.replace(QLatin1Char(' '), QLatin1Char('_')).replace(QLatin1Char('-'), QLatin1Char('_'));
    e.definition = line.sliced(dash + kDash.size());
    e.sentence = first_sentence(e.definition);
    const int at = static_cast<int>(g.entries_.size());
    g.exact_.insert(strip_markup(term), at);
    for (const QString& alias : aliases.split(QLatin1Char(','), Qt::SkipEmptyParts)) {
      g.exact_.insert(strip_markup(alias), at);
    }
    g.entries_.push_back(std::move(e));
  }
  return g;
}

const SyntaxGlossary& SyntaxGlossary::embedded() {
  static const SyntaxGlossary glossary = [] {
    QFile file(QStringLiteral(":/qt/qml/OvtStudio/glossary.md"));
    return file.open(QIODevice::ReadOnly) ? from_markdown(QString::fromUtf8(file.readAll())) : SyntaxGlossary{};
  }();
  return glossary;
}

QString SyntaxGlossary::sentence(QStringView element) const {
  if (const qsizetype bracket = element.indexOf(QLatin1Char('[')); bracket >= 0) {
    element = element.first(bracket);
  }
  if (element.isEmpty()) {
    return {};
  }
  const QString name = element.toString();
  if (const auto it = exact_.constFind(name); it != exact_.cend()) {
    return entries_[static_cast<std::size_t>(*it)].sentence;
  }
  const QString quoted = QLatin1Char('`') + name + QLatin1Char('`');
  const Entry* best = nullptr;
  for (const Entry& e : entries_) {
    if (e.key.size() < name.size() && name.startsWith(e.key) && name.at(e.key.size()) == QLatin1Char('_') &&
        e.definition.contains(quoted) && (best == nullptr || e.key.size() > best->key.size())) {
      best = &e;
    }
  }
  return best == nullptr ? QString() : best->sentence;
}

}  // namespace ovt::app
