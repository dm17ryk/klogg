// Workbench I01a (#364): grouping masked lines into message templates.

#include "patternanalysis.h"

#include <QCryptographicHash>
#include <QHash>
#include <QJsonArray>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>

namespace klogg::patterns {

namespace {

const QString Wildcard = QStringLiteral( "<*>" );
const QString Truncated = QStringLiteral( "<...>" );
const QChar KeySeparator = QChar( 0x1f );

// One token of a masked line.
struct LineToken {
    QString text;     // as in the masked line
    QString original; // the source text
    int maskRule = -1;      // the first Mask rule in the token, or -1
    std::vector<int> rules; // every rule that claimed part of the token (lineage)
    bool pinned = false;
    bool sensitive = false;
};

// One position of a template.
struct TemplateToken {
    QString text;
    bool pinned = false;
    bool variable = false; // a wildcard or a masked value: its values are tracked
};

struct SlotTracker {
    QString placeholder;
    QHash<QString, std::int64_t> values;
    std::int64_t other = 0;
    bool sensitive = false;
};

struct Cluster {
    std::vector<TemplateToken> tokens;
    std::int64_t count = 0;
    std::int64_t firstLine = 0;
    std::int64_t lastLine = 0;
    std::vector<std::int64_t> examples;
    std::set<int> rules;
    std::map<int, SlotTracker> variableSlots; // by position
};

void appendPiece( LineToken& token, const QString& text, const QString& original, int ruleIndex,
                  const Masker& masker )
{
    token.text += text;
    token.original += original;
    if ( ruleIndex < 0 ) {
        return;
    }
    token.rules.push_back( ruleIndex );
    const auto& rule = masker.rule( ruleIndex );
    if ( rule.action == MaskAction::Keep ) {
        token.pinned = true;
    }
    else if ( token.maskRule < 0 ) {
        token.maskRule = ruleIndex;
    }
    token.sensitive = token.sensitive || rule.sensitive;
}

// The tokens of a masked line: whitespace separates tokens; a masked value is never split.
std::vector<LineToken> tokenize( const std::vector<MaskedSegment>& segments, const Masker& masker )
{
    std::vector<LineToken> tokens;
    LineToken current;
    bool open = false;
    const auto close = [ & ] {
        if ( open ) {
            tokens.push_back( std::move( current ) );
            current = LineToken();
            open = false;
        }
    };
    for ( const auto& segment : segments ) {
        const auto masked = segment.ruleIndex >= 0
                            && masker.rule( segment.ruleIndex ).action == MaskAction::Mask;
        if ( masked ) {
            appendPiece( current, segment.text, segment.original, segment.ruleIndex, masker );
            open = true;
            continue;
        }
        // Literal or kept text: split on whitespace, the pieces keep the rule (pinned).
        qsizetype start = 0;
        const auto& text = segment.text;
        for ( qsizetype i = 0; i <= text.size(); ++i ) {
            if ( i < text.size() && !text.at( i ).isSpace() ) {
                continue;
            }
            if ( i > start ) {
                const auto piece = text.mid( start, i - start );
                appendPiece( current, piece, piece, segment.ruleIndex, masker );
                open = true;
            }
            if ( i < text.size() ) {
                close();
            }
            start = i + 1;
        }
    }
    close();
    return tokens;
}

bool isVariable( const LineToken& token )
{
    return token.maskRule >= 0;
}

// The first `count` characters, one fewer when the cut would split a surrogate pair.
QString leftWhole( const QString& text, qsizetype count )
{
    if ( count > 1 && count < text.size() && text.at( count - 1 ).isHighSurrogate() ) {
        --count;
    }
    return text.left( count );
}

// The threshold in 0..1. A value that is not finite is judged by its bits: fast floating-point
// math may assume every double is finite and drop an isnan() check.
double finiteThreshold( double threshold )
{
    std::uint64_t bits = 0;
    std::memcpy( &bits, &threshold, sizeof bits );
    constexpr std::uint64_t ExponentMask = 0x7ffULL << 52;
    if ( ( bits & ExponentMask ) == ExponentMask ) {
        return ( bits >> 63 ) != 0 ? 0.0 : 1.0;
    }
    return std::clamp( threshold, 0.0, 1.0 );
}

} // namespace

struct PatternAnalyzer::Impl {
    explicit Impl( PatternRequest r )
        : request( std::move( r ) )
        , masker( request.profile )
    {
        request.similarityThreshold = finiteThreshold( request.similarityThreshold );
    }

    PatternRequest request;
    Masker masker;
    std::vector<Cluster> clusters;
    QHash<QString, std::vector<size_t>> index; // routing key -> clusters
    std::int64_t lines = 0;
    std::int64_t firstLine = -1;
    std::int64_t lastLine = -1;
    std::int64_t unmatched = 0;
    std::vector<std::int64_t> unmatchedExamples;
    std::int64_t unmatchedNew = 0;
    std::vector<std::int64_t> unmatchedNewExamples;
    bool tokenLimitHit = false;
    bool lineLimitHit = false;

    // Text and values are bounded in length, so a long token cannot grow the memory.
    void capToken( LineToken& token )
    {
        const auto maxChars = static_cast<qsizetype>( std::max( 1, request.maxTokenChars ) );
        if ( token.text.size() > maxChars ) {
            token.text = leftWhole( token.text, maxChars ) + Truncated;
            tokenLimitHit = true;
        }
        if ( token.original.size() > maxChars ) {
            token.original = leftWhole( token.original, maxChars ) + Truncated;
            tokenLimitHit = true;
        }
    }

    std::vector<LineToken> lineTokens( const QString& line )
    {
        const auto maxLine = static_cast<qsizetype>( std::max( 1, request.maxLineChars ) );
        if ( line.size() > maxLine ) {
            lineLimitHit = true;
        }
        // Never cut between the halves of a surrogate pair: the masked text stays valid.
        const auto text = leftWhole( line, maxLine );
        auto tokens = tokenize( masker.mask( text ), masker );
        for ( auto& token : tokens ) {
            capToken( token );
        }
        const auto maxTokens = static_cast<size_t>( std::max( 1, request.maxTokens ) );
        if ( tokens.size() > maxTokens ) {
            tokens.resize( maxTokens - 1 );
            LineToken rest;
            rest.text = Truncated;
            rest.original = Truncated;
            tokens.push_back( rest );
            tokenLimitHit = true;
        }
        return tokens;
    }

    QString routingKey( const std::vector<LineToken>& tokens ) const
    {
        QString key = QString::number( tokens.size() );
        if ( request.operation == GroupingOperation::Exact ) {
            // Each token is prefixed with its length, so no token text can fake a boundary.
            for ( const auto& token : tokens ) {
                key += KeySeparator + QString::number( token.text.size() ) + KeySeparator
                       + token.text;
            }
            return key;
        }
        const auto depth = std::min( tokens.size(),
                                     static_cast<size_t>( std::max( 0, request.treeDepth ) ) );
        for ( size_t i = 0; i < depth; ++i ) {
            // A masked value routes as a wildcard, so the values never split the tree.
            key += KeySeparator + ( isVariable( tokens[ i ] ) ? Wildcard : tokens[ i ].text );
        }
        return key;
    }

    // The number of equal tokens, or nothing when a pinned token differs.
    static std::optional<size_t> equalTokens( const Cluster& cluster,
                                              const std::vector<LineToken>& tokens )
    {
        size_t equal = 0;
        for ( size_t i = 0; i < tokens.size(); ++i ) {
            const auto& slot = cluster.tokens[ i ];
            if ( slot.text == tokens[ i ].text ) {
                ++equal;
                continue;
            }
            if ( slot.pinned || tokens[ i ].pinned ) {
                return std::nullopt;
            }
        }
        return equal;
    }

    // The fewest equal tokens that reach the similarity threshold, as a whole number: the
    // comparison is the same in every build, fast floating-point math or not.
    size_t requiredEqualTokens( size_t tokenCount ) const
    {
        const auto needed
            = std::ceil( request.similarityThreshold * static_cast<double>( tokenCount ) - 1e-9 );
        return static_cast<size_t>( std::max( 0.0, needed ) );
    }

    std::optional<size_t> findCluster( const std::vector<size_t>& candidates,
                                       const std::vector<LineToken>& tokens ) const
    {
        if ( request.operation == GroupingOperation::Exact ) {
            return candidates.empty() ? std::nullopt : std::optional<size_t>( candidates.front() );
        }
        const auto required = requiredEqualTokens( tokens.size() );
        std::optional<size_t> best;
        size_t bestEqual = 0;
        for ( const auto candidate : candidates ) {
            const auto equal = equalTokens( clusters[ candidate ], tokens );
            if ( equal && *equal >= required && ( !best || *equal > bestEqual ) ) {
                best = candidate;
                bestEqual = *equal;
            }
        }
        return best;
    }

    Cluster newCluster( const std::vector<LineToken>& tokens ) const
    {
        Cluster cluster;
        for ( size_t i = 0; i < tokens.size(); ++i ) {
            cluster.tokens.push_back( { tokens[ i ].text, tokens[ i ].pinned,
                                        isVariable( tokens[ i ] ) } );
        }
        return cluster;
    }

    // A literal position that differs becomes a wildcard. Its earlier events all had the old
    // text, so the slot starts with that value and its exact count.
    void generalize( Cluster& cluster, const std::vector<LineToken>& tokens ) const
    {
        for ( size_t i = 0; i < tokens.size(); ++i ) {
            auto& slot = cluster.tokens[ i ];
            if ( slot.text == tokens[ i ].text || slot.text == Wildcard ) {
                continue;
            }
            const auto position = static_cast<int>( i );
            if ( !slot.variable ) {
                auto& tracker = cluster.variableSlots[ position ];
                tracker.placeholder = Wildcard;
                if ( request.maxValuesPerSlot > 0 ) {
                    tracker.values.insert( slot.text, cluster.count );
                }
                else {
                    tracker.other += cluster.count;
                }
            }
            else {
                cluster.variableSlots[ position ].placeholder = Wildcard;
            }
            slot.text = Wildcard;
            slot.variable = true;
        }
    }

    void track( Cluster& cluster, const std::vector<LineToken>& tokens ) const
    {
        const auto maxValues = static_cast<qsizetype>( std::max( 0, request.maxValuesPerSlot ) );
        for ( size_t i = 0; i < tokens.size(); ++i ) {
            if ( !cluster.tokens[ i ].variable ) {
                continue;
            }
            auto& tracker = cluster.variableSlots[ static_cast<int>( i ) ];
            if ( tracker.placeholder.isEmpty() ) {
                tracker.placeholder = cluster.tokens[ i ].text;
            }
            if ( tokens[ i ].sensitive ) {
                tracker.sensitive = true;
                ++tracker.other;
                continue;
            }
            const auto found = tracker.values.find( tokens[ i ].original );
            if ( found != tracker.values.end() ) {
                ++found.value();
            }
            else if ( tracker.values.size() < maxValues ) {
                tracker.values.insert( tokens[ i ].original, 1 );
            }
            else {
                ++tracker.other;
            }
        }
    }

    void add( std::int64_t lineNumber, const QString& text )
    {
        ++lines;
        if ( firstLine < 0 ) {
            firstLine = lineNumber;
        }
        lastLine = lineNumber;

        const auto tokens = lineTokens( text );
        const auto key = routingKey( tokens );
        const auto bucket = index.constFind( key );
        auto found = bucket == index.constEnd() ? std::nullopt : findCluster( *bucket, tokens );
        if ( !found ) {
            // Over the template cap the line is counted as unmatched, and no routing entry is
            // added for it: memory stays bounded.
            if ( clusters.size() >= static_cast<size_t>( std::max( 0, request.maxTemplates ) ) ) {
                const auto maxExamples = static_cast<size_t>( std::max( 0, request.maxExamples ) );
                ++unmatched;
                if ( unmatchedExamples.size() < maxExamples ) {
                    unmatchedExamples.push_back( lineNumber );
                }
                if ( request.newFromLine && lineNumber >= *request.newFromLine ) {
                    ++unmatchedNew;
                    if ( unmatchedNewExamples.size() < maxExamples ) {
                        unmatchedNewExamples.push_back( lineNumber );
                    }
                }
                return;
            }
            clusters.push_back( newCluster( tokens ) );
            index[ key ].push_back( clusters.size() - 1 );
            found = clusters.size() - 1;
        }

        auto& cluster = clusters[ *found ];
        generalize( cluster, tokens );
        track( cluster, tokens );
        if ( cluster.count == 0 ) {
            cluster.firstLine = lineNumber;
        }
        ++cluster.count;
        cluster.lastLine = lineNumber;
        if ( cluster.examples.size() < static_cast<size_t>( std::max( 0, request.maxExamples ) ) ) {
            cluster.examples.push_back( lineNumber );
        }
        for ( const auto& token : tokens ) {
            cluster.rules.insert( token.rules.begin(), token.rules.end() );
        }
    }

    QString templateText( const Cluster& cluster ) const
    {
        QStringList parts;
        for ( const auto& token : cluster.tokens ) {
            parts.append( token.text );
        }
        return parts.join( QLatin1Char( ' ' ) );
    }

    QString templateId( const QString& text ) const
    {
        QCryptographicHash hash( QCryptographicHash::Sha256 );
        // Fields are separated, so ("a1", 2) and ("a", 12) differ.
        const QByteArray separator( 1, '\x1f' );
        hash.addData( request.profile.id.toUtf8() );
        hash.addData( separator );
        hash.addData( QByteArray::number( request.profile.version ) );
        hash.addData( separator );
        hash.addData( request.operation == GroupingOperation::Exact ? "exact" : "similarity" );
        hash.addData( separator );
        hash.addData( text.toUtf8() );
        return QStringLiteral( "t" ) + QString::fromLatin1( hash.result().toHex().left( 16 ) );
    }

    static std::vector<SlotDistribution> distributions( const Cluster& cluster )
    {
        std::vector<SlotDistribution> variableSlots;
        for ( const auto& [ position, tracker ] : cluster.variableSlots ) {
            SlotDistribution slot;
            slot.position = position;
            slot.placeholder = tracker.placeholder;
            slot.otherCount = tracker.other;
            slot.sensitive = tracker.sensitive;
            for ( auto it = tracker.values.cbegin(); it != tracker.values.cend(); ++it ) {
                slot.values.push_back( { it.key(), it.value() } );
            }
            std::sort( slot.values.begin(), slot.values.end(),
                       []( const SlotValue& a, const SlotValue& b ) {
                           return a.count != b.count ? a.count > b.count : a.value < b.value;
                       } );
            variableSlots.push_back( std::move( slot ) );
        }
        return variableSlots;
    }

    PatternRow row( const Cluster& cluster ) const
    {
        PatternRow row;
        row.templateText = templateText( cluster );
        row.templateId = templateId( row.templateText );
        row.count = cluster.count;
        row.share = lines > 0 ? static_cast<double>( cluster.count ) / static_cast<double>( lines )
                              : 0.0;
        row.firstLine = cluster.firstLine;
        row.lastLine = cluster.lastLine;
        row.exampleLines = cluster.examples;
        row.variableSlots = distributions( cluster );
        for ( const auto rule : cluster.rules ) {
            row.ruleIds.append( masker.rule( rule ).id );
        }
        row.rare = cluster.count <= request.rareMaxCount;
        row.isNew = request.newFromLine.has_value() && cluster.firstLine >= *request.newFromLine;
        return row;
    }

    QJsonObject lineage() const
    {
        return {
            { QStringLiteral( "profileId" ), request.profile.id },
            { QStringLiteral( "profileVersion" ), request.profile.version },
            { QStringLiteral( "rules" ), QJsonArray::fromStringList( masker.activeRuleIds() ) },
            { QStringLiteral( "invalidRules" ),
              QJsonArray::fromStringList( masker.invalidRuleIds() ) },
            { QStringLiteral( "operation" ), request.operation == GroupingOperation::Exact
                                                 ? QStringLiteral( "exact" )
                                                 : QStringLiteral( "similarity" ) },
            { QStringLiteral( "similarityThreshold" ), request.similarityThreshold },
            { QStringLiteral( "treeDepth" ), request.treeDepth },
            { QStringLiteral( "firstLine" ), static_cast<double>( firstLine ) },
            { QStringLiteral( "lastLine" ), static_cast<double>( lastLine ) },
        };
    }
};

PatternAnalyzer::PatternAnalyzer( PatternRequest request )
    : impl_( std::make_unique<Impl>( std::move( request ) ) )
{
}

PatternAnalyzer::~PatternAnalyzer() = default;

void PatternAnalyzer::addLine( std::int64_t lineNumber, const QString& text )
{
    impl_->add( lineNumber, text );
}

namespace {

// Puts the first `limit` items in `out`; returns whether some were left out.
template <typename Less>
bool takeSorted( std::vector<const Cluster*> clusters, size_t limit, Less less,
                 std::vector<const Cluster*>* out )
{
    std::sort( clusters.begin(), clusters.end(), less );
    const auto cut = clusters.size() > limit;
    if ( cut ) {
        clusters.resize( limit );
    }
    *out = std::move( clusters );
    return cut;
}

void addReason( PatternResult& result, const QString& reason )
{
    result.partial = true;
    if ( !result.partialReasons.contains( reason ) ) {
        result.partialReasons.append( reason );
    }
}

} // namespace

PatternResult PatternAnalyzer::result() const
{
    const auto& d = *impl_;
    PatternResult result;
    result.linesAnalyzed = d.lines;
    result.templateCount = static_cast<std::int64_t>( d.clusters.size() );
    result.unmatchedEvents = d.unmatched;
    result.unmatchedExamples = d.unmatchedExamples;
    result.unmatchedNewEvents = d.unmatchedNew;
    result.unmatchedNewExamples = d.unmatchedNewExamples;
    result.lineage = d.lineage();

    const auto byCount = []( const Cluster* a, const Cluster* b ) {
        return a->count != b->count ? a->count > b->count : a->firstLine < b->firstLine;
    };
    // The rarest first; among equally rare, the latest first seen first.
    const auto byRarity = []( const Cluster* a, const Cluster* b ) {
        return a->count != b->count ? a->count < b->count : a->firstLine > b->firstLine;
    };
    const auto byFirstLine = []( const Cluster* a, const Cluster* b ) {
        return a->firstLine < b->firstLine;
    };

    std::vector<const Cluster*> counted;
    std::vector<const Cluster*> rare;
    std::vector<const Cluster*> fresh;
    for ( const auto& cluster : d.clusters ) {
        if ( cluster.count >= d.request.minCount ) {
            counted.push_back( &cluster );
        }
        else {
            ++result.omittedTemplates;
            result.omittedEvents += cluster.count;
            addReason( result, QStringLiteral( "min_count" ) );
        }
        if ( cluster.count <= d.request.rareMaxCount ) {
            rare.push_back( &cluster );
        }
        if ( d.request.newFromLine && cluster.firstLine >= *d.request.newFromLine ) {
            fresh.push_back( &cluster );
        }
    }

    const auto maxRows = static_cast<size_t>( std::max( 0, d.request.maxPatterns ) );
    std::vector<const Cluster*> shown;
    std::sort( counted.begin(), counted.end(), byCount );
    for ( size_t i = 0; i < counted.size(); ++i ) {
        if ( i < maxRows ) {
            shown.push_back( counted[ i ] );
            continue;
        }
        ++result.omittedTemplates;
        result.omittedEvents += counted[ i ]->count;
        addReason( result, QStringLiteral( "max_patterns" ) );
    }

    // Rare and new templates are listed apart from the rows, so a cap on the rows never hides
    // them. Their own lists are capped too, and say so.
    const auto maxRare = static_cast<size_t>( std::max( 0, d.request.maxRare ) );
    std::vector<const Cluster*> rareShown;
    std::vector<const Cluster*> freshShown;
    if ( takeSorted( rare, maxRare, byRarity, &rareShown ) ) {
        addReason( result, QStringLiteral( "max_rare" ) );
    }
    const auto maxNew = static_cast<size_t>( std::max( 0, d.request.maxNew ) );
    if ( takeSorted( fresh, maxNew, byFirstLine, &freshShown ) ) {
        addReason( result, QStringLiteral( "max_new" ) );
    }
    if ( d.unmatched > 0 ) {
        addReason( result, QStringLiteral( "template_limit" ) );
    }
    if ( d.tokenLimitHit ) {
        addReason( result, QStringLiteral( "token_limit" ) );
    }
    if ( d.lineLimitHit ) {
        addReason( result, QStringLiteral( "line_limit" ) );
    }

    for ( const auto* cluster : shown ) {
        result.rows.push_back( d.row( *cluster ) );
    }
    for ( const auto* cluster : rareShown ) {
        result.rare.push_back( d.row( *cluster ) );
    }
    for ( const auto* cluster : freshShown ) {
        result.newTemplates.push_back( d.row( *cluster ) );
    }
    return result;
}

} // namespace klogg::patterns
