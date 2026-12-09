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

#ifdef Q_OS_DARWIN
#include <CoreFoundation/CoreFoundation.h>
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

// Whether a component is "." or ".." (review round 6: allowed before the last component).
bool isDotComponent( QStringView component )
{
    return component == QLatin1String( "." ) || component == QLatin1String( ".." );
}

#ifdef Q_OS_DARWIN
// The executable of the application bundle `bundlePath` (an absolute "<name>.app" folder), as
// QProcess resolves one (qprocess_unix.cpp, resolveExecutable: CFBundleCopyExecutableURL made
// absolute), or an empty string.
QString bundleExecutable( const QString& bundlePath )
{
    const CFStringRef pathText = bundlePath.toCFString();
    if ( pathText == nullptr ) {
        return {};
    }
    const CFURLRef bundleUrl
        = CFURLCreateWithFileSystemPath( kCFAllocatorDefault, pathText, kCFURLPOSIXPathStyle, true );
    CFRelease( pathText );
    if ( bundleUrl == nullptr ) {
        return {};
    }
    const CFBundleRef bundle = CFBundleCreate( kCFAllocatorDefault, bundleUrl );
    CFRelease( bundleUrl );
    if ( bundle == nullptr ) {
        return {};
    }
    const CFURLRef executableUrl = CFBundleCopyExecutableURL( bundle );
    CFRelease( bundle );
    if ( executableUrl == nullptr ) {
        return {};
    }
    const CFURLRef absoluteUrl = CFURLCopyAbsoluteURL( executableUrl );
    CFRelease( executableUrl );
    if ( absoluteUrl == nullptr ) {
        return {};
    }
    const CFStringRef executablePath = CFURLCopyFileSystemPath( absoluteUrl, kCFURLPOSIXPathStyle );
    CFRelease( absoluteUrl );
    if ( executablePath == nullptr ) {
        return {};
    }
    const auto executable = QString::fromCFString( executablePath );
    CFRelease( executablePath );
    return executable;
}
#endif

// The absolute path of `path` when it names a file (not a folder), else an empty string. On macOS
// an application bundle folder ("<name>.app") names its executable, as QProcess runs it (review
// round 6).
QString existingFile( const QString& path )
{
    const QFileInfo info( path );
#ifdef Q_OS_DARWIN
    if ( info.isDir() && path.endsWith( QLatin1String( ".app" ) ) ) {
        const QFileInfo executable( bundleExecutable( info.absoluteFilePath() ) );
        return executable.isFile() ? executable.absoluteFilePath() : QString{};
    }
#endif
    return info.isFile() ? info.absoluteFilePath() : QString{};
}

#ifdef Q_OS_WIN
bool hasExtension( const QString& path )
{
    return path.mid( fileNameStart( path ) ).contains( QLatin1Char( '.' ) );
}

// Whether the trimmed `path` starts, after no root, with a "." or ".." component (".\x.exe",
// "../bin/tool"): CreateProcess takes such a program against the current folder only (review
// round 6, probed).
bool isDotRelative( const QString& path )
{
    if ( rootLength( path ) != 0 ) {
        return false;
    }
    qsizetype end = 0;
    while ( end < path.size() && !isSeparator( path.at( end ) ) ) {
        ++end;
    }
    return end < path.size() && isDotComponent( QStringView( path ).left( end ) );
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
    // QProcess turns every '/' of the program into '\' before CreateProcess sees it, and the
    // function looks for a '\' only (review round 6).
    const auto native = QDir::toNativeSeparators( program );
    if ( NeedCurrentDirectoryForExePathW( reinterpret_cast<LPCWSTR>( native.utf16() ) ) ) {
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
    // UNC, drive-absolute, drive-relative ("C:x"), rooted ("\x") or dot-relative (".\x", "..\x",
    // against the current folder): that one file only. Without an extension, the file as written
    // first, then with ".exe" (review round 6, probed: CreateProcess does so for a program with a
    // folder that it does not search).
    if ( startsWithDrive( path ) || ( !path.isEmpty() && isSeparator( path.at( 0 ) ) )
         || isDotRelative( path ) ) {
        const auto full = fullWindowsPath( path );
        if ( full.isEmpty() ) {
            return {};
        }
        const auto exact = existingFile( full );
        if ( !exact.isEmpty() || hasExtension( path ) ) {
            return exact;
        }
        return existingFile( full + QStringLiteral( ".exe" ) );
    }
    // Relative, with or without folders ("tool.exe", "sub\tool.exe"): searched, and without an
    // extension only with ".exe" appended (probed: "sub\tool" never runs a file named "tool").
    if ( !hasExtension( path ) ) {
        path += QStringLiteral( ".exe" );
    }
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
    // Review round 6: a "." or ".." folder before the last component only moves the folder
    // ("./run.sh", "../bin/tool", "a/../b/tool.exe"); the file name stays the last component. Not
    // after a "\\?\" or "\\.\" prefix, where Windows may take them literally.
    const bool dotFoldersAllowed = !hasDevicePrefix( path );
    qsizetype start = 0;
    for ( qsizetype index = 0; index <= rest.size(); ++index ) {
        if ( index == rest.size() || isSeparator( rest.at( index ) ) ) {
            const auto component = rest.mid( start, index - start );
            const bool last = index == rest.size();
            // A trailing separator leaves an empty last component.
            if ( isAmbiguousComponent( component )
                 && !( dotFoldersAllowed && !last && isDotComponent( component ) ) ) {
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

qsizetype codePointCount( const QString& text )
{
    // A surrogate pair is one code point, as the schema's maxLength counts; a lone surrogate is
    // one too.
    qsizetype count = 0;
    for ( qsizetype index = 0; index < text.size(); ++index ) {
        if ( text.at( index ).isHighSurrogate() && index + 1 < text.size()
             && text.at( index + 1 ).isLowSurrogate() ) {
            ++index;
        }
        ++count;
    }
    return count;
}

bool validOutputTabName( const QString& name )
{
    if ( name.isEmpty() ) {
        return true;
    }
    return !name.trimmed().isEmpty() && codePointCount( name ) <= MaxOutputTabNameChars
           && !holdsControlCharacter( name );
}

} // namespace cilogg::plugins::processstep
