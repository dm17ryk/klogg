#include "processstepsafety.h"

#include <algorithm>

namespace cilogg::plugins::processstep {

namespace {
// Where the last path component (the file name) of `path` starts: after the last separator, or
// after a drive ("C:name") when there is none.
qsizetype fileNameStart( const QString& path )
{
    const auto separator = std::max( path.lastIndexOf( QLatin1Char( '/' ) ),
                                     path.lastIndexOf( QLatin1Char( '\\' ) ) );
    if ( separator >= 0 ) {
        return separator + 1;
    }
    const bool drive = path.size() >= 2 && path.at( 1 ) == QLatin1Char( ':' )
                       && path.at( 0 ).isLetter();
    return drive ? 2 : 0;
}

bool isTrailingDotOrSpace( QChar character )
{
    return character == QLatin1Char( '.' ) || character.isSpace();
}
} // namespace

bool hasPlaceholder( const QString& text )
{
    return text.contains( QLatin1String( "${" ) );
}

QString normalisedProgram( const QString& program )
{
    auto path = program.trimmed();
    // An NTFS stream suffix ("x.bat::$DATA", "x.bat:stream") names the same file to run.
    const auto streamColon = path.indexOf( QLatin1Char( ':' ), fileNameStart( path ) );
    if ( streamColon >= 0 ) {
        path.truncate( streamColon );
    }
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
    if ( program.contains( QLatin1Char( '"' ) ) ) {
        return Refusal::ProgramQuoted;
    }
    if ( hasPlaceholder( workingDirectory ) ) {
        return Refusal::WorkingDirectoryPlaceholder;
    }
    if ( parsesOwnArguments( program )
         && std::any_of( arguments.cbegin(), arguments.cend(), hasPlaceholder ) ) {
        return Refusal::InterpreterArgumentPlaceholder;
    }
    return Refusal::None;
}

} // namespace cilogg::plugins::processstep
