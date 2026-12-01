// SPDX-License-Identifier: GPL-3.0-or-later
#include "previewassemblycarriers.h"
#include "log.h"
#include <QElapsedTimer>
#include <QHash>
#include <QRegularExpression>
#include <algorithm>
#include <optional>
#include <utility>

namespace {
constexpr int MaxBodyBytes = 64 * 1024;
constexpr int MaxCarrierPatternLength = 512;
constexpr int MaxCarrierNameLength = 64;
constexpr int MaxCarrierPrefixLength = 64;
const QStringList CarrierKeys{
    "name", "start", "writeMarker", "protocol", "bodyPrefix", "trailer"
};

// What a regular expression can do, read from its text: the fewest characters a match takes
// and whether a repeated group repeats something unbounded inside (such as `(a+)+`) or holds
// alternatives under a repeat without an upper bound (such as `(?:a|ab)*`, where alternatives
// that overlap backtrack exponentially). Either backtracks without bound on rows that almost
// match. A heuristic over the PCRE syntax: it
// errs towards a smaller minimum (backreferences and subroutine calls count as empty).
class PatternShape {
public:
    explicit PatternShape( const QString& pattern )
        : p_( pattern )
    {
        minLength_ = alternation().min;
    }
    qint64 minLength() const
    {
        return minLength_;
    }
    bool nestedRepeat() const
    {
        return nested_;
    }
    // `\K` drops what was matched so far: a match may then take no text whatever its minimum.
    bool resetsStart() const
    {
        return resetsStart_;
    }
    // Syntax this reading does not follow: extended mode (an inline `x` option, where blanks
    // and `#` comments are no text) and PCRE2's `(*...)` verbs and groups (such as `(*pla:...)`,
    // a lookahead, or `(*ACCEPT)`, which ends a match early). Carrier patterns never need them.
    bool unsupportedSyntax() const
    {
        return extended_ || verb_;
    }

private:
    struct Part {
        qint64 min = 0;
        bool unbounded = false; // holds a repeat without an upper bound that can backtrack
        bool choice = false;    // holds alternatives that can backtrack
    };
    static constexpr qint64 Cap = 1 << 20;

    bool at( const char* text ) const
    {
        return p_.mid( i_ ).startsWith( QLatin1String( text ) );
    }
    bool more() const
    {
        return i_ < p_.size();
    }
    void skipPast( QChar end )
    {
        const auto found = p_.indexOf( end, i_ );
        i_ = found < 0 ? p_.size() : found + 1;
    }
    Part alternation()
    {
        Part result{ -1, false };
        int branches = 0;
        for ( ;; ) {
            const auto branch = sequence();
            ++branches;
            result.min = result.min < 0 ? branch.min : std::min( result.min, branch.min );
            result.unbounded = result.unbounded || branch.unbounded;
            result.choice = result.choice || branch.choice;
            if ( !more() || p_[ i_ ] != '|' )
                break;
            ++i_;
        }
        result.choice = result.choice || branches > 1;
        return result;
    }
    Part sequence()
    {
        Part total;
        while ( more() && p_[ i_ ] != '|' && p_[ i_ ] != ')' ) {
            auto part = atom();
            quantify( &part );
            total.min = std::min( total.min + part.min, Cap );
            total.unbounded = total.unbounded || part.unbounded;
            total.choice = total.choice || part.choice;
        }
        return total;
    }
    Part atom()
    {
        const auto c = p_[ i_ ];
        if ( c == '(' )
            return group();
        if ( c == '[' ) {
            skipClass();
            return { 1, false };
        }
        if ( c == '\\' )
            return escape();
        ++i_;
        return { c == '^' || c == '$' ? 0 : 1, false };
    }
    void skipClass()
    {
        ++i_;
        if ( more() && p_[ i_ ] == '^' )
            ++i_;
        if ( more() && p_[ i_ ] == ']' )
            ++i_;
        while ( more() ) {
            if ( p_[ i_ ] == '\\' )
                i_ += 2;
            else if ( at( "[:" ) ) {
                const auto end = p_.indexOf( QLatin1String( ":]" ), i_ + 2 );
                i_ = end < 0 ? i_ + 1 : end + 2;
            }
            else if ( p_[ i_++ ] == ']' )
                return;
        }
    }
    void skipBraces()
    {
        if ( more() && p_[ i_ ] == '{' )
            skipPast( '}' );
    }
    Part escape()
    {
        ++i_;
        if ( !more() )
            return {};
        const auto e = p_[ i_++ ];
        if ( e == 'K' )
            resetsStart_ = true;
        if ( QStringLiteral( "bBAzZGK" ).contains( e ) )
            return {};
        if ( e == 'Q' ) {
            const auto end = p_.indexOf( QLatin1String( "\\E" ), i_ );
            const auto stop = end < 0 ? p_.size() : end;
            const qint64 length = stop - i_;
            i_ = end < 0 ? p_.size() : end + 2;
            return { length, false };
        }
        if ( e.isDigit() ) {
            while ( more() && p_[ i_ ].isDigit() )
                ++i_;
            return {}; // a backreference may match nothing
        }
        if ( e == 'k' || e == 'g' ) {
            if ( more() && ( p_[ i_ ] == '{' || p_[ i_ ] == '<' || p_[ i_ ] == '\'' ) ) {
                const QChar end = p_[ i_ ] == '{' ? '}' : ( p_[ i_ ] == '<' ? '>' : '\'' );
                ++i_;
                skipPast( end );
            }
            else {
                while ( more() && ( p_[ i_ ].isDigit() || p_[ i_ ] == '-' || p_[ i_ ] == '+' ) )
                    ++i_;
            }
            return {};
        }
        if ( e == 'p' || e == 'P' ) {
            if ( more() && p_[ i_ ] == '{' )
                skipBraces();
            else if ( more() )
                ++i_;
        }
        else if ( e == 'x' || e == 'o' || e == 'N' )
            skipBraces();
        else if ( e == 'c' && more() )
            ++i_;
        return { 1, false };
    }
    Part group()
    {
        ++i_;
        if ( more() && p_[ i_ ] == '*' ) {
            verb_ = true;
            skipPast( ')' );
            return {};
        }
        bool zeroWidth = false;
        bool atomic = false;
        if ( at( "?#" ) ) {
            skipPast( ')' );
            return {};
        }
        if ( at( "?=" ) || at( "?!" ) ) {
            i_ += 2;
            zeroWidth = true;
        }
        else if ( at( "?<=" ) || at( "?<!" ) ) {
            i_ += 3;
            zeroWidth = true;
        }
        else if ( at( "?>" ) ) {
            i_ += 2;
            atomic = true;
        }
        else if ( at( "?:" ) || at( "?|" ) ) {
            i_ += 2;
        }
        else if ( at( "?P<" ) || at( "?<" ) ) {
            skipPast( '>' );
        }
        else if ( at( "?'" ) ) {
            i_ += 2;
            skipPast( '\'' );
        }
        else if ( at( "?P=" ) || at( "?P>" ) || at( "?&" ) || at( "?R" ) || at( "?(" ) ) {
            // Backreferences, subroutine calls and conditions: anything, possibly nothing.
            skipPast( ')' );
            return { 0, true };
        }
        else if ( at( "?" ) ) {
            ++i_;
            const bool call = more()
                              && ( p_[ i_ ].isDigit()
                                   || ( ( p_[ i_ ] == '+' || p_[ i_ ] == '-' ) && i_ + 1 < p_.size()
                                        && p_[ i_ + 1 ].isDigit() ) );
            if ( call ) {
                skipPast( ')' );
                return { 0, true };
            }
            while ( more() && ( p_[ i_ ].isLetter() || p_[ i_ ] == '-' || p_[ i_ ] == '^' ) ) {
                if ( p_[ i_ ] == 'x' )
                    extended_ = true;
                ++i_;
            }
            if ( more() && p_[ i_ ] == ')' ) {
                ++i_;
                return {}; // inline options
            }
            if ( more() && p_[ i_ ] == ':' )
                ++i_;
        }
        auto inner = alternation();
        if ( more() && p_[ i_ ] == ')' )
            ++i_;
        if ( zeroWidth )
            return {};
        if ( atomic ) {
            inner.unbounded = false;
            inner.choice = false;
        }
        return inner;
    }
    // A quantifier after an atom: `*`, `+`, `?`, `{n}`, `{n,}`, `{n,m}`, lazy or possessive.
    void quantify( Part* part )
    {
        if ( !more() )
            return;
        qint64 low = 0;
        qint64 high = 0; // -1: no upper bound
        const auto q = p_[ i_ ];
        if ( q == '*' || q == '+' || q == '?' ) {
            low = q == '+' ? 1 : 0;
            high = q == '?' ? 1 : -1;
            ++i_;
        }
        else if ( q == '{' ) {
            static const QRegularExpression brace( R"(\{([0-9]{1,6})(?:(,)([0-9]{0,6}))?\})" );
            const auto match = brace.match( p_, i_, QRegularExpression::NormalMatch,
                                            QRegularExpression::AnchorAtOffsetMatchOption );
            if ( !match.hasMatch() )
                return; // a literal brace
            low = match.captured( 1 ).toLongLong();
            high = match.captured( 2 ).isEmpty()
                       ? low
                       : ( match.captured( 3 ).isEmpty() ? -1 : match.captured( 3 ).toLongLong() );
            i_ = match.capturedEnd();
        }
        else
            return;
        bool possessive = false;
        if ( more() && p_[ i_ ] == '?' )
            ++i_;
        else if ( more() && p_[ i_ ] == '+' ) {
            possessive = true;
            ++i_;
        }
        const bool repeats = high < 0 || high > 1;
        if ( repeats && part->unbounded && !possessive )
            nested_ = true;
        if ( high < 0 && part->choice && !possessive )
            nested_ = true;
        part->min = std::min( part->min * low, Cap );
        part->unbounded = !possessive && ( part->unbounded || high < 0 );
    }

    const QString p_;
    qsizetype i_ = 0;
    qint64 minLength_ = 0;
    bool nested_ = false;
    bool resetsStart_ = false;
    bool extended_ = false;
    bool verb_ = false;
};

// A stream carrier with its regular expressions compiled.
struct Carrier {
    QString name;
    QString protocol;
    QByteArray bodyPrefix;
    QRegularExpression start;   // anchored: matches a whole row payload
    QRegularExpression marker;  // a write marker inside a row payload
    QRegularExpression trailer; // anchored at the end of the body
    bool hasTrailer = false;
    QStringList patterns; // start, writeMarker and trailer as configured
};

bool compiledPattern( const QVariant& value, QRegularExpression* compiled )
{
    const auto pattern = value.toString();
    if ( pattern.isEmpty() || pattern.size() > MaxCarrierPatternLength )
        return false;
    const QRegularExpression expression( pattern );
    if ( !expression.isValid() )
        return false;
    *compiled = expression;
    return true;
}

bool printableName( const QString& name )
{
    if ( name.isEmpty() || name.size() > MaxCarrierNameLength )
        return false;
    return std::all_of( name.cbegin(), name.cend(), []( QChar c ) { return c.isPrint(); } );
}

// The protocol route names (PreviewDecoderSettings::isDissectorName).
bool protocolName( const QString& value )
{
    static const QRegularExpression pattern( "\\A[A-Za-z][A-Za-z0-9_.-]{0,127}\\z" );
    return pattern.match( value ).hasMatch();
}

// The structural checks: keys, types, sizes, compiling patterns and their named groups.
std::optional<Carrier> parseCarrier( const QVariant& value )
{
    if ( value.userType() != QMetaType::QVariantMap )
        return std::nullopt;
    const auto map = value.toMap();
    for ( auto item = map.cbegin(); item != map.cend(); ++item ) {
        if ( !CarrierKeys.contains( item.key() ) || item.value().userType() != QMetaType::QString )
            return std::nullopt;
    }
    Carrier carrier;
    carrier.name = map.value( "name" ).toString();
    carrier.protocol = map.value( "protocol" ).toString();
    const auto prefix = map.value( "bodyPrefix" ).toString();
    carrier.bodyPrefix = prefix.toUtf8();
    QRegularExpression start;
    if ( !printableName( carrier.name ) || !protocolName( carrier.protocol )
         || prefix.size() > MaxCarrierPrefixLength
         || !compiledPattern( map.value( "start" ), &start )
         || !compiledPattern( map.value( "writeMarker" ), &carrier.marker ) )
        return std::nullopt;
    const auto startGroups = start.namedCaptureGroups();
    if ( !startGroups.contains( "writer" ) || !startGroups.contains( "request" )
         || !carrier.marker.namedCaptureGroups().contains( "writer" )
         || carrier.marker.match( QString() ).hasMatch() )
        return std::nullopt;
    carrier.start = QRegularExpression( QRegularExpression::anchoredPattern( start.pattern() ) );
    carrier.patterns << start.pattern() << carrier.marker.pattern();
    if ( map.contains( "trailer" ) ) {
        QRegularExpression trailer;
        if ( !compiledPattern( map.value( "trailer" ), &trailer ) )
            return std::nullopt;
        carrier.trailer = QRegularExpression( "(?:" + trailer.pattern() + ")\\z" );
        carrier.hasTrailer = true;
        carrier.patterns << trailer.pattern();
    }
    if ( !carrier.start.isValid() || ( carrier.hasTrailer && !carrier.trailer.isValid() ) )
        return std::nullopt;
    return carrier;
}

QVector<Carrier> parseCarriers( const QVariantList& values )
{
    QVector<Carrier> carriers;
    for ( const auto& value : values ) {
        if ( carriers.size() >= MaxAssemblyCarriers )
            break;
        if ( auto carrier = parseCarrier( value ) )
            carriers.push_back( *carrier );
        else
            LOG_DEBUG << "Preview assembly carrier skipped: invalid definition";
    }
    return carriers;
}

QString trimRecordEnd( QString line )
{
    while ( line.endsWith( '\r' ) )
        line.chop( 1 );
    return line;
}

bool acceptedHost( const QString& header, const QStringList& hosts )
{
    static const QRegularExpression field( R"(^Host:[ \t]*(\S+)[ \t]*$)",
                                           QRegularExpression::CaseInsensitiveOption );
    const auto host = field.match( header );
    return host.hasMatch()
           && ( hosts.isEmpty() || hosts.contains( host.captured( 1 ), Qt::CaseInsensitive ) );
}

// A row of the snapshot: its direction (RX, TX, or raw without the envelope) and payload.
struct Row {
    QString direction;
    QString payload;
};

QVector<Row> envelopeRows( const QStringList& lines )
{
    // The envelope of previewassembly.cpp.
    static const QRegularExpression envelope(
        R"(^[0-9]{2}/[0-9]{2}/[0-9]{4} [0-9]{2}:[0-9]{2}:[0-9]{2}\.[0-9]{3} \[(RX|TX)\] - (.*)$)" );
    QVector<Row> rows;
    rows.reserve( lines.size() );
    for ( const auto& line : lines ) {
        const auto text = trimRecordEnd( line );
        const auto wrapper = envelope.match( text );
        rows.push_back( wrapper.hasMatch() ? Row{ wrapper.captured( 1 ), wrapper.captured( 2 ) }
                                           : Row{ QStringLiteral( "raw" ), text } );
    }
    return rows;
}

// One write of a row: the writer that wrote it and its text (markers removed).
struct Write {
    QString writer;
    QString text;
};

// Why a row could not be split into writes.
enum class SplitProblem { None, ZeroWidth, PatternLimit, TimeLimit };

// Splits a row payload at the write markers. Text before the first marker continues the write
// of `last` (the writer that wrote last); `last` becomes the writer of the row's last write.
// A marker that matches no text cannot split a row (ZeroWidth). A match that PCRE2 gives up on
// (its match limit or JIT stack: Qt then returns an invalid match) leaves the row unread
// (PatternLimit), and so does the scan's time budget between two matches (TimeLimit).
QVector<Write> splitWrites( const QString& payload, const QRegularExpression& marker, QString* last,
                            const QElapsedTimer& clock, SplitProblem* problem )
{
    QVector<Write> writes;
    QString writer = *last;
    qsizetype position = 0;
    bool marked = false;
    for ( qsizetype offset = 0; offset <= payload.size(); ) {
        if ( clock.elapsed() > CarrierScanBudgetMs ) {
            *problem = SplitProblem::TimeLimit;
            return {};
        }
        const auto match = marker.match( payload, offset );
        if ( !match.isValid() ) {
            *problem = SplitProblem::PatternLimit;
            return {};
        }
        if ( !match.hasMatch() )
            break;
        if ( match.capturedLength() == 0 ) {
            *problem = SplitProblem::ZeroWidth;
            return {};
        }
        offset = match.capturedEnd();
        if ( marked || match.capturedStart() > 0 )
            writes.push_back(
                { writer, payload.mid( position, match.capturedStart() - position ) } );
        marked = true;
        writer = match.captured( "writer" );
        position = match.capturedEnd();
    }
    writes.push_back( { writer, payload.mid( position ) } );
    *last = writer;
    return writes;
}

// The stream of one writer in one direction.
struct Stream {
    QString writer;
    QString last;
    QString flow;
    QStringList header;
    QVector<int> headerRows; // the start row and the header rows
    bool inBody = false;
    bool rejected = false; // the header was refused: rows are kept for the reason only
    bool counting = false; // past MaxBodyBytes: rows are kept, the body is not
    // Past the carrier's message limit: followed to its end (so its rows are not taken for
    // another stream's) without a message, its body only counted.
    bool overBudget = false;
    qint64 expected = 0;
    qint64 counted = 0;
    int message = -1;
    QByteArray body;
};

// How a carrier's scan ended: every row read (Done), every row read but messages past the
// carrier's limit left out (MessageLimit), or stopped at the time budget (TimeLimit).
enum class ScanEnd { Done, MessageLimit, TimeLimit };

class CarrierScan {
public:
    CarrierScan( const Carrier& carrier, const QVector<Row>& rows, quint64 firstPhysicalLine,
                 const QStringList& httpHosts, CarrierScanResult* out, int messageBudget,
                 const QElapsedTimer& clock )
        : carrier_( carrier )
        , rows_( rows )
        , first_( firstPhysicalLine )
        , hosts_( httpHosts )
        , out_( *out )
        , budget_( messageBudget )
        , clock_( clock )
    {
    }

    ScanEnd run()
    {
        static const QRegularExpression requestLine(
            R"(^[!#$%&'*+.^_`|~0-9A-Za-z-]+ \S+ HTTP/1\.[01]$)" );
        for ( int row = 0; row < rows_.size(); ++row ) {
            if ( clock_.elapsed() > CarrierScanBudgetMs ) {
                stopAll( "assembly_time_limit" );
                return ScanEnd::TimeLimit;
            }
            const auto& [ direction, payload ] = rows_[ row ];
            if ( payload.size() > MaxCarrierRowChars ) {
                // Its writer and text are never read, so no stream of its direction can be
                // known to go on past it.
                if ( streams_.contains( direction ) )
                    endAtUnreadRow( direction, row, "row_limit" );
                continue;
            }
            const auto start = carrier_.start.match( payload );
            if ( !start.isValid() ) {
                // PCRE2 gave up on the start pattern for this row: the row is unread too.
                LOG_DEBUG << "Preview assembly carrier start pattern hit a match limit carrier="
                          << carrier_.name << " row=" << row;
                if ( streams_.contains( direction ) )
                    endAtUnreadRow( direction, row, "pattern_limit" );
                continue;
            }
            if ( start.hasMatch() && requestLine.match( start.captured( "request" ) ).hasMatch() ) {
                // Only a start in the same direction replaces a stream.
                if ( streams_.contains( direction ) )
                    stop( direction, "new_message" );
                Stream stream;
                stream.writer = start.captured( "writer" );
                stream.last = stream.writer;
                stream.flow = carrier_.name + ":" + stream.writer;
                stream.header = QStringList{ start.captured( "request" ) };
                stream.headerRows = { row };
                streams_.insert( direction, stream );
                continue;
            }
            if ( !streams_.contains( direction ) )
                continue;
            if ( follow( direction, row, payload ) == ScanEnd::TimeLimit ) {
                stopAll( "assembly_time_limit" );
                return ScanEnd::TimeLimit;
            }
        }
        for ( const auto& direction : streams_.keys() )
            stop( direction,
                  streams_.value( direction ).inBody ? "message_incomplete" : "header_incomplete" );
        return countLimited_ ? ScanEnd::MessageLimit : ScanEnd::Done;
    }

private:
    void stop( const QString& direction, const QString& reason )
    {
        const auto stream = streams_.take( direction );
        if ( stream.message >= 0 && out_.messages[ stream.message ].reason.isEmpty() )
            out_.messages[ stream.message ].reason = reason;
        if ( stream.message < 0 && !stream.rejected && !stream.inBody && diagnostics_ < budget_ ) {
            // Ended in its header (by the snapshot's end, a new start, an unread row or the
            // time budget): an incomplete message of its start and header rows, with the reason.
            PreviewAssembly message;
            message.state = "incomplete";
            message.protocol = carrier_.protocol;
            message.flow = stream.flow;
            message.reason = reason;
            for ( const auto row : stream.headerRows )
                message.physicalLines << first_ + static_cast<quint64>( row );
            out_.messages.push_back( message );
            ++diagnostics_;
        }
        LOG_DEBUG << "Preview assembly stream stopped flow=" << stream.flow << " reason=" << reason;
    }
    // A row in a stream's direction that the carrier patterns could not read (too long:
    // `row_limit`; PCRE2 gave up: `pattern_limit`) ends the stream. A message keeps the row, so
    // selecting it reports why.
    void endAtUnreadRow( const QString& direction, int row, const QString& reason )
    {
        auto& stream = streams_[ direction ];
        if ( stream.message < 0 )
            stream.headerRows << row;
        else if ( !stream.rejected )
            out_.messages[ stream.message ].physicalLines << first_ + static_cast<quint64>( row );
        stop( direction, reason );
    }
    void stopAll( const QString& reason )
    {
        for ( const auto& direction : streams_.keys() )
            stop( direction, reason );
    }
    // A row of a stream's direction.
    ScanEnd follow( const QString& direction, int row, const QString& payload )
    {
        auto& stream = streams_[ direction ];
        auto problem = SplitProblem::None;
        const auto writes = splitWrites( payload, carrier_.marker, &stream.last, clock_, &problem );
        if ( problem == SplitProblem::TimeLimit )
            return ScanEnd::TimeLimit;
        if ( problem == SplitProblem::ZeroWidth ) {
            LOG_WARNING << "Preview assembly carrier write marker matched no text carrier="
                        << carrier_.name;
            stop( direction, "zero_width_write_marker" );
            return ScanEnd::Done;
        }
        if ( problem == SplitProblem::PatternLimit ) {
            LOG_DEBUG << "Preview assembly carrier write marker hit a match limit carrier="
                      << carrier_.name << " row=" << row;
            endAtUnreadRow( direction, row, "pattern_limit" );
            return ScanEnd::Done;
        }
        bool involved = false;
        QString text;
        for ( const auto& write : writes ) {
            if ( write.writer == stream.writer ) {
                involved = true;
                text += write.text;
            }
        }
        if ( !involved )
            return ScanEnd::Done; // another writer's row, interleaved
        if ( stream.rejected ) {
            if ( stream.message >= 0 )
                out_.messages[ stream.message ].physicalLines
                    << first_ + static_cast<quint64>( row );
            return ScanEnd::Done;
        }
        if ( !stream.inBody ) {
            stream.headerRows << row;
            header( direction, trimRecordEnd( text ) );
            return ScanEnd::Done;
        }
        if ( stream.overBudget ) {
            stream.counted += text.toUtf8().size();
            if ( stream.counted >= stream.expected )
                stop( direction, "message_count_limit" );
            return ScanEnd::Done;
        }
        if ( !text.isEmpty() )
            body( direction, row, text );
        return ScanEnd::Done;
    }
    // A header line of a stream; an empty one ends the header.
    void header( const QString& direction, const QString& line )
    {
        static const QRegularExpression lengthField( R"(^Content-Length[ \t]*:(.*)$)",
                                                     QRegularExpression::CaseInsensitiveOption );
        static const QRegularExpression digits( R"(^[ \t]*([0-9]{1,8})[ \t]*$)" );
        auto& stream = streams_[ direction ];
        if ( !line.isEmpty() ) {
            stream.header << line;
            return;
        }
        qint64 expected = -1;
        int lengths = 0;
        bool malformed = false;
        bool host = false;
        for ( int i = 1; i < stream.header.size(); ++i ) {
            const auto field = lengthField.match( stream.header[ i ] );
            if ( field.hasMatch() ) {
                ++lengths;
                const auto value = digits.match( field.captured( 1 ) );
                malformed = malformed || !value.hasMatch();
                if ( value.hasMatch() )
                    expected = value.captured( 1 ).toLongLong();
            }
            host = host || acceptedHost( stream.header[ i ], hosts_ );
        }
        if ( lengths == 0 )
            return reject( direction, "missing_content_length" );
        if ( lengths > 1 || malformed || expected <= 0 )
            return reject( direction, "invalid_content_length" );
        if ( !host )
            return reject( direction, "host_not_accepted" );
        stream.inBody = true;
        if ( accepted_ >= budget_ ) {
            // Past the limit only this message is left out: the kept streams go on.
            countLimited_ = true;
            stream.overBudget = true;
            stream.expected = expected;
            return;
        }
        ++accepted_;
        PreviewAssembly message;
        message.state = "incomplete";
        message.protocol = carrier_.protocol;
        message.flow = stream.flow;
        message.expectedBytes = expected;
        if ( expected > MaxBodyBytes ) {
            // Its rows are still followed (the target selects the message), its body is not kept.
            message.state = "limited";
            message.reason = "message_limit";
            stream.counting = true;
        }
        out_.messages.push_back( message );
        stream.message = static_cast<int>( out_.messages.size() ) - 1;
    }
    // A refused header: no carrier message (nothing to decode differently), but its rows, and the
    // writer's rows after them until the next start, say why.
    void reject( const QString& direction, const QString& reason )
    {
        auto& stream = streams_[ direction ];
        stream.rejected = true;
        if ( diagnostics_ >= budget_ ) {
            // Past the bound of diagnostic records: refused all the same, without a record.
            stream.message = -1;
            return;
        }
        PreviewAssembly message;
        message.flow = stream.flow;
        message.reason = reason;
        for ( const auto row : std::as_const( stream.headerRows ) )
            message.physicalLines << first_ + static_cast<quint64>( row );
        out_.messages.push_back( message );
        ++diagnostics_;
        stream.message = static_cast<int>( out_.messages.size() ) - 1;
        LOG_DEBUG << "Preview assembly stream request refused flow=" << stream.flow
                  << " reason=" << reason;
    }
    void body( const QString& direction, int row, const QString& text )
    {
        auto& stream = streams_[ direction ];
        auto& message = out_.messages[ stream.message ];
        message.physicalLines << first_ + static_cast<quint64>( row );
        const auto bytes = text.toUtf8();
        if ( stream.counting ) {
            message.receivedBytes += bytes.size();
            if ( message.receivedBytes >= message.expectedBytes )
                stop( direction, "message_limit" );
            return;
        }
        if ( stream.body.size() + bytes.size() > message.expectedBytes ) {
            message.receivedBytes = stream.body.size() + bytes.size();
            stop( direction, "message_overrun" );
            return;
        }
        stream.body += bytes;
        message.receivedBytes = stream.body.size();
        message.text = QString::fromUtf8( stream.body );
        if ( message.receivedBytes == message.expectedBytes ) {
            const auto trailer = carrier_.hasTrailer ? carrier_.trailer.match( message.text )
                                                     : QRegularExpressionMatch();
            if ( !stream.body.startsWith( carrier_.bodyPrefix ) )
                stop( direction, "invalid_message_prefix" );
            else if ( carrier_.hasTrailer && !trailer.isValid() )
                stop( direction, "pattern_limit" );
            else if ( carrier_.hasTrailer && !trailer.hasMatch() )
                stop( direction, "invalid_message_trailer" );
            else {
                message.state = "complete";
                LOG_DEBUG << "Preview assembly stream complete flow=" << stream.flow
                          << " bytes=" << stream.body.size();
                streams_.remove( direction );
            }
        }
    }

    const Carrier& carrier_;
    const QVector<Row>& rows_;
    const quint64 first_;
    const QStringList& hosts_;
    CarrierScanResult& out_;
    // Each carrier keeps up to budget_ messages of its own (accepted_), and apart from them up to
    // budget_ diagnostic records (diagnostics_: refused requests and streams cut off in their
    // header), so that neither kind uses up the other's room.
    const int budget_;
    int accepted_ = 0;
    int diagnostics_ = 0;
    bool countLimited_ = false; // a message past the limit was left out
    const QElapsedTimer& clock_;
    QHash<QString, Stream> streams_; // by direction
};
} // namespace

CarrierScanResult scanAssemblyCarriers( const QStringList& lines, quint64 firstPhysicalLine,
                                        const QStringList& httpHosts, const QVariantList& carriers,
                                        int messageBudget )
{
    CarrierScanResult result;
    const auto parsed = parseCarriers( carriers );
    if ( parsed.isEmpty() )
        return result;
    QElapsedTimer clock;
    clock.start();
    const auto rows = envelopeRows( lines );
    for ( const auto& carrier : parsed ) {
        const auto end = CarrierScan( carrier, rows, firstPhysicalLine, httpHosts, &result,
                                      messageBudget, clock )
                             .run();
        if ( end == ScanEnd::MessageLimit ) {
            // Only this carrier's messages past its limit are left out; the next carrier scans.
            result.limit = "message_count_limit";
            continue;
        }
        if ( end == ScanEnd::TimeLimit ) {
            result.limit = "assembly_time_limit";
            LOG_WARNING << "Preview assembly carrier scan stopped at its time budget carrier="
                        << carrier.name << " budget_ms=" << CarrierScanBudgetMs
                        << " rows=" << rows.size();
            break;
        }
    }
    return result;
}

QStringList assembledPreviewProtocols( const QVariantList& carriers )
{
    auto protocols = assembledPreviewProtocols();
    for ( const auto& carrier : parseCarriers( carriers ) ) {
        if ( !protocols.contains( carrier.protocol ) )
            protocols << carrier.protocol;
    }
    return protocols;
}

bool validAssemblyCarrier( const QVariant& value )
{
    const auto carrier = parseCarrier( value );
    if ( !carrier )
        return false;
    for ( const auto& pattern : carrier->patterns ) {
        const PatternShape shape( pattern );
        if ( shape.unsupportedSyntax() ) {
            LOG_DEBUG << "Preview assembly carrier refused: extended mode or a (*...) construct "
                         "in a pattern carrier="
                      << carrier->name;
            return false;
        }
        if ( shape.nestedRepeat() )
            return false;
    }
    // A write marker must take at least one character: one that matches none cannot split.
    const PatternShape marker( carrier->patterns.at( 1 ) );
    return marker.minLength() > 0 && !marker.resetsStart();
}

bool assemblyBlocksDecoding( const QVariantMap& assembly )
{
    return !assembly.value( "protocol" ).toString().isEmpty()
           && assembly.value( "state" ) != "complete";
}

int previewMessageStartRow( const QStringList& lines, const QStringList& httpHosts,
                            const QVariantList& carriers )
{
    constexpr int MaxRows = 1024;
    if ( lines.size() > MaxRows )
        return -1;
    const auto scan = scanAssemblyCarriers( lines, 0, httpHosts, carriers, 64 );
    const PreviewAssembly* chosen = nullptr;
    for ( const auto& message : scan.messages ) {
        if ( message.physicalLines.isEmpty() || message.protocol.isEmpty()
             || message.expectedBytes <= 0 )
            continue; // no rows, a refused request, or one cut off in its header
        if ( message.state == "complete" ) {
            chosen = &message;
            break;
        }
        if ( !chosen )
            chosen = &message;
    }
    return chosen ? static_cast<int>( chosen->physicalLines.front() ) : -1;
}
