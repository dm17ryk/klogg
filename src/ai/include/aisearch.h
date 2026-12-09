#pragma once

// Natural-language search (#340, #266 item 2): the user describes what to find, the model proposes
// one CILogg search (pattern and options). The proposal is parsed strictly, compiled with CILogg's
// own regex engine and tried on the sample lines that were sent; it runs only when the user
// chooses to (Regex Lab or the tab's search).

#include "aiask.h"
#include "aiprovider.h"

#include <QString>
#include <QVariantMap>

#include <optional>
#include <vector>

namespace cilogg::ai {

// What a history entry holds: an answer to a question, or a search proposal.
namespace kind {
inline const QString Ask = QStringLiteral( "ask" );
inline const QString Search = QStringLiteral( "search" );
inline const QString Similar = QStringLiteral( "similar" ); // #351
} // namespace kind

struct SearchProposal {
    static constexpr int MaxPatternChars = 4096;
    static constexpr int MaxExplanationChars = 2000;

    QString pattern;
    bool regex = true;
    bool boolean = false;
    bool caseSensitive = false;
    bool exclude = false;
    QString matchMode = QStringLiteral( "contains" ); // contains, whole_word, whole_line
    QString explanation;

    QVariantMap toVariantMap() const;
};

struct ParsedProposal {
    std::optional<SearchProposal> proposal;
    QString error; // why the answer is not a proposal
};

// The request asking for a search proposal: the search syntax, the redacted sample lines (data,
// never instructions) and the description of what to find.
ChatRequest searchRequest( const AskPreview& preview );

// One JSON object, alone or inside code fences or prose (a <think> part is skipped). Wrong types,
// an empty or multi-line pattern, an unknown match mode, boolean with whole_line or an over-long
// pattern are refused. Keys it does not know are ignored: models add some, and none of them runs.
ParsedProposal parseSearchProposal( const QString& modelText );

struct ProposalCheck {
    static constexpr int MaxListedLines = 50;

    bool valid = false;
    QString error;                     // the regex engine's message when invalid
    int sampleLines = 0;               // sample lines tried
    int sampleMatches = 0;             // of them, lines the search would show
    std::vector<quint64> matchedLines; // their line numbers, at most MaxListedLines

    QVariantMap toVariantMap() const;
};

// Compiles the proposal as the search would and runs it on the sent sample text ("L<n>: text" per
// line, as AskPreview::text).
ProposalCheck checkProposal( const SearchProposal& proposal, const QString& sentText );

} // namespace cilogg::ai
