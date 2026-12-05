#include "processstepsafety.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStringView>

#include <algorithm>
#include <string>

#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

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

// Whether `path` starts with a "\\?\" or "\\.\" prefix (either separator).
bool hasDevicePrefix( const QString& path )
{
    return path.size() >= 4 && isSeparator( path.at( 0 ) ) && isSeparator( path.at( 1 ) )
           && ( path.at( 2 ) == QLatin1Char( '?' ) || path.at( 2 ) == QLatin1Char( '.' ) )
           && isSeparator( path.at( 3 ) );
}

// Whether `path` starts with a drive: a letter and a colon.
bool startsWithDrive( QStringView path )
{
    return path.size() >= 2 && isDriveLetter( path.at( 0 ) ) && path.at( 1 ) == QLatin1Char( ':' );
}

// How long the root of the trimmed `path` is, before its first component: a "\\?\" or "\\.\"
// prefix with an optional drive and separator after it, a UNC "\\", a drive with an optional
// separator ("C:\", "C:"), a leading separator, or nothing.
qsizetype rootLength( const QString& path )
{
    const auto separatorAt = [ &path ]( qsizetype index ) {
        return index < path.size() && isSeparator( path.at( index ) );
    };
    if ( hasDevicePrefix( path ) ) {
        qsizetype length = 4;
        if ( startsWithDrive( QStringView( path ).mid( length ) ) ) {
            length += 2;
            if ( separatorAt( length ) ) {
                ++length;
            }
        }
        return length;
    }
    if ( separatorAt( 0 ) && separatorAt( 1 ) ) {
        return 2;
    }
    if ( startsWithDrive( path ) ) {
        return separatorAt( 2 ) ? 3 : 2;
    }
    return separatorAt( 0 ) ? 1 : 0;
}

// Whether a path component is one Windows rewrites: empty, ".", "..", or ending in a dot or a
// space (those Windows drops).
bool isAmbiguousComponent( QStringView component )
{
    return component.isEmpty() || component.back() == QLatin1Char( '.' )
           || component.back() == QLatin1Char( ' ' );
}

// The absolute path of `path` when it names a file (not a folder), else an empty string.
QString existingFile( const QString& path )
{
    const QFileInfo info( path );
    return info.isFile() ? info.absoluteFilePath() : QString{};
}

#ifdef Q_OS_WIN
bool hasExtension( const QString& path )
{
    return path.mid( fileNameStart( path ) ).contains( QLatin1Char( '.' ) );
}

QString fromWindowsCall( UINT( WINAPI* call )( LPWSTR, UINT ) )
{
    constexpr UINT Capacity = MAX_PATH + 1;
    wchar_t buffer[ Capacity ] = {};
    const auto length = call( buffer, Capacity );
    return length == 0 || length >= Capacity
               ? QString{}
               : QString::fromWCharArray( buffer, static_cast<qsizetype>( length ) );
}

// The folders CreateProcess looks in for a relative program, in its order (its documentation of
// lpCommandLine): the application's folder, the current folder, the system folder, the 16-bit
// system folder, the Windows folder and the PATH folders.
QStringList windowsSearchFolders( const QString& program )
{
    QStringList folders;
    if ( QCoreApplication::instance() != nullptr ) {
        folders.append( QCoreApplication::applicationDirPath() );
    }
    if ( NeedCurrentDirectoryForExePathW( reinterpret_cast<LPCWSTR>( program.utf16() ) ) ) {
        folders.append( QDir::currentPath() );
    }
    const auto system = fromWindowsCall( &GetSystemDirectoryW );
    const auto windows = fromWindowsCall( &GetWindowsDirectoryW );
    if ( !system.isEmpty() ) {
        folders.append( system );
    }
    if ( !windows.isEmpty() ) {
        folders.append( windows + QStringLiteral( "\\System" ) );
        folders.append( windows );
    }
    for ( auto folder : qEnvironmentVariable( "PATH" ).split( QLatin1Char( ';' ), Qt::SkipEmptyParts ) ) {
        folder.remove( QLatin1Char( '"' ) );
        if ( !folder.trimmed().isEmpty() ) {
            folders.append( folder );
        }
    }
    return folders;
}

QString fullWindowsPath( const QString& path )
{
    const auto native = QDir::toNativeSeparators( path );
    const auto* name = reinterpret_cast<LPCWSTR>( native.utf16() );
    const auto needed = GetFullPathNameW( name, 0, nullptr, nullptr );
    if ( needed == 0 ) {
        return {};
    }
    std::wstring buffer( needed, L'\0' );
    const auto length = GetFullPathNameW( name, needed, buffer.data(), nullptr );
    return length == 0 || length >= needed
               ? QString{}
               : QString::fromWCharArray( buffer.data(), static_cast<qsizetype>( length ) );
}

QString resolvedWindowsProgram( QString path )
{
    // A "\\?\" or "\\.\" prefix: the same file without it, as the shape rule leaves nothing for
    // Win32 to rewrite; any other device path is not a program file.
    if ( hasDevicePrefix( path ) ) {
        const auto rest = path.mid( 4 );
        if ( startsWithDrive( rest ) ) {
            path = rest;
        }
        else if ( rest.startsWith( QLatin1String( "UNC" ), Qt::CaseInsensitive ) && rest.size() > 3
                  && isSeparator( rest.at( 3 ) ) ) {
            path = QStringLiteral( "\\\\" ) + rest.mid( 4 );
        }
        else {
            return {};
        }
    }
    if ( !hasExtension( path ) ) {
        path += QStringLiteral( ".exe" );
    }
    // UNC, drive-absolute, drive-relative ("C:x") or rooted ("\x"): that one file only.
    if ( startsWithDrive( path ) || ( !path.isEmpty() && isSeparator( path.at( 0 ) ) ) ) {
        const auto full = fullWindowsPath( path );
        return full.isEmpty() ? QString{} : existingFile( full );
    }
    // Relative, with or without folders ("tool.exe", "sub\tool.exe"): searched.
    for ( const auto& folder : windowsSearchFolders( path ) ) {
        const auto found = existingFile( QDir( folder ).filePath( path ) );
        if ( !found.isEmpty() ) {
            return found;
        }
    }
    return {};
}
#endif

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

bool holdsAmbiguousShape( const QString& program )
{
    const auto path = program.trimmed();
    const auto rest = QStringView( path ).mid( rootLength( path ) );
    // Nothing after the root ("C:", "C:\", "\\server\" has a component, "\\" has none): no file.
    if ( rest.isEmpty() ) {
        return true;
    }
    qsizetype start = 0;
    for ( qsizetype index = 0; index <= rest.size(); ++index ) {
        if ( index == rest.size() || isSeparator( rest.at( index ) ) ) {
            // A trailing separator leaves an empty last component.
            if ( isAmbiguousComponent( rest.mid( start, index - start ) ) ) {
                return true;
            }
            start = index + 1;
        }
    }
    return false;
}

QString normalisedProgram( const QString& program )
{
    auto path = program.trimmed();
    // Windows drops a path's trailing dots and spaces ("x.bat." is x.bat), and with them a
    // trailing "\." ("x.bat\." is x.bat too).
    auto end = path.size();
    while ( end > 0
            && ( isTrailingDotOrSpace( path.at( end - 1 ) ) || isSeparator( path.at( end - 1 ) ) ) ) {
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
    if ( holdsAmbiguousShape( program ) ) {
        return Refusal::ProgramShape;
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

QString resolvedProgram( const QString& program, const QString& workingDirectory )
{
    const auto path = program.trimmed();
    if ( path.isEmpty() ) {
        return {};
    }
#ifdef Q_OS_WIN
    Q_UNUSED( workingDirectory );
    return resolvedWindowsProgram( path );
#else
    if ( !path.contains( QLatin1Char( '/' ) ) ) {
        const auto found = QStandardPaths::findExecutable( path );
        return found.isEmpty() ? QString{} : existingFile( found );
    }
    const QDir base( workingDirectory.isEmpty() ? QDir::currentPath()
                                                : QDir( workingDirectory ).absolutePath() );
    return existingFile( base.absoluteFilePath( path ) );
#endif
}

bool resolvedParsesOwnArguments( const QString& resolvedPath )
{
#ifdef Q_OS_WIN
    if ( parsesOwnArguments( resolvedPath ) ) {
        return true;
    }
    // A link named tool.exe to cmd.exe (or to a batch file) is checked as what it opens.
    const auto canonical = QFileInfo( resolvedPath ).canonicalFilePath();
    return !canonical.isEmpty() && parsesOwnArguments( canonical );
#else
    Q_UNUSED( resolvedPath );
    return false;
#endif
}

} // namespace cilogg::plugins::processstep
