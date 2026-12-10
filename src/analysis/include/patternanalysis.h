#pragma once

// Workbench I01a (#364): message templates from raw log lines.
//
// A line is masked (variable fields become placeholders), split into tokens and grouped into a
// template. Two grouping operations are separate: exact deduplication (the same masked tokens)
// and similarity grouping (a fixed-depth parse tree in the style of Drain, where differing tokens
// become a wildcard). Every line is counted: the caps limit the rows and the memory, never the
// counts, and a capped result says which cap applied.
//
// The library has no UI and no file access: the caller feeds lines in order with their line
// numbers (I01b runs it as a job over a file).

#include <QJsonObject>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace klogg::patterns {

// What a rule does with the text it matches. Rules run in order, and text claimed by an earlier
// rule is not touched by a later one.
enum class MaskAction {
    Mask, // replaced by the placeholder; the original value is kept for the token distributions
    Keep, // kept as it is and pinned: a pinned token is never turned into a wildcard
};

struct MaskRule {
    QString id;
    QString pattern;     // a Perl-compatible regular expression
    QString placeholder; // the token that replaces a Mask match, e.g. "<NUM>"
    MaskAction action = MaskAction::Mask;
    // A sensitive value (a secret, a key, an e-mail address) is never stored: its distribution
    // shows only the placeholder. Only a Mask rule can be sensitive: a Keep rule that is marked
    // sensitive is refused (listed as invalid).
    bool sensitive = false;
    bool enabled = true;

    bool operator==( const MaskRule& other ) const;
};

struct MaskProfile {
    QString id;
    int version = 1;
    std::vector<MaskRule> rules;
};

// The default profile. Privacy first: secrets, keys and e-mail addresses are masked before any
// other rule and their values are never stored. Error and status codes are kept, so that
// "status 200" and "status 500" stay different templates. Then dates and times, UUIDs, network
// addresses, hexadecimal values and numbers are masked.
MaskProfile defaultMaskProfile();

// One piece of a masked line: literal text, or the text a rule claimed.
struct MaskedSegment {
    QString text;       // as it appears in the masked line (the placeholder for a Mask match)
    QString original;   // the source text
    int ruleIndex = -1; // -1 for literal text
};

class Masker {
  public:
    explicit Masker( const MaskProfile& profile );

    // The segments of the masked line, in order.
    std::vector<MaskedSegment> mask( const QString& line ) const;
    QString maskedText( const QString& line ) const;

    const MaskRule& rule( int index ) const;
    // The ids of the enabled rules that compiled, and of the rules that did not.
    QStringList activeRuleIds() const;
    QStringList invalidRuleIds() const;

  private:
    struct CompiledRule {
        MaskRule rule;
        QRegularExpression expression;
    };
    std::vector<CompiledRule> rules_;
    QStringList invalid_;
};

enum class GroupingOperation {
    Exact,      // the same masked tokens
    Similarity, // a parse tree: same token count and leading tokens, then a similarity threshold
};

struct PatternRequest {
    MaskProfile profile = defaultMaskProfile();
    GroupingOperation operation = GroupingOperation::Similarity;
    // The share of equal tokens needed to join a template, clamped to 0..1 (a value that is not
    // finite counts as 0 when negative, else 1).
    double similarityThreshold = 0.5;
    int treeDepth = 2;                // the leading tokens that route a line in the parse tree
    int maxPatterns = 200;            // rows in the result
    int minCount = 1;                 // rows with fewer events are left out (and counted)
    int maxRare = 50;                 // the separate list of the rarest templates
    int rareMaxCount = 3;             // a template with at most this many events is rare
    // Lines at or after this line number are "new": a template first seen there is new. Unset:
    // nothing is new.
    std::optional<std::int64_t> newFromLine;
    int maxNew = 50;           // the separate list of new templates
    int maxExamples = 3;      // example line numbers per template (the first ones)
    int maxValuesPerSlot = 16; // tracked values per variable slot; the rest are counted as other
    int maxTokens = 256;       // tokens per line; the rest is one trailing token
    int maxTokenChars = 256;   // characters kept of a token (and of its value); then "<...>"
    int maxLineChars = 65536;  // characters of a line that are masked and grouped
    int maxTemplates = 100000; // templates in memory; later lines with no template go unmatched
};

struct SlotValue {
    QString value;
    std::int64_t count = 0;
};

// The values seen at one variable position of a template.
struct SlotDistribution {
    int position = 0;
    QString placeholder;           // "<*>" or a mask placeholder
    std::vector<SlotValue> values; // the most frequent tracked values first
    std::int64_t otherCount = 0;   // events whose value was not tracked (cap or sensitive)
    bool sensitive = false;        // values of a sensitive rule are never stored
};

struct PatternRow {
    QString templateId; // stable: derived from the template text and the profile
    QString templateText;
    std::int64_t count = 0;
    double share = 0;
    std::int64_t firstLine = 0;
    std::int64_t lastLine = 0;
    std::vector<std::int64_t> exampleLines;
    std::vector<SlotDistribution> variableSlots;
    QStringList ruleIds; // the mask and keep rules that fired in this template (lineage)
    bool rare = false;
    bool isNew = false;
};

struct PatternResult {
    std::int64_t linesAnalyzed = 0;
    std::int64_t templateCount = 0;       // all templates, including the omitted ones
    std::vector<PatternRow> rows;         // by count, then first line
    std::vector<PatternRow> rare;         // the rarest templates, then the latest first line
    std::vector<PatternRow> newTemplates; // first seen at or after newFromLine
    std::int64_t omittedTemplates = 0;    // templates not in rows
    std::int64_t omittedEvents = 0;       // their events (exact)
    std::int64_t unmatchedEvents = 0;     // lines with no template (the template cap)
    std::vector<std::int64_t> unmatchedExamples;
    // Of those, the lines at or after newFromLine: a new message past the template cap is
    // counted and located, not lost.
    std::int64_t unmatchedNewEvents = 0;
    std::vector<std::int64_t> unmatchedNewExamples;
    bool partial = false;
    // "max_patterns", "min_count", "max_rare", "max_new", "template_limit", "token_limit",
    // "line_limit"
    QStringList partialReasons;
    QJsonObject lineage;        // profile, rules, operation and parameters
};

class PatternAnalyzer {
  public:
    explicit PatternAnalyzer( PatternRequest request );
    ~PatternAnalyzer();
    PatternAnalyzer( const PatternAnalyzer& ) = delete;
    PatternAnalyzer& operator=( const PatternAnalyzer& ) = delete;

    // Lines must come in increasing line-number order.
    void addLine( std::int64_t lineNumber, const QString& text );
    PatternResult result() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace klogg::patterns
