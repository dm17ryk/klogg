#include "processstepsafety.h"

#include <algorithm>

namespace cilogg::plugins::processstep {

namespace {
bool isSeparator( QChar character )
{
    return character == QLatin1Char( '/' ) || character == QLatin1Char( '\\' );
}

bool isDriveLetter( QChar character )
{
    return ( character >= QLatin1Char( 'a' ) && character <= QLatin1Char( 'z' ) )
           || ( character >= QLatin1Char( 'A' ) && character <= QLatin1Char( 'Z' ) );
}

// Where the one colon a program may hold is in the trimmed `path`: a drive's, at index 1 ("C:...")
// or right after a "\\?\" or "\\.\" prefix ("\\?\C:..."); -1 when the path starts with no drive.
qsizetype driveColon( const QString& path )
{
    if ( path.size() >= 2 && isDriveLetter( path.at( 0 ) ) && path.at( 1 ) == QLatin1Char( ':' ) ) {
        return 1;
    }
    const bool prefixed = path.size() >= 6 && isSeparator( path.at( 0 ) )
                          && isSeparator( path.at( 1 ) )
                          && ( path.at( 2 ) == QLatin1Char( '?' ) || path.at( 2 ) == QLatin1Char( '.' ) )
                          && isSeparator( path.at( 3 ) ) && isDriveLetter( path.at( 4 ) )
                          && path.at( 5 ) == QLatin1Char( ':' );
    return prefixed ? 5 : -1;
}

// Where the last path component (the file name) of `path` starts: after the last separator or
// the drive's colon ("C:name" is drive-relative, still "name").
qsizetype fileNameStart( const QString& path )
{
    return std::max( { path.lastIndexOf( QLatin1Char( '/' ) ), path.lastIndexOf( QLatin1Char( '\\' ) ),
                       path.lastIndexOf( QLatin1Char( ':' ) ) } )
           + 1;
}

bool isTrailingDotOrSpace( QChar character )
{
    return character == QLatin1Char( '.' ) || character.isSpace();
}

// A code point a program or a working directory may not hold (review round 4).
bool isControlCharacter( char32_t codePoint )
{
    if ( codePoint == U' ' ) {
        return false;
    }
    if ( QChar::isSpace( codePoint ) ) {
        return true;
    }
    const auto category = QChar::category( codePoint );
    return category == QChar::Other_Control || category == QChar::Other_Format;
}
} // namespace

bool holdsControlCharacter( const QString& text )
{
    // By code point, so a format character outside the BMP (U+E0001, a surrogate pair) counts.
    for ( qsizetype index = 0; index < text.size(); ++index ) {
        const auto unit = text.at( index );
        char32_t codePoint = unit.unicode();
        if ( unit.isHighSurrogate() && index + 1 < text.size()
             && text.at( index + 1 ).isLowSurrogate() ) {
            codePoint = QChar::surrogateToUcs4( unit, text.at( index + 1 ) );
            ++index;
        }
        if ( isControlCharacter( codePoint ) ) {
            return true;
        }
    }
    return false;
}

bool hasPlaceholder( const QString& text )
{
    return text.contains( QLatin1String( "${" ) );
}

bool holdsNonDriveColon( const QString& program )
{
    const auto path = program.trimmed();
    const auto allowed = driveColon( path );
    for ( qsizetype index = 0; index < path.size(); ++index ) {
        if ( path.at( index ) == QLatin1Char( ':' ) && index != allowed ) {
            return true;
        }
    }
    return false;
}

QString normalisedProgram( const QString& program )
{
    auto path = program.trimmed();
    // Windows strips trailing dots and spaces when it resolves a path ("x.bat." is x.bat).
    auto end = path.size();
    while ( end > 0 && isTrailingDotOrSpace( path.at( end - 1 ) ) ) {
        --end;
    }
    path.truncate( end );
    return path;
}

bool parsesOwnArguments( const QString& program )
{
    const auto path = normalisedProgram( program );
    const auto name = path.mid( fileNameStart( path ) ).toLower();
    return name == QLatin1String( "cmd" ) || name == QLatin1String( "cmd.exe" )
           || name.endsWith( QLatin1String( ".bat" ) ) || name.endsWith( QLatin1String( ".cmd" ) );
}

Refusal refusal( const QString& program, const QString& workingDirectory,
                 const QStringList& arguments )
{
    if ( hasPlaceholder( program ) ) {
        return Refusal::ProgramPlaceholder;
    }
    if ( holdsControlCharacter( program ) ) {
        return Refusal::ProgramControlCharacter;
    }
    if ( program.contains( QLatin1Char( '"' ) ) ) {
        return Refusal::ProgramQuoted;
    }
    if ( holdsNonDriveColon( program ) ) {
        return Refusal::ProgramColon;
    }
    if ( hasPlaceholder( workingDirectory ) ) {
        return Refusal::WorkingDirectoryPlaceholder;
    }
    if ( holdsControlCharacter( workingDirectory ) ) {
        return Refusal::WorkingDirectoryControlCharacter;
    }
    if ( parsesOwnArguments( program )
         && std::any_of( arguments.cbegin(), arguments.cend(), hasPlaceholder ) ) {
        return Refusal::InterpreterArgumentPlaceholder;
    }
    return Refusal::None;
}

} // namespace cilogg::plugins::processstep
