// Workbench I01a (#364): the masking step of message templates.

#include "patternanalysis.h"

#include <algorithm>

namespace klogg::patterns {

bool MaskRule::operator==( const MaskRule& other ) const
{
    return id == other.id && pattern == other.pattern && placeholder == other.placeholder
           && action == other.action && sensitive == other.sensitive && enabled == other.enabled;
}

namespace {

MaskRule secretRule( const QString& id, const QString& pattern, const QString& placeholder )
{
    return { id, pattern, placeholder, MaskAction::Mask, true, true };
}

MaskRule maskRule( const QString& id, const QString& pattern, const QString& placeholder )
{
    return { id, pattern, placeholder, MaskAction::Mask, false, true };
}

// A quoted value, escaped quotes included. The loop is unrolled and possessive, so a long value
// with many escapes keeps no backtracking frames (a full match stack would leave the line
// unmasked). Functions, not namespace-scope objects: a request built during static
// initialization must not see them empty.
QString doubleQuoted()
{
    return QStringLiteral( R"re("[^"\\]*+(?:\\.[^"\\]*+)*+")re" );
}

QString singleQuoted()
{
    return QStringLiteral( R"re('[^'\\]*+(?:\\.[^'\\]*+)*+')re" );
}

// The value of a secret field: quoted (also with escaped quotes, as in JSON inside a JSON
// string), a quote that is never closed (to the end of the line), an authorization scheme and
// its credentials, or a bare run up to a separator.
QString secretValue()
{
    return QStringLiteral( "(?:" ) + doubleQuoted() + QLatin1Char( '|' ) + singleQuoted()
           + QStringLiteral( R"re(|\\+"[^"\\]*+(?:\\(?!")[^"\\]*+)*+\\+")re"
                             R"re(|"[^\r\n]*|'[^\r\n]*)re"
                             R"re(|(?:basic|bearer|digest|token)\s+[^\s,;}&]+|[^\s,;}&]+))re" );
}

std::vector<MaskRule> privacyRules()
{
    // Every rule starts where its first character cannot continue a longer run, and every
    // repeat is bounded or possessive, so a long line is scanned in linear time.
    return {
        // An authorization or cookie header is a secret as a whole, to the end of the line
        // unless quoted. \K keeps the field name visible: only the value is claimed.
        secretRule( QStringLiteral( "authorization" ),
                    QStringLiteral( R"re((?i)(?<![\w-])(?:(?:proxy-)?authorization|(?:set-)?cookie))re"
                                    R"re((?:\\*["'])?\s*[=:]\s*\K(?:)re" )
                        + doubleQuoted() + QLatin1Char( '|' ) + singleQuoted()
                        + QStringLiteral( R"re(|[^\r\n]+))re" ),
                    QStringLiteral( "<SECRET>" ) ),
        // A field named like a secret: password=, accessToken:, "client_secret": "...",
        // {\"pwd\":\"...\"}. The long words count anywhere in the name; the short ones (pass,
        // pw, pwd, auth) only as a whole part of it, so author= and bypass= stay. Privacy first:
        // a field that only contains such a word (token_ttl=3600) is masked too; only the values
        // true, false, null and none are left.
        secretRule( QStringLiteral( "secret" ),
                    QStringLiteral( R"re((?i)(?<![\w-]))re"
                                    R"re((?:[\w-]{0,40}?(?:password|passwd|passphrase|secret|token)re"
                                    R"re(|credentials?|private[_-]?key|access[_-]?key|api[_-]?key)re"
                                    R"re(|session[_-]?(?:id|key))[\w-]{0,40})re"
                                    R"re(|(?:[a-z0-9]{1,40}[_-]){0,3}(?:pass|pwd|pw|auth))re"
                                    R"re((?:[_-][a-z0-9]{1,40}){0,3}))re"
                                    R"re((?:\\*["'])?\s*[=:]\s*\K(?!(?:true|false|null|none)\b))re" )
                        + secretValue(),
                    QStringLiteral( "<SECRET>" ) ),
        // A command-line option followed by its value: --password hunter2.
        secretRule( QStringLiteral( "secret-option" ),
                    QStringLiteral( R"re((?i)(?<![\w-])--?(?:password|passwd|passphrase|pass|pwd)re"
                                    R"re(|token|secret|api[_-]?key)\s+\K(?!-)[^\s,;]+)re" ),
                    QStringLiteral( "<SECRET>" ) ),
        // The password of a URL: scheme://user:password@host, the user may be empty
        // (redis://:password@host). A raw "@" in the password is taken up to the last one, as
        // URL parsers do; a raw "/" cannot be in the user part of a URL (RFC 3986).
        secretRule( QStringLiteral( "url-password" ),
                    QStringLiteral( R"re((?i)(?<![a-z0-9+.-])[a-z][a-z0-9+.-]*://[^/\s:@]*:\K)re"
                                    R"re([^/\s@]+(?:@[^/\s@]*)*(?=@))re" ),
                    QStringLiteral( "<SECRET>" ) ),
        secretRule( QStringLiteral( "bearer" ),
                    QStringLiteral( R"re((?i)\bbearer\s+\K[A-Za-z0-9._~+/=-]+)re" ),
                    QStringLiteral( "<SECRET>" ) ),
        // Values that look like keys on their own:
        // - a private key block, its body too (newlines escaped or turned into spaces);
        // - well-known token prefixes and JSON web tokens;
        // - a run of 32 or more letters, digits, "-" and "_" with upper case, lower case and two
        //   digits (base64url included);
        // - a run of 40 or more base64 characters with "+" or "/" (an unpadded base64 secret)
        //   and a "+" or two digits, that does not start with "/", has no "//" and is not
        //   followed by "." (a path);
        // - padded base64.
        // Lower-case names and paths and plain hex (UUIDs, hashes) are left to the later rules;
        // a random key in one case only is not recognized.
        secretRule( QStringLiteral( "key" ),
                    // The body repeat is possessive and unbounded: its two branches never
                    // overlap, so it is linear, and a bounded repeat of a group would be copied
                    // once per count and make the expression too large to compile.
                    QStringLiteral( R"re(-----BEGIN [A-Z ]*PRIVATE KEY-----(?:[A-Za-z0-9+/= ]|\\[nrt])*+)re"
                                    R"re((?:-----END [A-Z ]*PRIVATE KEY-----)?)re"
                                    R"re(|\b(?:AKIA|ASIA)[0-9A-Z]{16}\b)re"
                                    R"re(|\bAIza[0-9A-Za-z_-]{35})re"
                                    R"re(|\b(?:gh[pousr]_|github_pat_|glpat-|xox[abprs]-|sk-)re"
                                    R"re(|(?:sk|rk|pk)_(?:live|test)_|npm_)[A-Za-z0-9_-]{16,})re"
                                    R"re(|\bSG\.[A-Za-z0-9_-]{16,}\.[A-Za-z0-9_-]{16,})re"
                                    R"re(|\bya29\.[A-Za-z0-9_-]{16,})re"
                                    R"re(|\beyJ[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+\.[A-Za-z0-9_-]+)re"
                                    R"re(|(?<![A-Za-z0-9+/_-])(?=[A-Za-z_-]*\d[A-Za-z_-]*\d))re"
                                    R"re((?=[A-Z0-9_-]*[a-z])(?=[a-z0-9_-]*[A-Z]))re"
                                    R"re([A-Za-z0-9_-]{32,}(?![A-Za-z0-9+/=_-]))re"
                                    R"re(|(?<![A-Za-z0-9+/._-])(?!/)(?![A-Za-z0-9+/]*//))re"
                                    R"re((?=[A-Za-z0-9/]*\+|[A-Za-z+/]*\d[A-Za-z+/]*\d))re"
                                    R"re((?=[A-Za-z+/]*\d)(?=[A-Z0-9+/]*[a-z])(?=[a-z0-9+/]*[A-Z]))re"
                                    R"re((?=[A-Za-z0-9]*[+/])[A-Za-z0-9+/]{40,}={0,2}(?![A-Za-z0-9+/=._-]))re"
                                    R"re(|(?<![A-Za-z0-9+/=_-])(?=[A-Za-z+/]*\d)[A-Za-z0-9+/]{30,}={1,2})re"
                                    R"re((?![A-Za-z0-9+/=_-]))re" ),
                    QStringLiteral( "<KEY>" ) ),
        secretRule( QStringLiteral( "email" ),
                    QStringLiteral( R"re((?<![\p{L}\p{N}._%+-])[\p{L}\p{N}._%+-]+@[\p{L}\p{N}-]+)re"
                                    R"re((?:\.[\p{L}\p{N}-]+)+)re" ),
                    QStringLiteral( "<EMAIL>" ) ),
    };
}

std::vector<MaskRule> valueRules()
{
    return {
        // Error and status codes are kept and pinned: status=200 and status=500 differ. A code
        // is a whole number of at most four digits: "error 10.0.0.5" or "err 2026-12-10" is an
        // address or a date after the word, and "code 482913" (a one-time code, a count) is a
        // value, all left to the later rules.
        { QStringLiteral( "status-code" ),
          QStringLiteral( R"re(\bHTTP/\d(?:\.\d)?\s+\d{3}\b(?![.:/-]\w))re"
                          R"re(|(?i)\b(?:status|code|err|error|errno|rc|ret|exit))re"
                          R"re((?:[ _-]?(?:code|status))?["']?\s*+[=:]?+\s*+[-+]?\d{1,4}\b(?![.:/-]\w))re" ),
          QString(), MaskAction::Keep, false, true },
        maskRule( QStringLiteral( "uuid" ),
                  QStringLiteral( "\\b[0-9A-Fa-f]{8}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-[0-9A-Fa-f]{4}-"
                                  "[0-9A-Fa-f]{12}\\b" ),
                  QStringLiteral( "<UUID>" ) ),
        // IPv6 and IPv4 go before MAC and time: their groups would match those rules in part.
        // Every form may end in an IPv4 tail (::ffff:192.168.1.5). A compressed form needs a
        // digit, so a scoped name of hex letters (Face::Add) stays.
        maskRule( QStringLiteral( "ipv6" ),
                  QStringLiteral( "\\b(?:[0-9A-Fa-f]{1,4}:){6}"
                                  "(?:\\d{1,3}(?:\\.\\d{1,3}){3}|[0-9A-Fa-f]{1,4}:[0-9A-Fa-f]{1,4})"
                                  "(?![\\w:]|\\.\\d)|"
                                  "\\b(?=[A-Fa-f:.]{0,45}\\d)(?:[0-9A-Fa-f]{1,4}:){1,7}:"
                                  "(?:(?:[0-9A-Fa-f]{1,4}:){0,6}(?:\\d{1,3}(?:\\.\\d{1,3}){3}|"
                                  "[0-9A-Fa-f]{1,4}))?(?![\\w:]|\\.\\d)|"
                                  "(?<![\\w:])(?=[A-Fa-f:.]{0,45}\\d)::(?:[0-9A-Fa-f]{1,4}:){0,6}"
                                  "(?:\\d{1,3}(?:\\.\\d{1,3}){3}|[0-9A-Fa-f]{1,4})(?![\\w:]|\\.\\d)" ),
                  QStringLiteral( "<IP>" ) ),
        // Exactly four parts: a longer dotted run (a version such as 1.2.3.4.5) is a number.
        maskRule( QStringLiteral( "ipv4" ),
                  QStringLiteral( "(?<![\\d.])\\b(?:(?:25[0-5]|2[0-4]\\d|1?\\d?\\d)\\.){3}"
                                  "(?:25[0-5]|2[0-4]\\d|1?\\d?\\d)\\b(?!\\.?\\d)" ),
                  QStringLiteral( "<IP>" ) ),
        maskRule( QStringLiteral( "mac" ),
                  QStringLiteral( "(?<![\\w:-])[0-9A-Fa-f]{2}(?:[:-][0-9A-Fa-f]{2}){5}(?![\\w:-])" ),
                  QStringLiteral( "<MAC>" ) ),
        maskRule( QStringLiteral( "datetime" ),
                  QStringLiteral( "\\b(?:Jan|Feb|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov|Dec)\\s+\\d{1,2}"
                                  "\\s+\\d{2}:\\d{2}:\\d{2}\\b|"
                                  "\\b\\d{4}-\\d{2}-\\d{2}(?:[T ]\\d{2}:\\d{2}(?::\\d{2}(?:[.,]\\d+)?)?"
                                  "(?:Z|[+-]\\d{2}:?\\d{2})?)?(?![\\w:])|"
                                  "\\b\\d{1,2}:\\d{2}:\\d{2}(?:[.,]\\d+)?\\b" ),
                  QStringLiteral( "<TS>" ) ),
        maskRule( QStringLiteral( "hex" ),
                  QStringLiteral( "\\b0[xX][0-9A-Fa-f]+\\b|"
                                  "\\b(?=[0-9A-Fa-f]*\\d)(?=[0-9A-Fa-f]*[A-Fa-f])[0-9A-Fa-f]{8,}\\b" ),
                  QStringLiteral( "<HEX>" ) ),
        // A number with an optional unit after it ("12ms" -> "<NUM>ms"); not inside a word.
        maskRule( QStringLiteral( "number" ), QStringLiteral( "(?<![\\w.])-?\\d+(?:\\.\\d+)*" ),
                  QStringLiteral( "<NUM>" ) ),
    };
}

} // namespace

MaskProfile defaultMaskProfile()
{
    MaskProfile profile;
    profile.id = QStringLiteral( "default" );
    profile.version = 1;
    profile.rules = privacyRules();
    const auto values = valueRules();
    profile.rules.insert( profile.rules.end(), values.begin(), values.end() );
    return profile;
}

Masker::Masker( const MaskProfile& profile )
{
    for ( const auto& rule : profile.rules ) {
        if ( !rule.enabled ) {
            continue;
        }
        QRegularExpression expression( rule.pattern );
        // A kept value stays in the template text, so a sensitive rule must mask.
        const auto keepsSecret = rule.sensitive && rule.action == MaskAction::Keep;
        if ( rule.pattern.isEmpty() || !expression.isValid() || keepsSecret ) {
            invalid_.append( rule.id );
            continue;
        }
        expression.optimize();
        rules_.push_back( { rule, expression } );
    }
}

const MaskRule& Masker::rule( int index ) const
{
    return rules_.at( static_cast<size_t>( index ) ).rule;
}

QStringList Masker::activeRuleIds() const
{
    QStringList ids;
    for ( const auto& compiled : rules_ ) {
        ids.append( compiled.rule.id );
    }
    return ids;
}

QStringList Masker::invalidRuleIds() const
{
    return invalid_;
}

namespace {

// The line with every lone surrogate replaced by U+FFFD, the same length: a regular expression
// does not match ill-formed UTF-16, and a line must never skip masking.
QString wellFormed( const QString& text )
{
    QString line = text;
    for ( qsizetype i = 0; i < line.size(); ++i ) {
        const auto unit = line.at( i );
        if ( unit.isHighSurrogate() && i + 1 < line.size() && line.at( i + 1 ).isLowSurrogate() ) {
            ++i;
        }
        else if ( unit.isSurrogate() ) {
            line[ i ] = QChar::ReplacementCharacter;
        }
    }
    return line;
}

} // namespace

std::vector<MaskedSegment> Masker::mask( const QString& text ) const
{
    const auto line = wellFormed( text );
    const auto length = static_cast<size_t>( line.size() );
    // owner[i] is the claim that covers character i, or -1. A claim is one match of one rule.
    std::vector<int> owner( length, -1 );
    std::vector<int> claimRule;
    for ( size_t ruleIndex = 0; ruleIndex < rules_.size(); ++ruleIndex ) {
        auto matches = rules_[ ruleIndex ].expression.globalMatch( line );
        while ( matches.hasNext() ) {
            const auto match = matches.next();
            const auto start = static_cast<size_t>( match.capturedStart( 0 ) );
            const auto end = static_cast<size_t>( match.capturedEnd( 0 ) );
            if ( end <= start ) {
                continue;
            }
            const auto first = owner.begin() + static_cast<std::ptrdiff_t>( start );
            const auto last = owner.begin() + static_cast<std::ptrdiff_t>( end );
            if ( !std::all_of( first, last, []( int claim ) { return claim < 0; } ) ) {
                continue; // an earlier rule owns part of it
            }
            const auto claim = static_cast<int>( claimRule.size() );
            claimRule.push_back( static_cast<int>( ruleIndex ) );
            std::fill( first, last, claim );
        }
    }

    std::vector<MaskedSegment> segments;
    size_t position = 0;
    while ( position < length ) {
        const auto claim = owner[ position ];
        auto end = position + 1;
        while ( end < length && owner[ end ] == claim ) {
            ++end;
        }
        MaskedSegment segment;
        segment.original = line.mid( static_cast<qsizetype>( position ),
                                     static_cast<qsizetype>( end - position ) );
        if ( claim < 0 ) {
            segment.text = segment.original;
        }
        else {
            segment.ruleIndex = claimRule[ static_cast<size_t>( claim ) ];
            const auto& rule = this->rule( segment.ruleIndex );
            segment.text = rule.action == MaskAction::Mask ? rule.placeholder : segment.original;
        }
        segments.push_back( std::move( segment ) );
        position = end;
    }
    return segments;
}

QString Masker::maskedText( const QString& line ) const
{
    QString text;
    for ( const auto& segment : mask( line ) ) {
        text += segment.text;
    }
    return text;
}

} // namespace klogg::patterns
