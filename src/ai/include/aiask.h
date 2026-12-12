#pragma once

// Ask AI about a selection, the visible lines, a whole tab or the search results (#261). This part
// has no GUI: it turns the lines of a scope into exactly the text that would be sent (redaction
// first, then a size cap), builds the request, finds the cited lines in an answer and keeps the
// history. Nothing here sends anything; the caller does, after an explicit Send.

#include "aiprovider.h"
#include "persistable.h"

#include <QDateTime>
#include <QRegularExpression>
#include <QSet>
#include <QVariantMap>

#include <functional>
#include <vector>

namespace cilogg::ai {

// Scope kinds as the commands spell them.
namespace scope {
inline const QString Selection = QStringLiteral( "selection" );
inline const QString Visible = QStringLiteral( "visible" );
inline const QString Tab = QStringLiteral( "tab" );
inline const QString Search = QStringLiteral( "search" );
bool isValid( const QString& kind );
} // namespace scope

struct ScopeLine {
    quint64 lineNumber = 0; // 1-based, as shown in the view
    QString text;
};

// The lines a scope covers, read up to a byte budget.
struct ScopeLines {
    QString kind;
    QString tabId;
    QString tabName;
    std::vector<ScopeLine> lines;
    quint64 totalLines = 0; // lines in the scope, read or not
    // The scope itself is incomplete: a search that stopped at its match limit.
    bool scopeLimited = false;
    // Which load of which source the lines come from (SourceSnapshot), never sent: a citation is
    // not followed once that source was reloaded or replaced.
    QString sourceId;
    quint64 sourceGeneration = 0;
};

// Reads the 0-based inclusive line ranges through `read(first, count, maxBytes)` (0-based) and
// stops once the raw text exceeds `maxBytes` (the line that crosses it is not kept). A reader may
// return fewer lines than asked when the next one would not fit in `maxBytes`, the raw bytes left
// in the budget: it then never materializes more than that.
using LineReader
    = std::function<std::vector<QString>( quint64 first, quint64 count, qint64 maxBytes )>;

// The raw text to read for a scope with this size cap: more than the cap, because redaction runs
// first and can shrink lines (a long secret becomes <SECRET>); the cap applies to what is sent.
qint64 readBudgetFor( qint64 maxSendBytes );
ScopeLines readScope( const QString& kind, const std::vector<std::pair<quint64, quint64>>& ranges,
                      const LineReader& read, qint64 maxBytes );

struct RedactionRule {
    QString name;
    QString pattern;
    QString replacement;
    bool enabled = true;

    bool operator==( const RedactionRule& other ) const
    {
        return name == other.name && pattern == other.pattern && replacement == other.replacement
               && enabled == other.enabled;
    }
};

// IP and MAC addresses, ICCID, IMEI, phone numbers, e-mail addresses and secrets (password=...,
// token=..., Bearer ...), in the order they are applied.
std::vector<RedactionRule> defaultRedactionRules();

class Redactor {
public:
    explicit Redactor( const std::vector<RedactionRule>& rules );
    // Applies every enabled rule; counts the replacements per rule name.
    QString apply( const QString& text, QMap<QString, int>* counts ) const;
    // Rules whose pattern does not compile (they are skipped).
    const QStringList& invalidRules() const
    {
        return invalid_;
    }

private:
    struct Compiled {
        QString name;
        QRegularExpression expression;
        QString replacement;
    };
    std::vector<Compiled> rules_;
    QStringList invalid_;
};

struct AskSettings {
    static constexpr qint64 DefaultMaxSendBytes = 200 * 1024;
    static constexpr qint64 MinMaxSendBytes = 1024;
    static constexpr qint64 MaxMaxSendBytes = 4 * 1024 * 1024;

    std::vector<RedactionRule> redactionRules = defaultRedactionRules();
    qint64 maxSendBytes = DefaultMaxSendBytes;

    bool operator==( const AskSettings& other ) const
    {
        return redactionRules == other.redactionRules && maxSendBytes == other.maxSendBytes;
    }
};

// Exactly what Send would send, and how much of the scope it is.
struct AskPreview {
    QString question;
    QString scopeKind;
    QString tabId;
    QString tabName; // redacted like the lines: it is sent as context
    // The file behind the tab, never sent: an ask waiting for its provider is not sent once this
    // file is marked "never send".
    QString sourcePath;
    QString sourceId; // ScopeLines::sourceId and sourceGeneration, never sent
    quint64 sourceGeneration = 0;
    bool scopeLimited = false; // the search behind the scope stopped at its match limit
    QString text; // the redacted log lines as sent, "L<n>: <text>" per line
    std::vector<quint64> sentLines;
    quint64 totalLines = 0;
    qint64 bytes = 0; // UTF-8 bytes of `text`
    bool partial = false;
    QString partialNote;
    QMap<QString, int> redactions; // rule name -> replacements
    QStringList redactionRules;     // the enabled rule names (the redaction profile)
    QStringList invalidRules;
    QString kind = QStringLiteral( "ask" ); // ask, or search (#340): part of the digest
    // SHA-256 of the scope, tab and text: Send can require that it sends exactly what was shown.
    QString digest;
};

// `destination` names where Send would go (AiService::destination()); it is part of the digest,
// so a preview approved for one provider is not valid for another.
// kind: "ask" (empty) or "search"; a search preview's digest differs from an ask preview's of the
// same lines, so one is never sent as the other.
AskPreview buildPreview( const ScopeLines& scope, const QString& question,
                         const AskSettings& settings, const QString& destination = {},
                         const QString& kind = {} );
QVariantMap previewToVariantMap( const AskPreview& preview, bool includeText );

// The chat request for a preview: the system prompt asks for answers grounded in the lines with
// citations written as [L<line>] or [L<first>-L<last>].
ChatRequest askRequest( const AskPreview& preview );

// The cited lines of an answer that were part of what was sent, ascending and unique.
std::vector<quint64> citedLines( const QString& answer, const std::vector<quint64>& sentLines );

// The answer as HTML with every citation a link "cilogg-line:<n>".
QString answerHtml( const QString& answer, const std::vector<quint64>& sentLines );

struct HistoryEntry {
    QString id;
    QDateTime createdUtc;
    QString state; // running, completed, failed, cancelled
    QString question;
    QString scopeKind;
    QString tabId;
    QString tabName;
    QString sourceId; // the source load the cited lines belong to
    quint64 sourceGeneration = 0;
    quint64 sentLineCount = 0;
    quint64 totalLines = 0;
    qint64 bytes = 0;
    bool partial = false;
    QString partialNote; // why the scope was partial (size cap, search match limit)
    QStringList redactionRules;
    QMap<QString, int> redactions;
    QString provider;
    QString model;
    bool local = false;
    QString answer;
    QString error;
    std::vector<quint64> citedLines;
    std::vector<quint64> sentLines;
    QString kind = QStringLiteral( "ask" ); // ask, or search (#340)
    QVariantMap proposal; // search: the proposal and its check (aisearch.h), empty otherwise
    // similar (#351): the hits ({text, score, lineCount, lines}) and the index they come from
    QVariantMap similar;
    // How long the provider took and the tokens it reported (-1: not reported), so latency and
    // tokens/s can be read per run.
    qint64 elapsedMs = -1;
    int inputTokens = -1;
    int outputTokens = -1;

    QVariantMap toVariantMap() const;
    static HistoryEntry fromVariantMap( const QVariantMap& map );
};

// The answers, kept with the session so they can be read again without another request.
class AiHistory final : public Persistable<AiHistory, session_settings> {
public:
    static constexpr int MaxEntries = 200;
    static constexpr int MaxAnswerChars = 64 * 1024;

    const std::vector<HistoryEntry>& entries() const
    {
        return entries_;
    }
    const HistoryEntry* find( const QString& id ) const;
    // Adds or replaces by id; keeps the newest MaxEntries.
    void put( HistoryEntry entry );

    // Tabs the user marked "never send" (by file path).
    bool isNeverSend( const QString& path ) const
    {
        return neverSend_.contains( path );
    }
    void setNeverSend( const QString& path, bool neverSend );

    void saveToStorage( QSettings& settings ) const;
    void retrieveFromStorage( QSettings& settings );

    static const char* persistableName()
    {
        return "AiHistory";
    }

private:
    std::vector<HistoryEntry> entries_;
    QSet<QString> neverSend_;
};

} // namespace cilogg::ai
