// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Task R06, slice R06b: crash records and minidumps, throw-site stacks, crash reports at the next
// start, and dumps kept out of every report zip (decision D16).

#include <catch2/catch.hpp>

#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QProcess>
#include <QTemporaryDir>

#include <algorithm>
#include <stdexcept>
#include <thread>
#include <utility>

#include <karchive.h>
#include <kzip.h>

#include "crashdumps.h"
#include "diagnostics.h"
#include "issuereporter.h"

using namespace cilogg::diagnostics;

namespace {
// #328: sanitizer builds start threads through the sanitizer's own pthread_create, so on Linux
// worker threads get no alternate stack there (crashdumps_posix.cpp).
#if defined( __has_feature )
#if __has_feature( address_sanitizer ) || __has_feature( thread_sanitizer )                       \
    || __has_feature( memory_sanitizer )
#define R06B_SANITIZED_THREADS 1
#endif
#endif
#if defined( __SANITIZE_ADDRESS__ ) || defined( __SANITIZE_THREAD__ )
#define R06B_SANITIZED_THREADS 1
#endif
#if defined( __linux__ ) && defined( R06B_SANITIZED_THREADS )
constexpr bool WorkerAlternateStacks = false;
#else
constexpr bool WorkerAlternateStacks = true;
#endif

#if defined( _MSC_VER )
#define R06B_NOINLINE __declspec( noinline )
#else
#define R06B_NOINLINE __attribute__( ( noinline ) )
#endif

R06B_NOINLINE void throwForThrowSiteTest()
{
    throw std::runtime_error( "throw-site test" );
}

QString readText( const QString& path )
{
    QFile file( path );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    return QString::fromUtf8( file.readAll() );
}

bool isMinidump( const QString& path )
{
    QFile file( path );
    return file.open( QIODevice::ReadOnly ) && file.read( 4 ) == "MDMP";
}

// The file names in a report zip (they sit in one folder named after the report id).
QStringList zipEntries( const QString& archive, const QString& id )
{
    KZip zip( archive );
    REQUIRE( zip.open( QIODevice::ReadOnly ) );
    const auto* folder = dynamic_cast<const KArchiveDirectory*>( zip.directory()->entry( id ) );
    REQUIRE( folder != nullptr );
    return folder->entries();
}

bool anyDump( const QStringList& names )
{
    return std::any_of( names.begin(), names.end(), []( const QString& name ) {
        return name.endsWith( QLatin1String( ".dmp" ), Qt::CaseInsensitive );
    } );
}

struct ReportRootGuard {
    ~ReportRootGuard()
    {
        DiagnosticReports::setRoot( {} );
        DiagnosticReports::setContextProvider( {} );
        CrashDumps::setFolder( {} ); // never left pointing at a deleted folder
    }
};

// A record younger than 10 s may still be being written: make it older.
void age( const QString& path )
{
    QFile file( path );
    REQUIRE( file.open( QIODevice::ReadWrite ) );
    REQUIRE( file.setFileTime( QDateTime::currentDateTime().addSecs( -60 ),
                               QFileDevice::FileModificationTime ) );
}

void writeFile( const QString& path, const QByteArray& content )
{
    QFile file( path );
    REQUIRE( file.open( QIODevice::WriteOnly ) );
    file.write( content );
}

// The process minidump helper of these tests: crash_fixture also answers runDumpHelper (in the
// app, CILogg itself does). Reset afterwards, so no other test starts a helper.
struct DumpHelperGuard {
    DumpHelperGuard()
    {
        CrashDumps::setDumpHelper( QString::fromUtf8( CRASH_FIXTURE_PATH ) );
    }
    ~DumpHelperGuard()
    {
        CrashDumps::setDumpHelper( {} );
        CrashDumps::setProcessDumpTimeoutForTest( -1 );
    }
};
} // namespace

TEST_CASE( "The stack where an exception was thrown is kept for the thread that catches it",
           "[diagnostics]" )
{
    installThrowSiteCapture();
    QStringList stack;
    try {
        throwForThrowSiteTest();
    } catch ( const std::exception& ) {
        stack = currentThrowStack();
    }
    INFO( stack.join( QLatin1Char( '\n' ) ).toStdString() );
    REQUIRE_FALSE( stack.isEmpty() );
    // The frames name the binary the throw came from (as module+offset, or its path).
    CHECK( std::any_of( stack.begin(), stack.end(), []( const QString& frame ) {
        return frame.contains( QLatin1String( "cilogg_tests" ), Qt::CaseInsensitive );
    } ) );

    // Another thread has its own record: it threw nothing.
    QStringList other{ QStringLiteral( "not read" ) };
    std::thread( [ &other ] { other = currentThrowStack(); } ).join();
    CHECK( other.isEmpty() );
}

TEST_CASE( "A minidump of the running process is written by the helper process", "[diagnostics]" )
{
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    const auto path = dir.filePath( "process.dmp" );
    QString error;
    // Without a helper there is no process dump (and no program starts itself).
    REQUIRE( CrashDumps::dumpHelper().isEmpty() );
    CHECK_FALSE( CrashDumps::writeProcessDump( path, false, &error ) );
    CHECK_FALSE( error.isEmpty() );
    CHECK_FALSE( QFileInfo::exists( path ) );

    DumpHelperGuard helper;
    error.clear();
    const auto written = CrashDumps::writeProcessDump( path, false, &error );
    if ( CrashDumps::minidumpsSupported() ) {
        INFO( error.toStdString() );
        REQUIRE( written );
        CHECK( isMinidump( path ) );
    }
    else {
        CHECK_FALSE( written );
        CHECK_FALSE( error.isEmpty() );
    }
}

TEST_CASE( "A crash of an earlier run becomes a report; its dump stays out of the zip",
           "[diagnostics]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    DiagnosticReports::setRoot( root.filePath( "reports" ) );
    REQUIRE( CrashDumps::setFolder( root.filePath( "crashes" ) ) );

    // A reason can carry a path (an exception's text): the public issue must not show it.
    const auto record = CrashDumps::writeCrashForTest(
        QStringLiteral( "test crash (R06b) reading C:\\Users\\someone\\secret\\x.log" ) );
    REQUIRE( QFileInfo::exists( record ) );
    const auto text = readText( record );
    CHECK( text.contains( "CILogg crash" ) );
    CHECK( text.contains( "reason: test crash (R06b)" ) );
    CHECK( text.contains( "version: " ) );
    CHECK( text.contains( "stack:" ) );
    const auto dump = QFileInfo( record ).absolutePath() + QLatin1Char( '/' )
                      + QFileInfo( record ).completeBaseName() + QStringLiteral( ".dmp" );
    if ( CrashDumps::minidumpsSupported() ) {
        REQUIRE( QFileInfo::exists( dump ) );
        CHECK( isMinidump( dump ) );
        CHECK( text.contains( "dump: small" ) );
        CHECK( text.contains( "dump result: written" ) );
    }

    // A record younger than 10 s may still be being written, so it waits for a later start.
    CHECK( CrashDumps::pendingCrashes().isEmpty() );
    age( record );
    const auto pending = CrashDumps::pendingCrashes();
    REQUIRE( pending.size() == 1 );
    CHECK(
        pending.front().toMap().value( "summary" ).toString().startsWith( "test crash (R06b)" ) );

    const auto reports = DiagnosticReports::reportPendingCrashes();
    REQUIRE( reports.size() == 1 );
    const auto& crash = reports.front();
    REQUIRE( crash.result.ok );
    CHECK( crash.request.kind == "crash" );
    CHECK( crash.result.title.startsWith( "Crash report" ) );
    CHECK( crash.result.summary.contains( "test crash (R06b)" ) );

    // The record is in the report and in its zip; a dump is only named, never copied or zipped.
    const auto recordName = QFileInfo( record ).fileName();
    CHECK( QFileInfo::exists( QDir( crash.result.directory ).filePath( recordName ) ) );
    const auto entries = zipEntries( crash.result.archive, crash.result.id );
    CHECK( entries.contains( recordName ) );
    CHECK_FALSE( anyDump( entries ) );
    CHECK_FALSE( anyDump( QDir( crash.result.directory ).entryList( QDir::Files ) ) );
    const auto markdown = readText( QDir( crash.result.directory ).filePath( "report.md" ) );
    if ( CrashDumps::minidumpsSupported() ) {
        CHECK( crash.dump == dump );
        // The zipped report names the dump file, never its folder (the user name).
        CHECK( markdown.contains( QFileInfo( dump ).fileName() ) );
        CHECK( markdown.contains( "only privately" ) );
        const auto report
            = QJsonDocument::fromJson(
                  readText( QDir( crash.result.directory ).filePath( "report.json" ) ).toUtf8() )
                  .object();
        CHECK( report.value( "privateFiles" ).toArray()
               == QJsonArray{ QFileInfo( dump ).fileName() } );
    }
    CHECK_FALSE( markdown.contains( QDir::toNativeSeparators( root.path() ) ) );

    // One report per crash: the record is marked.
    CHECK( CrashDumps::pendingCrashes().isEmpty() );
    CHECK( DiagnosticReports::reportPendingCrashes().isEmpty() );

    // The public issue names the crash, never a folder.
    const auto body = DiagnosticReports::issueBody( crash.result, crash.request );
    CHECK( body.contains( "test crash (R06b)" ) );
    CHECK( body.contains( "x.log" ) );
    CHECK_FALSE( body.contains( "someone" ) );
    CHECK_FALSE( body.contains( root.path() ) );
    CHECK_FALSE( body.contains( QDir::toNativeSeparators( root.path() ) ) );
    CHECK_FALSE( body.contains( ".dmp" ) );
}

TEST_CASE( "An exception report keeps its throw site, and its minidump stays out of the zip",
           "[diagnostics]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    DiagnosticReports::setRoot( root.path() );

    DumpHelperGuard helper;
    ReportRequest request( "exception", "Searching a file", "boom", {} );
    request.throwStack = QStringList{ "cilogg.exe+0x10 frameA", "cilogg.exe+0x20 frameB" };
    request.processDump = true;
    const auto result = DiagnosticReports::create( request );
    REQUIRE( result.ok );

    const auto markdown = readText( QDir( result.directory ).filePath( "report.md" ) );
    CHECK( markdown.contains( "Where the error was thrown" ) );
    CHECK( markdown.contains( "cilogg.exe+0x10 frameA" ) );
    const auto report
        = QJsonDocument::fromJson(
              readText( QDir( result.directory ).filePath( "report.json" ) ).toUtf8() )
              .object();
    CHECK( report.value( "throwStack" ).toArray().size() == 2 );

    const auto entries = zipEntries( result.archive, result.id );
    CHECK( entries.contains( "report.md" ) );
    CHECK_FALSE( anyDump( entries ) );
    if ( CrashDumps::minidumpsSupported() ) {
        REQUIRE( QFileInfo::exists( result.processDump ) );
        // In the report's private/ subfolder, which the zip never takes.
        CHECK( QFileInfo( result.processDump ).absolutePath()
               == QFileInfo( QDir( result.directory ).filePath( "private" ) ).absoluteFilePath() );
        CHECK( isMinidump( result.processDump ) );
        CHECK( report.value( "processDump" ).toString() == "private/process.dmp" );
        CHECK( markdown.contains( "only privately" ) );
    }
    else {
        CHECK( result.processDump.isEmpty() );
    }
}

TEST_CASE( "At most three crashes are reported at a start, and a dump cut short is removed",
           "[diagnostics]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    DiagnosticReports::setRoot( root.filePath( "reports" ) );
    REQUIRE( CrashDumps::setFolder( root.filePath( "crashes" ) ) );
    const QDir crashes( root.filePath( "crashes" ) );
    for ( int index = 1; index <= 5; ++index ) {
        const auto base
            = crashes.filePath( QStringLiteral( "crash-2026010%1-000000-%1" ).arg( index ) );
        // Crash 5's dump was cut short: its record never says it was written.
        writeFile( base + ".txt", index == 5
                                      ? QByteArray( "reason: cut\ndump: small\n" )
                                      : QByteArray( "reason: old\ndump result: written\n" ) );
        writeFile( base + ".dmp", "MDMP" );
        age( base + ".txt" );
    }
    const auto pending = CrashDumps::pendingCrashes();
    REQUIRE( pending.size() == 5 );
    CHECK( pending.back().toMap().value( "dump" ).toString().isEmpty() );
    CHECK_FALSE( crashes.exists( "crash-20260105-000000-5.dmp" ) );
    CHECK( pending.front().toMap().value( "dump" ).toString().endsWith(
        "crash-20260101-000000-1.dmp" ) );

    const auto reports = DiagnosticReports::reportPendingCrashes();
    REQUIRE( reports.size() == 3 );
    CHECK( reports.back().request.error == "cut" );
    CHECK( CrashDumps::pendingCrashes().isEmpty() ); // the two oldest are marked, not reported
    CHECK( DiagnosticReports::list().size() == 3 );
}

TEST_CASE( "Without a crash folder nothing in the working directory is read or deleted",
           "[diagnostics]" )
{
    // QDir( "" ) is the working directory: an unset folder must not mean "here".
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    const auto previous = QDir::currentPath();
    REQUIRE( QDir::setCurrent( root.path() ) );
    struct Restore {
        QString path;
        ~Restore()
        {
            QDir::setCurrent( path );
        }
    } restore{ previous };
    for ( const auto* name : { "crash-20260101-000000-1.txt", "crash-20260102-000000-2.txt" } ) {
        writeFile( root.filePath( name ), "reason: not CILogg's\ndump result: written\n" );
        age( root.filePath( name ) );
    }
    REQUIRE( CrashDumps::setFolder( {} ) );
    CHECK( CrashDumps::folder().isEmpty() );
    CHECK( CrashDumps::pendingCrashes().isEmpty() );
    CrashDumps::prune( 1 );
    CHECK( QDir( root.path() ).entryList( { "crash-*.txt" }, QDir::Files ).size() == 2 );
}

TEST_CASE( "Only the newest crash records are kept", "[diagnostics]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    REQUIRE( CrashDumps::setFolder( root.path() ) );
    for ( const auto* stamp : { "20260101-000000-1", "20260102-000000-2", "20260103-000000-3" } ) {
        for ( const auto* suffix : { ".txt", ".dmp" } ) {
            QFile file( root.filePath( QStringLiteral( "crash-%1%2" ).arg( stamp, suffix ) ) );
            REQUIRE( file.open( QIODevice::WriteOnly ) );
            file.write( "reason: old\n" );
        }
    }
    QFile other( root.filePath( "notes.txt" ) );
    REQUIRE( other.open( QIODevice::WriteOnly ) );
    other.close();

    CrashDumps::prune( 2 );
    const auto left = QDir( root.path() ).entryList( QDir::Files, QDir::Name );
    CHECK( left
           == QStringList{ "crash-20260102-000000-2.dmp", "crash-20260102-000000-2.txt",
                           "crash-20260103-000000-3.dmp", "crash-20260103-000000-3.txt",
                           "notes.txt" } );
}

// [crashdumps]: each case crashes the fixture and waits on its real dump (#307); with the #317
// worker-thread overflow case the rest of the suite reached ctest's 180 s on Windows x64.
TEST_CASE( "A real crash leaves a crash record (and on Windows a minidump)",
           "[diagnostics][crashdumps]" )
{
    struct Case {
        const char* mode;
        const char* reason; // part of the record's reason line
    };
#ifdef Q_OS_WIN
    const Case cases[] = { { "segv", "access violation" },
                           { "thread", "access violation" },
                           { "throw", "uncaught exception: fixture boom" },
                           { "thread-throw", "uncaught exception: fixture boom" },
                           { "noexcept", "std::terminate: uncaught exception: fixture boom" },
                           { "thread-noexcept", "uncaught exception: fixture boom" },
                           { "overflow", "stack overflow" },
                           // #317: a worker thread's overflow keeps its record too.
                           { "thread-overflow", "stack overflow" },
                           { "abort", "reason: abort" } };
#else
    const Case cases[] = { { "segv", "SIGSEGV" },
                           { "thread", "SIGSEGV" },
                           { "throw", "uncaught exception: fixture boom" },
                           { "thread-throw", "uncaught exception: fixture boom" },
                           { "noexcept", "std::terminate: uncaught exception: fixture boom" },
                           { "thread-noexcept", "uncaught exception: fixture boom" },
                           { "overflow", "SIGSEGV" }, // the main thread has an alternate stack
                           // #328: and so does a thread started after the handlers are installed.
                           // macOS reports a fault on a secondary thread's stack guard page as
                           // SIGBUS (the main thread's as SIGSEGV).
#ifdef Q_OS_MACOS
                           { "thread-overflow", "SIGBUS" },
#else
                           { "thread-overflow", "SIGSEGV" },
#endif
                           { "abort", "SIGABRT" } };
#endif
    for ( const auto& crashCase : cases ) {
        INFO( crashCase.mode );
        if ( QLatin1String( crashCase.mode ) == QLatin1String( "thread-overflow" )
             && !WorkerAlternateStacks ) {
            continue; // a sanitizer build (#328)
        }
        QTemporaryDir dir;
        REQUIRE( dir.isValid() );
        const auto folder = dir.filePath( "crashes" );
        QProcess process;
        process.setWorkingDirectory(
            dir.path() ); // a core dump, if the system writes one, lands here
        process.start( QString::fromUtf8( CRASH_FIXTURE_PATH ),
                       { folder, QString::fromLatin1( crashCase.mode ) } );
        REQUIRE( process.waitForFinished( 120000 ) );
        CHECK( ( process.exitStatus() == QProcess::CrashExit || process.exitCode() != 0 ) );
        // #315: how the process ended, in case it left no record (0xC00000FD: a second overflow).
        INFO( "exit code 0x" << QString::number( static_cast<uint>( process.exitCode() ), 16 )
                                    .toStdString() );

        const auto records
            = QDir( folder ).entryList( { QStringLiteral( "crash-*.txt" ) }, QDir::Files );
        REQUIRE( records.size() == 1 ); // one record per crash, also when abort() follows
        const auto text = readText( QDir( folder ).filePath( records.front() ) );
        INFO( text.toStdString() );
        CHECK( text.contains( QString::fromLatin1( crashCase.reason ) ) );
        CHECK( text.contains( "stack:" ) );
        const auto mode = QLatin1String( crashCase.mode );
        if ( mode.contains( QLatin1String( "throw" ) )
             || mode.contains( QLatin1String( "noexcept" ) ) ) {
            // The site of the fixture's throw (not of a rethrow made to name the exception).
            const auto site = text.indexOf( "last C++ throw on this thread:" );
            REQUIRE( site >= 0 );
            CHECK( text.mid( site ).contains( "crash_fixture", Qt::CaseInsensitive ) );
        }
        const auto dumps
            = QDir( folder ).entryList( { QStringLiteral( "crash-*.dmp" ) }, QDir::Files );
        // #232: a dump written on a later attempt keeps the earlier attempts' errors; the log shows
        // them, so the runner's cause is seen even when the retry or the snapshot succeeds.
        if ( text.contains( "dump result: written (attempt" ) ) {
            const auto from = text.indexOf( "dump result:" );
            WARN( crashCase.mode << ": " << text.mid( from, text.indexOf( '\n', from ) - from ).toStdString() );
        }
        if ( CrashDumps::minidumpsSupported() ) {
            REQUIRE( dumps.size() == 1 );
            CHECK( isMinidump( QDir( folder ).filePath( dumps.front() ) ) );
        }
        else {
            CHECK( dumps.isEmpty() );
        }
    }
}

TEST_CASE( "The crash handlers keep stack for a stack overflow's record", "[diagnostics]" )
{
    // #315: on a Windows CI runner a stack overflow left no record: the handler ran out of the
    // little stack the overflow leaves (less on AVX-512 machines) and the process ended at once.
    // Installing the handlers keeps 64 KB for it on the installing thread and, #317, on every thread
    // started after that (a worker thread's overflow is the likelier one). #328: on Linux and macOS
    // that is the thread's alternate signal stack, which the handlers run on.
    for ( const auto* mode : { "guarantee", "thread-guarantee" } ) {
        INFO( mode );
        if ( QLatin1String( mode ) == QLatin1String( "thread-guarantee" )
             && !WorkerAlternateStacks ) {
            continue; // a sanitizer build (#328)
        }
        QTemporaryDir dir;
        REQUIRE( dir.isValid() );
        QProcess process;
        process.start( QString::fromUtf8( CRASH_FIXTURE_PATH ),
                       { dir.filePath( "crashes" ), QString::fromLatin1( mode ) } );
        REQUIRE( process.waitForFinished( 60000 ) );
        REQUIRE( process.exitCode() == 0 );
        const auto output = QString::fromLatin1( process.readAllStandardOutput() ).trimmed();
        INFO( output.toStdString() );
        REQUIRE( output.startsWith( QLatin1String( "guarantee=" ) ) );
        CHECK( output.mid( 10 ).toULong() >= 64 * 1024 );
    }
}

#ifndef Q_OS_WIN
TEST_CASE( "CILOGG_NO_THREAD_ALTSTACK gives worker threads no alternate stack", "[diagnostics]" )
{
    // #328: the kill switch. With it set, the pthread_create hook (Linux) and the thread hook
    // (macOS) give a new thread nothing, and its signal handlers run on its own stack; the
    // installing thread keeps its alternate stack.
    if constexpr ( !WorkerAlternateStacks ) {
        // ASan gives worker threads an alternate stack of its own, switch or not.
        WARN( "skipped: a sanitizer build manages worker threads' alternate stacks itself" );
        return;
    }
    for ( const auto& [ value, switchedOff ] :
          { std::pair{ "1", true }, std::pair{ "0", false }, std::pair{ "", false } } ) {
        INFO( "CILOGG_NO_THREAD_ALTSTACK=" << value );
        for ( const auto* mode : { "guarantee", "thread-guarantee" } ) {
            INFO( mode );
            QTemporaryDir dir;
            REQUIRE( dir.isValid() );
            auto environment = QProcessEnvironment::systemEnvironment();
            environment.insert( QStringLiteral( "CILOGG_NO_THREAD_ALTSTACK" ),
                                QString::fromLatin1( value ) );
            QProcess process;
            process.setProcessEnvironment( environment );
            process.start( QString::fromUtf8( CRASH_FIXTURE_PATH ),
                           { dir.filePath( "crashes" ), QString::fromLatin1( mode ) } );
            REQUIRE( process.waitForFinished( 60000 ) );
            REQUIRE( process.exitCode() == 0 );
            const auto output = QString::fromLatin1( process.readAllStandardOutput() ).trimmed();
            INFO( output.toStdString() );
            REQUIRE( output.startsWith( QLatin1String( "guarantee=" ) ) );
            const auto guarantee = output.mid( 10 ).toULong();
            if ( switchedOff && QLatin1String( mode ) == QLatin1String( "thread-guarantee" ) ) {
                CHECK( guarantee == 0 );
            }
            else {
                CHECK( guarantee >= 64 * 1024 );
            }
        }
    }
}
#endif

#ifdef Q_OS_LINUX
TEST_CASE( "A thread that ends gives its alternate signal stack back", "[diagnostics]" )
{
    // #328: each thread started after install() maps an alternate stack (64 KB and a guard page);
    // its end unmaps it. 500 threads, one after another, would hold 34 MB if they did not.
    if constexpr ( !WorkerAlternateStacks ) {
        WARN( "skipped: a sanitizer build gives worker threads no alternate stack" );
        return;
    }
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    QProcess process;
    process.start( QString::fromUtf8( CRASH_FIXTURE_PATH ),
                   { dir.filePath( "crashes" ), QStringLiteral( "thread-release" ) } );
    REQUIRE( process.waitForFinished( 60000 ) );
    REQUIRE( process.exitCode() == 0 );
    const auto output = QString::fromLatin1( process.readAllStandardOutput() ).trimmed();
    INFO( output.toStdString() );
    const auto sizes = QRegularExpression( "^vmsize=(\\d+) (\\d+)$" ).match( output );
    REQUIRE( sizes.hasMatch() );
    const auto before = sizes.captured( 1 ).toULongLong();
    const auto after = sizes.captured( 2 ).toULongLong();
    REQUIRE( before > 0 );
    CHECK( after < before + 8 * 1024 ); // KiB: well under the 34 MB a leak would add
}
#endif

#ifdef Q_OS_WIN
namespace {
quint32 readUInt32( const QByteArray& data, qint64 offset )
{
    if ( offset < 0 || offset + 4 > data.size() ) {
        return 0;
    }
    const auto* bytes = reinterpret_cast<const uchar*>( data.constData() + offset );
    return static_cast<quint32>( bytes[ 0 ] ) | static_cast<quint32>( bytes[ 1 ] ) << 8
           | static_cast<quint32>( bytes[ 2 ] ) << 16 | static_cast<quint32>( bytes[ 3 ] ) << 24;
}

// The exception code of a minidump's exception stream (MINIDUMP_EXCEPTION_STREAM), 0 if it has none.
quint32 dumpExceptionCode( const QString& path )
{
    QFile file( path );
    if ( !file.open( QIODevice::ReadOnly ) ) {
        return 0;
    }
    const auto data = file.readAll();
    // MINIDUMP_HEADER: Signature, Version, NumberOfStreams, StreamDirectoryRva, ...
    const auto streams = readUInt32( data, 8 );
    const auto directory = readUInt32( data, 12 );
    constexpr quint32 ExceptionStream = 6;
    for ( quint32 index = 0; index < streams && index < 1024; ++index ) {
        // MINIDUMP_DIRECTORY: StreamType, DataSize, Rva.
        const auto entry = static_cast<qint64>( directory ) + index * 12;
        if ( readUInt32( data, entry ) == ExceptionStream ) {
            // ThreadId, __alignment, then MINIDUMP_EXCEPTION's ExceptionCode.
            return readUInt32( data, static_cast<qint64>( readUInt32( data, entry + 8 ) ) + 8 );
        }
    }
    return 0;
}
} // namespace

// [crashdumps]: the crash-fixture tests that wait on real or stalled dumps run as a ctest entry of
// their own (cilogg_tests_crashdumps), with their own time budget (#307).
TEST_CASE( "A crash dump that fails is tried again, then on a snapshot, and says why",
           "[diagnostics][crashdumps]" )
{
    // #232: an in-process MiniDumpWriteDump failed on Windows CI for an uncaught exception, and the
    // record said only "failed". The fixture makes the first attempts fail on purpose.
    struct Case {
        const char* failures;
        const char* result; // the record's dump result line
        int dumps;
    };
    const Case cases[] = {
        { "1", "dump result: written (attempt 2 of 3; earlier errors: 0xe0000232)", 1 },
        { "2", "dump result: written (attempt 3 of 3, snapshot; earlier errors: 0xe0000232 0xe0000232)", 1 },
        { "3", "dump result: failed (errors: 0xe0000232 0xe0000232 0xe0000232)", 0 },
    };
    for ( const auto& failureCase : cases ) {
        for ( const auto* mode : { "throw", "segv" } ) {
            INFO( failureCase.failures << " forced failures, " << mode );
            QTemporaryDir dir;
            REQUIRE( dir.isValid() );
            const auto folder = dir.filePath( "crashes" );
            QProcess process;
            process.setWorkingDirectory( dir.path() );
            auto environment = QProcessEnvironment::systemEnvironment();
            environment.insert( "CILOGG_TEST_MINIDUMP_FAILURES", failureCase.failures );
            process.setProcessEnvironment( environment );
            process.start( QString::fromUtf8( CRASH_FIXTURE_PATH ),
                           { folder, QString::fromLatin1( mode ) } );
            REQUIRE( process.waitForFinished( 120000 ) );
            const auto records
                = QDir( folder ).entryList( { QStringLiteral( "crash-*.txt" ) }, QDir::Files );
            REQUIRE( records.size() == 1 );
            const auto text = readText( QDir( folder ).filePath( records.front() ) );
            INFO( text.toStdString() );
            // With 1 forced failure the 2nd attempt is a real in-process dump, the very call that
            // failed on CI: if it fails again the snapshot writes the dump and the record keeps the
            // error, which is shown (case 2 checks the snapshot line exactly).
            const auto retriedOnSnapshot
                = QLatin1String( failureCase.failures ) == QLatin1String( "1" )
                  && text.contains( "dump result: written (attempt 3 of 3, snapshot; earlier errors: "
                                    "0xe0000232 0x" );
            if ( retriedOnSnapshot ) {
                const auto from = text.indexOf( "dump result:" );
                WARN( mode << ": " << text.mid( from, text.indexOf( '\n', from ) - from ).toStdString() );
            }
            CHECK( ( retriedOnSnapshot
                     || text.contains( QString::fromLatin1( failureCase.result ),
                                       Qt::CaseInsensitive ) ) );
            const auto dumps
                = QDir( folder ).entryList( { QStringLiteral( "crash-*.dmp" ) }, QDir::Files );
            REQUIRE( dumps.size() == failureCase.dumps );
            if ( failureCase.dumps == 1 ) {
                const auto dump = QDir( folder ).filePath( dumps.front() );
                CHECK( isMinidump( dump ) );
                // The dump names the exception, also when it was written from the snapshot.
                const quint32 expectedCode
                    = QLatin1String( mode ) == QLatin1String( "throw" ) ? 0xE06D7363u : 0xC0000005u;
                CHECK( dumpExceptionCode( dump ) == expectedCode );
            }
            // #304: how long each attempt took, one time for each attempt made.
            const int attemptsMade = QString::fromLatin1( failureCase.failures ).toInt() + 1;
            CHECK( text.contains( QRegularExpression(
                QStringLiteral( "dump attempt times:( \\d+ ms){%1,3}\\n" )
                    .arg( qMin( attemptsMade, 3 ) ) ) ) );
        }
    }
}

TEST_CASE( "A snapshot dump that does not return in time still leaves the record and ends",
           "[diagnostics][crashdumps]" )
{
    // #321: the snapshot attempt is the minidump helper's, in another process (here crash_fixture
    // itself); the stall hook stalls the helper, and the crashed process's bound ends it.
    // #304: on Windows CI the snapshot attempt once never returned, and the crashed process waited
    // for it for minutes, with no record. The fixture makes it stall in a stage for good; its
    // bound (5 s here, 10 s where a dump is written first) ends the attempt, the record says
    // where it stalled, and the process ends.
    // A stall in freeing the snapshot comes after the dump is complete: that dump is kept.
    for ( const auto* stage : { "capture", "dump", "free" } ) {
        INFO( "stalls in " << stage );
        const bool complete = QLatin1String( stage ) == QLatin1String( "free" );
        QTemporaryDir dir;
        REQUIRE( dir.isValid() );
        const auto folder = dir.filePath( "crashes" );
        QProcess process;
        process.setWorkingDirectory( dir.path() );
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert( "CILOGG_TEST_MINIDUMP_FAILURES", "2" );
        environment.insert( "CILOGG_TEST_MINIDUMP_STALL", stage );
        // The "free" case writes a real snapshot dump first: long enough for one on a busy runner.
        // The others stall before any dump, so a short bound keeps the suite's time down (#307 CI).
        // The helper process starts within the bound too (#321): 5 s, so a slow start still
        // reaches the stage it stalls in.
        const int boundMs = complete ? 10000 : 5000;
        environment.insert( "CILOGG_TEST_MINIDUMP_ATTEMPT_MS", QString::number( boundMs ) );
        process.setProcessEnvironment( environment );
        QElapsedTimer elapsed;
        elapsed.start();
        process.start( QString::fromUtf8( CRASH_FIXTURE_PATH ), { folder, "segv" } );
        REQUIRE( process.waitForFinished( 120000 ) );
        // The bound, not the 5 minutes the crashed thread would wait for the dump.
        CHECK( elapsed.elapsed() < 90000 );
        const auto records
            = QDir( folder ).entryList( { QStringLiteral( "crash-*.txt" ) }, QDir::Files );
        REQUIRE( records.size() == 1 );
        const auto text = readText( QDir( folder ).filePath( records.front() ) );
        INFO( text.toStdString() );
        if ( complete )
            CHECK( text.contains( "dump result: written (attempt 3 of 3, snapshot; earlier errors: "
                                  "0xe0000232 0xe0000232)" ) );
        else
            CHECK( text.contains( QStringLiteral( "dump result: failed (errors: 0xe0000232 "
                                                  "0xe0000232 0x00000102; snapshot timed out in %1)" )
                                      .arg( QLatin1String( stage ) ) ) );
        // Three attempts; the snapshot's took the bound (give or take the scheduler).
        const auto times = QRegularExpression( "dump attempt times: (\\d+) ms (\\d+) ms (\\d+) ms\\n" )
                               .match( text );
        REQUIRE( times.hasMatch() );
        CHECK( times.captured( 3 ).toInt() >= boundMs - 100 );
        // Said before the snapshot, in case the process never gets further.
        CHECK( text.contains( "dump snapshot: started" ) );
        const auto dumpsLeft = [ &folder ] {
            return QDir( folder ).entryList( { QStringLiteral( "crash-*.dmp" ) }, QDir::Files );
        };
        if ( complete ) {
            const auto dumps = dumpsLeft();
            REQUIRE( dumps.size() == 1 );
            CHECK( isMinidump( QDir( folder ).filePath( dumps.front() ) ) );
            CHECK( dumpExceptionCode( QDir( folder ).filePath( dumps.front() ) ) == 0xC0000005u );
            continue;
        }
        // The partial dump of the stalled attempt goes with the process (its last handle closes as
        // the process ends: give the file system a moment).
        QElapsedTimer cleanup;
        cleanup.start();
        while ( !dumpsLeft().isEmpty() && cleanup.elapsed() < 5000 )
            std::this_thread::sleep_for( std::chrono::milliseconds( 50 ) );
        CHECK( dumpsLeft().isEmpty() );
    }
}

TEST_CASE( "An in-process dump attempt that never returns is ended from outside, with a dump",
           "[diagnostics][crashdumps]" )
{
    // #310: an in-process attempt suspends the crashed process's other threads, its own bounded
    // wait among them, so a hung one used to leave the process stuck and the record without a
    // result. The watcher started before attempt 1 takes over after the bound: it dumps a snapshot
    // from outside, ends the process and writes the result. The stall hook blocks the attempt with
    // its dump file open, as a real hang does.
    struct Case {
        const char* failures; // forced failures before the attempt that hangs
        int attempt;          // the attempt that hangs
        const char* stall;    // "inprocess", or also a stage where the watcher itself then stalls
    };
    // The third: the watcher writes its dump, then stalls freeing the snapshot; its watchdog still
    // publishes that dump (a written dump is kept, as attempt 3's "free" case keeps one).
    for ( const auto& hang : { Case{ "0", 1, "inprocess" }, Case{ "1", 2, "inprocess" },
                               Case{ "0", 1, "inprocess,free" } } ) {
        INFO( "attempt " << hang.attempt << " hangs, stall " << hang.stall );
        QTemporaryDir dir;
        REQUIRE( dir.isValid() );
        const auto folder = dir.filePath( "crashes" );
        QProcess process;
        process.setWorkingDirectory( dir.path() );
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert( "CILOGG_TEST_MINIDUMP_FAILURES", hang.failures );
        environment.insert( "CILOGG_TEST_MINIDUMP_STALL", hang.stall );
        // The watcher's bound; its snapshot dump comes after it (a real one: give it time).
        constexpr int BoundMs = 5000;
        environment.insert( "CILOGG_TEST_MINIDUMP_ATTEMPT_MS", QString::number( BoundMs ) );
        process.setProcessEnvironment( environment );
        QElapsedTimer elapsed;
        elapsed.start();
        process.start( QString::fromUtf8( CRASH_FIXTURE_PATH ), { folder, "segv" } );
        REQUIRE( process.waitForFinished( 120000 ) );
        // Ended by the watcher, not after the crashed thread's 5 minutes (it is not suspended by
        // the stall hook, but its wait would be by a real hang).
        CHECK( elapsed.elapsed() < 90000 );
        CHECK( elapsed.elapsed() >= BoundMs - 100 );
        // The watcher ends the process as the crash would have.
        CHECK( static_cast<uint>( process.exitCode() ) == 0xC0000005u );
        const auto records
            = QDir( folder ).entryList( { QStringLiteral( "crash-*.txt" ) }, QDir::Files );
        REQUIRE( records.size() == 1 );
        // The watcher moves its dump and writes the result just after the process ends.
        const auto watcherBusy = [ &folder ] {
            return !QDir( folder )
                        .entryList( { QStringLiteral( "*.watch*" ) }, QDir::Files )
                        .isEmpty();
        };
        QString text;
        QElapsedTimer finishing;
        finishing.start();
        do {
            text = readText( QDir( folder ).filePath( records.front() ) );
            if ( text.contains( "dump result:" ) && !watcherBusy() )
                break;
            std::this_thread::sleep_for( std::chrono::milliseconds( 100 ) );
        } while ( finishing.elapsed() < 15000 );
        INFO( text.toStdString() );
        // Said before each in-process attempt, so the record shows which one hung.
        CHECK( text.contains( "dump attempt 1: started" ) );
        CHECK( text.contains( "dump attempt 2: started" ) == ( hang.attempt == 2 ) );
        CHECK( !text.contains( "dump snapshot: started" ) );
        CHECK( text.contains( "dump watcher: took over" ) );
        CHECK( text.contains( QStringLiteral( "dump result: written (attempt %1 of 3 did not return "
                                              "within %2 ms; snapshot by the watcher)" )
                                  .arg( hang.attempt )
                                  .arg( BoundMs ) ) );
        // The snapshot's dump, under the crash's name, with the crash's exception; nothing else left.
        const auto files = QDir( folder ).entryList( QDir::Files );
        INFO( files.join( QLatin1Char( ' ' ) ).toStdString() );
        const auto dumps
            = QDir( folder ).entryList( { QStringLiteral( "crash-*.dmp" ) }, QDir::Files );
        REQUIRE( dumps.size() == 1 );
        CHECK( QDir( folder )
                   .entryList( { QStringLiteral( "*.watch*" ), QStringLiteral( "*.stage" ) },
                               QDir::Files )
                   .isEmpty() );
        CHECK( isMinidump( QDir( folder ).filePath( dumps.front() ) ) );
        CHECK( dumpExceptionCode( QDir( folder ).filePath( dumps.front() ) ) == 0xC0000005u );
    }
}
#endif

TEST_CASE( "A report whose attachment cannot be copied is incomplete, so a crash is retried",
           "[diagnostics]" )
{
    // reportPendingCrashes() marks a crash reported only when its report is complete; a report
    // without the crash record (a full disk, say) must not count as one.
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    DiagnosticReports::setRoot( root.filePath( "reports" ) );
    ReportRequest request( "crash", "Crash in an earlier run", "boom", {} );
    request.attachments = { root.filePath( "missing-crash-record.txt" ) };
    const auto result = DiagnosticReports::create( request );
    CHECK_FALSE( result.ok );
    CHECK_FALSE( result.directory.isEmpty() ); // the partial folder stays as evidence
    CHECK_FALSE( result.error.isEmpty() );
}

TEST_CASE( "A minidump helper that takes too long is ended and its dump removed", "[diagnostics]" )
{
    if ( !CrashDumps::minidumpsSupported() ) {
        return;
    }
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    const auto path = dir.filePath( "late.dmp" );
    DumpHelperGuard helper;
    CrashDumps::setProcessDumpTimeoutForTest( 0 ); // give up at once
    QString error;
    CHECK_FALSE( CrashDumps::writeProcessDump( path, false, &error ) );
    CHECK( error.contains( "not written within" ) );
    // The helper was ended and the partial dump removed: nothing stays behind unannounced.
    CHECK_FALSE( QFileInfo::exists( path ) );
}

TEST_CASE( "A crash whose dump is still being written by a running process waits", "[diagnostics]" )
{
    // A full-memory dump can take minutes: while the record has no dump result and its process
    // runs, a starting CILogg neither reports the crash nor removes the dump.
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    REQUIRE( CrashDumps::setFolder( root.path() ) );
    const auto base = root.filePath( "crash-20260101-000000-1" );
    writeFile( base + ".txt",
               QStringLiteral( "reason: writing\npid: %1\ndump: full memory\nstack:\n" )
                   .arg( QCoreApplication::applicationPid() )
                   .toUtf8() );
    writeFile( base + ".dmp", "MDMP" );
    age( base + ".txt" );
    CHECK( CrashDumps::pendingCrashes().isEmpty() );
    CHECK( QFileInfo::exists( base + ".dmp" ) );

    // Once that process is gone, the unfinished dump is removed and the crash reported.
    writeFile( base + ".txt", "reason: writing\npid: 0\ndump: full memory\nstack:\n" );
    age( base + ".txt" );
    const auto pending = CrashDumps::pendingCrashes();
    REQUIRE( pending.size() == 1 );
    CHECK( pending.front().toMap().value( "dump" ).toString().isEmpty() );
    CHECK_FALSE( QFileInfo::exists( base + ".dmp" ) );
}

TEST_CASE( "Dumps are kept within their size cap, the newest one always", "[diagnostics]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    REQUIRE( CrashDumps::setFolder( root.path() ) );
    struct Restore {
        ~Restore()
        {
            CrashDumps::setDumpSizeCapForTest( -1 );
        }
    } restore;
    for ( int index = 1; index <= 3; ++index ) {
        const auto base
            = root.filePath( QStringLiteral( "crash-2026010%1-000000-%1" ).arg( index ) );
        writeFile( base + ".txt", "reason: old\ndump result: written\n" );
        writeFile( base + ".dmp", QByteArray( 100, 'x' ) );
    }
    CrashDumps::setDumpSizeCapForTest( 150 ); // room for one dump only
    CrashDumps::prune( 10 );
    const QDir dir( root.path() );
    CHECK( dir.exists( "crash-20260103-000000-3.dmp" ) ); // the newest stays
    CHECK_FALSE( dir.exists( "crash-20260102-000000-2.dmp" ) );
    CHECK_FALSE( dir.exists( "crash-20260101-000000-1.dmp" ) );
    CHECK( dir.entryList( { "crash-*.txt" }, QDir::Files ).size() == 3 ); // records stay

    // Even a single dump over the cap is kept: the newest one always is.
    CrashDumps::setDumpSizeCapForTest( 10 );
    CrashDumps::prune( 10 );
    CHECK( dir.exists( "crash-20260103-000000-3.dmp" ) );
}

TEST_CASE( "A dump still pending after an hour no longer holds its crash back", "[diagnostics]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    REQUIRE( CrashDumps::setFolder( root.path() ) );
    const auto record = root.filePath( "crash-20260101-000000-1.txt" );
    // The process id is this test's own (alive), but the record is two hours old.
    writeFile( record, QStringLiteral( "reason: stuck\npid: %1\ndump: full memory\n" )
                           .arg( QCoreApplication::applicationPid() )
                           .toUtf8() );
    QFile file( record );
    REQUIRE( file.open( QIODevice::ReadWrite ) );
    REQUIRE( file.setFileTime( QDateTime::currentDateTime().addSecs( -2 * 3600 ),
                               QFileDevice::FileModificationTime ) );
    file.close();
    CHECK( CrashDumps::pendingCrashes().size() == 1 );
}

TEST_CASE( "The full-memory setting reaches the crash record", "[diagnostics]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    REQUIRE( CrashDumps::setFolder( root.path() ) );
    struct Restore {
        ~Restore()
        {
            CrashDumps::setFullMemory( false );
        }
    } restore;
    CrashDumps::setFullMemory( true );
    CHECK( CrashDumps::fullMemory() );
    const auto record = CrashDumps::writeCrashForTest( QStringLiteral( "full memory test" ) );
    REQUIRE( QFileInfo::exists( record ) );
    if ( CrashDumps::minidumpsSupported() ) {
        CHECK( readText( record ).contains( "dump: full memory" ) );
    }
}

TEST_CASE( "Module folders leave Linux stack frames", "[diagnostics]" )
{
    // Through the record that a report attaches: the zip may be shared, a folder names the user.
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    DiagnosticReports::setRoot( root.filePath( "reports" ) );
    REQUIRE( CrashDumps::setFolder( root.filePath( "crashes" ) ) );
    const auto record = root.filePath( "crashes/crash-20260101-000000-1.txt" );
    const QByteArray original = "reason: test\nstack:\n/home/someone/apps/cilogg(+0x12) [0x55]\n"
                                "/home/someone/My Apps/libplugin.so(run+0x8) [0x66]\n"
                                "/home/some(one)/app/libparen.so(+0x12) [0x77]\n"
                                "/home/someone/app/cilogg(operator/(int, int)+0x9) [0x88]\n"
                                "/home/someone/app/libnospace.so(+0x5)[0x99]\n"
                                "/lib/x86_64-linux-gnu/libc.so.6(__libc_start_main+0x80) [0x7f]\n";
    writeFile( record, original );
    age( record );
    const auto pending = CrashDumps::pendingCrashes();
    REQUIRE( pending.size() == 1 );
    const auto clean = pending.front().toMap().value( "text" ).toString();
    CHECK( clean.contains( "\ncilogg(+0x12) [0x55]" ) );
    CHECK( clean.contains( "\nlibplugin.so(run+0x8) [0x66]" ) ); // a folder with a space too
    CHECK( clean.contains( "\nlibparen.so(+0x12) [0x77]" ) );    // a folder with parentheses
    // A demangled name may hold "/" and "(": only the folder before the module goes.
    CHECK( clean.contains( "\ncilogg(operator/(int, int)+0x9) [0x88]" ) );
    // Newer glibc writes no space before the address.
    CHECK( clean.contains( "\nlibnospace.so(+0x5)[0x99]" ) );
    CHECK( clean.contains( "\nlibc.so.6(__libc_start_main+0x80)" ) );
    CHECK_FALSE( clean.contains( "someone" ) );
    CHECK_FALSE( clean.contains( "/lib/" ) );
    // The record file stays as it was: the report gets the cleaned text, never the original.
    CHECK( readText( record ).toUtf8() == original );
    const auto reports = DiagnosticReports::reportPendingCrashes();
    REQUIRE( reports.size() == 1 );
    REQUIRE( reports.front().result.ok );
    const auto attached = readText(
        QDir( reports.front().result.directory ).filePath( QFileInfo( record ).fileName() ) );
    CHECK( attached == clean );
}

TEST_CASE( "The minidump helper dumps a snapshot, not the paused process", "[diagnostics]" )
{
    if ( !CrashDumps::minidumpsSupported() ) {
        return;
    }
    // Dumping the process itself would keep it suspended for the whole dump; the snapshot only
    // for its capture. The helper says which way it went.
    QTemporaryDir dir;
    REQUIRE( dir.isValid() );
    const auto path = dir.filePath( "snapshot.dmp" );
    QProcess helper;
    helper.start( QString::fromUtf8( CRASH_FIXTURE_PATH ),
                  { QStringLiteral( "--internal-minidump-writer" ),
                    QString::number( QCoreApplication::applicationPid() ),
                    QDir::toNativeSeparators( path ), QStringLiteral( "small" ) } );
    REQUIRE( helper.waitForFinished( 60000 ) );
    const auto output = QString::fromLocal8Bit( helper.readAllStandardOutput() );
    INFO( output.toStdString() );
    CHECK( helper.exitCode() == 0 );
    CHECK( output.contains( "dumped: snapshot" ) );
    CHECK( isMinidump( path ) );
}

TEST_CASE( "At startup an earlier crash is reported and journaled, with no notice in automation",
           "[diagnostics]" )
{
    QTemporaryDir root;
    REQUIRE( root.isValid() );
    ReportRootGuard guard;
    DiagnosticReports::setRoot( root.filePath( "reports" ) );
    REQUIRE( CrashDumps::setFolder( root.filePath( "crashes" ) ) );
    const auto record = root.filePath( "crashes/crash-20260101-000000-1.txt" );
    writeFile( record, "reason: earlier crash for the startup test\nstack:\n" );
    age( record );
    ActivityJournal::clear();
    IssueReporter::setInteractive( false );
    IssueReporter::reportPendingCrashes();
    IssueReporter::setInteractive( true );

    CHECK( DiagnosticReports::list().size() == 1 );
    const auto entries = ActivityJournal::entries();
    CHECK( std::any_of( entries.begin(), entries.end(), []( const JournalEntry& entry ) {
        return entry.text.contains( "An earlier run crashed: earlier crash for the startup test" );
    } ) );
    const auto windows = QApplication::topLevelWidgets();
    CHECK_FALSE( std::any_of( windows.begin(), windows.end(), []( QWidget* widget ) {
        return qobject_cast<QMessageBox*>( widget ) != nullptr;
    } ) );
}
