// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// SyntaxGlossary (chapter 11 §11.3.4, chapter 04 FR-SYN-017; WI-1.457): the one-sentence glossary definition of a
// syntax element, for the Syntax panel's tooltip. The source is docs/spec/02-glossary.md, embedded in the app as
// the resource glossary.md; each `- **Term** (aliases) — definition. [Spec: …]` line is one entry.
//
// SPEC-ASSUMPTION(#848): which entry belongs to an element and what "one sentence" is. An element gets an entry when
// (a) the term or one of its aliases equals the name, or else (b) the term, lower-cased with spaces and '-' as '_',
// is a prefix of the name at a '_' boundary and the definition names the element in backticks (`chroma_format_idc`
// → "Chroma format"). The sentence is the definition up to the first ". " or "; " outside backticks (or the
// [Spec:/[OVT: bracket), with the Markdown markup removed.

#ifndef OVT_APP_MODELS_SYNTAX_GLOSSARY_H
#define OVT_APP_MODELS_SYNTAX_GLOSSARY_H

#include <QHash>
#include <QString>
#include <QStringView>

#include <cstddef>
#include <vector>

namespace ovt::app {

class SyntaxGlossary {
 public:
  // Indexes the entries of a glossary in the 02-glossary.md layout.
  [[nodiscard]] static SyntaxGlossary from_markdown(const QString& text);
  // The glossary embedded in the app (:/qt/qml/OvtStudio/glossary.md), parsed on first use; empty without it.
  [[nodiscard]] static const SyntaxGlossary& embedded();

  // The definition sentence for a syntax element (an `[i]` suffix is ignored); empty when there is none.
  [[nodiscard]] QString sentence(QStringView element) const;
  [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }

  // The first sentence of a definition, markup removed (exposed for the tests).
  [[nodiscard]] static QString first_sentence(QStringView definition);

 private:
  struct Entry {
    QString key;         // term, lower-cased, spaces and '-' as '_'
    QString definition;  // the raw definition text (backticks kept)
    QString sentence;
  };
  std::vector<Entry> entries_;
  QHash<QString, int> exact_;  // term and aliases as written → entry
};

}  // namespace ovt::app

#endif  // OVT_APP_MODELS_SYNTAX_GLOSSARY_H
