// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// R06b on Windows: unhandled exceptions, abort() and pure virtual calls write a crash record and a
// minidump; a vectored exception handler records where each C++ exception is thrown.
//
// The crashing thread may have almost no stack left (a stack overflow): it only captures its own
// frames into a static job and hands everything else to a helper thread with a fresh stack. The
// record is written before the dump, so a dump that hangs or is cut short still leaves a record.

#include "crashdumps_platform.h"

#include <QDir>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <exception>
#include <string>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// windows.h first
#include <dbghelp.h>
#include <processsnapshot.h>
#include <shellapi.h>

namespace cilogg::diagnostics::detail {
namespace {

wchar_t nativeFolder[ PathCapacity ] = {};
wchar_t lastRecord[ PathCapacity ] = {};

thread_local ThrowSite windowsThrow;
constexpr DWORD MsvcExceptionCode = 0xE06D7363; // a C++ throw
constexpr DWORD CrashWaitMs = 5 * 60 * 1000;    // a full-memory dump can take minutes
// #315: the stack a stack overflow's handler keeps.
constexpr ULONG OverflowStackGuarantee = 64 * 1024;
// #317: set once the handlers are installed; from then on every new thread keeps that stack too.
volatile LONG guaranteeNewThreads = 0;

constexpr auto SmallDump
    = static_cast<MINIDUMP_TYPE>( MiniDumpNormal | MiniDumpWithThreadInfo
                                  | MiniDumpWithUnloadedModules | MiniDumpWithProcessThreadData );
constexpr auto FullDump = static_cast<MINIDUMP_TYPE>(
    MiniDumpWithFullMemory | MiniDumpWithFullMemoryInfo | MiniDumpWithHandleData
    | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules );

// Every DbgHelp call (symbols, the crash dump) holds this: DbgHelp is not thread-safe.
SRWLOCK dbghelpLock = SRWLOCK_INIT;
constexpr int DbgHelpCrashAttempts = 50; // 100 ms each

// The one crash of this process (guarded by `crashing`), filled by the crashing thread.
struct CrashJob {
    const char* reason = nullptr; // fixed text, or null: named from `info`
    EXCEPTION_POINTERS* info = nullptr;
    DWORD threadId = 0;
    void* frames[ CrashFrames ] = {};
    int frameCount = 0;
    ThrowSite thrown; // the crashing thread's latest C++ throw
};
CrashJob crashJob;
std::atomic_bool crashDone{ false };
// The throw site std::terminate kept before it rethrew to name the exception.
ThrowSite frozenThrow;
std::atomic_bool throwFrozen{ false };

// The helper thread's buffers (static: nothing big on any stack).
wchar_t basePath[ PathCapacity ] = {};
wchar_t dumpPath[ PathCapacity ] = {};
wchar_t recordPath[ PathCapacity ] = {};
char reasonText[ 512 ] = {};
char recordText[ 4096 ] = {};

// #232: how many crash dump attempts fail on purpose (CILOGG_TEST_MINIDUMP_FAILURES, read when the
// handlers are installed), so that the tests run the retry and the snapshot every time.
int forcedDumpFailures = 0;
constexpr DWORD ForcedDumpError = 0xE0000232; // a customer-defined code no system call returns

// #321: the third attempt runs in another process. The minidump helper (runDumpHelper: CILogg
// itself, or the tests' crash_fixture) snapshots and dumps this one from outside, with its own
// watchdog: on some Windows CI runners PssCaptureSnapshot of the crashed process from inside it
// never returned (#304). This process waits for the helper with a bound and ends it when the bound
// runs out, which also ends any freeze it holds. The helper says how far it got in
// "<dump>.stage" (a DumpStage name, then "+" once the dump is written and closed).
enum DumpStage : int { StageOpen = 1, StageCapture, StageDump, StageFree };
// When the crashed thread started to wait for crashThread (CrashWaitMs from then): the snapshot's
// bound ends before that wait does, so the result is recorded (review of #307).
std::atomic<ULONGLONG> crashWaitStarted{ 0 };
constexpr DWORD RecordMarginMs = 5000;
constexpr DWORD SnapshotAttemptMs = 60 * 1000;          // a small dump of a snapshot: seconds
constexpr DWORD FullSnapshotAttemptMs = 4 * 60 * 1000;  // a full one: minutes, within CrashWaitMs
constexpr DWORD HelperGraceMs = 5000; // the helper's own watchdog ends after this process's bound
// Test hooks (read when the handlers are installed, and by the helper): CILOGG_TEST_MINIDUMP_STALL
// names a stage ("capture", "dump" or "free") where the helper blocks for good;
// CILOGG_TEST_MINIDUMP_ATTEMPT_MS shortens the bound.
int stalledStage = 0;
DWORD attemptBoundMs = 0;
// #310: an in-process attempt (1 or 2) suspends every other thread of this process while it runs,
// the crashed thread's bounded wait too, so only another process can end one that never returns.
// Before attempt 1 the minidump helper starts as a watcher (--watch): when the attempts outlast
// their bound it takes the dump's token, dumps a snapshot of this process from outside, ends the
// process and appends the dump result to the record. The crash handler takes the token when its
// attempts return, and ends the watcher. CILOGG_TEST_MINIDUMP_STALL=inprocess blocks an in-process
// attempt for good, with its dump file open, as a real hang would.
bool stalledInProcess = false;
HANDLE dumpToken = nullptr;
HANDLE watcherProcess = nullptr;
constexpr wchar_t WatchSuffix[] = L".watch";
// The token's name: this process and this crash (a test writes several crashes in one process).
void appendTokenName( wchar_t* out, size_t capacity, DWORD pid, unsigned long long crash )
{
    out[ 0 ] = 0;
    append( out, capacity, L"Local\\CILoggCrashDump-" );
    appendNumber( out, capacity, pid );
    append( out, capacity, L"-" );
    appendNumber( out, capacity, crash );
}
// The helper program, as a native path: this program when the handlers are installed, or what
// setDumpHelper names; nothing is converted during a crash.
wchar_t helperProgram[ PathCapacity ] = {};
wchar_t stagePath[ PathCapacity ] = {};
wchar_t helperCommand[ 4 * PathCapacity ] = {};
const char* stageName( int stage )
{
    switch ( stage ) {
    case StageOpen:
        return "open";
    case StageCapture:
        return "capture";
    case StageDump:
        return "dump";
    case StageFree:
        return "free";
    default:
        return "start";
    }
}
int stageNamed( const char* name, size_t length )
{
    for ( int stage = StageOpen; stage <= StageFree; ++stage ) {
        const auto* candidate = stageName( stage );
        if ( std::strlen( candidate ) == length && std::strncmp( candidate, name, length ) == 0 ) {
            return stage;
        }
    }
    return 0;
}
int stallFromEnvironment()
{
    const auto* stall = std::getenv( "CILOGG_TEST_MINIDUMP_STALL" );
    if ( stall == nullptr ) {
        return 0;
    }
    // #310: "inprocess,<stage>" also stalls the watcher at <stage>.
    constexpr char InProcess[] = "inprocess,";
    if ( std::strncmp( stall, InProcess, sizeof( InProcess ) - 1 ) == 0 ) {
        stall += sizeof( InProcess ) - 1;
    }
    return stageNamed( stall, std::strlen( stall ) );
}

// MiniDumpWriteDump of a PSS snapshot: tell DbgHelp the handle is a snapshot.
BOOL CALLBACK snapshotCallback( void*, const PMINIDUMP_CALLBACK_INPUT input,
                                PMINIDUMP_CALLBACK_OUTPUT output )
{
    if ( input != nullptr && output != nullptr
         && input->CallbackType == IsProcessSnapshotCallback ) {
        output->Status = S_FALSE;
    }
    return TRUE;
}

// Writes the crash dump of this process to `path`, in this process. On failure `error` is why:
// GetLastError() of the call that failed (MiniDumpWriteDump gives an HRESULT).
bool writeMinidumpFile( const wchar_t* path, EXCEPTION_POINTERS* info, DWORD threadId, bool full,
                        DWORD* error )
{
    *error = 0;
    if ( forcedDumpFailures > 0 ) {
        --forcedDumpFailures;
        *error = ForcedDumpError;
        return false;
    }
    const auto file = CreateFileW( path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr );
    if ( file == INVALID_HANDLE_VALUE ) {
        *error = GetLastError();
        return false;
    }
    if ( stalledInProcess ) {
        Sleep( INFINITE ); // #310: a test's hung attempt, holding its dump file like a real one
    }
    MINIDUMP_EXCEPTION_INFORMATION exception{ threadId, info, FALSE };
    const BOOL written = MiniDumpWriteDump( GetCurrentProcess(), GetCurrentProcessId(), file,
                                            full ? FullDump : SmallDump,
                                            info != nullptr ? &exception : nullptr, nullptr,
                                            nullptr );
    if ( !written ) {
        *error = GetLastError();
    }
    CloseHandle( file );
    if ( !written ) {
        DeleteFileW( path );
    }
    return written != FALSE;
}

// "module.dll+0x1234" for a code address, as UTF-8.
void appendModuleOffset( char* out, size_t capacity, const void* address )
{
    HMODULE module = nullptr;
    wchar_t modulePath[ MAX_PATH ] = {};
    if ( GetModuleHandleExW( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                 | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             static_cast<LPCWSTR>( address ), &module )
         && GetModuleFileNameW( module, modulePath, MAX_PATH ) > 0 ) {
        const wchar_t* name = modulePath;
        for ( const wchar_t* at = modulePath; *at != 0; ++at ) {
            if ( *at == L'\\' || *at == L'/' ) {
                name = at + 1;
            }
        }
        char utf8[ MAX_PATH * 3 ] = {};
        WideCharToMultiByte( CP_UTF8, 0, name, -1, utf8, static_cast<int>( sizeof( utf8 ) - 1 ),
                             nullptr, nullptr );
        append( out, capacity, utf8 );
        append( out, capacity, "+0x" );
        appendNumber( out, capacity,
                      static_cast<unsigned long long>( reinterpret_cast<const char*>( address )
                                                       - reinterpret_cast<const char*>( module ) ),
                      16 );
        return;
    }
    append( out, capacity, "0x" );
    appendNumber( out, capacity, reinterpret_cast<unsigned long long>( address ), 16 );
}

void writeAll( HANDLE file, const char* text )
{
    DWORD written = 0;
    WriteFile( file, text, static_cast<DWORD>( std::strlen( text ) ), &written, nullptr );
}

void writeFrames( HANDLE file, void* const* frames, int count )
{
    for ( int index = 0; index < count; ++index ) {
        char line[ MAX_PATH * 3 + 64 ] = "  ";
        appendModuleOffset( line, sizeof( line ), frames[ index ] );
        append( line, sizeof( line ), "\n" );
        writeAll( file, line );
    }
}

const char* exceptionName( DWORD code )
{
    switch ( code ) {
    case EXCEPTION_ACCESS_VIOLATION:
        return "access violation";
    case EXCEPTION_STACK_OVERFLOW:
        return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION:
        return "illegal instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
        return "integer division by zero";
    case EXCEPTION_IN_PAGE_ERROR:
        return "in-page error";
    case MsvcExceptionCode:
        return "unhandled C++ exception";
    default:
        return "unhandled exception";
    }
}

// The MSVC C++ exception record (x64/ARM64: image-relative offsets). Its parameters are the magic
// number, the thrown object, the ThrowInfo and the image base.
#pragma pack( push, 4 )
struct CatchableType {
    DWORD properties;
    DWORD typeDescriptor; // offset of a TypeDescriptor
    int memberDisplacement;
    int vbtableDisplacement;
    int vdisplacement;
    DWORD size;
    DWORD copyFunction;
};
struct CatchableTypeArray {
    int count;
    DWORD types[ 1 ]; // offsets of CatchableType
};
struct ThrowInfo {
    DWORD attributes;
    DWORD unwind;
    DWORD forwardCompat;
    DWORD catchableTypes; // offset of a CatchableTypeArray
};
#pragma pack( pop )
struct TypeDescriptor {
    const void* vftable;
    void* spare;
    char name[ 1 ];
};

// The std::exception inside an uncaught C++ exception, or null. No C++ objects here: it reads the
// record under SEH, in case it is not what it claims to be.
const std::exception* thrownStdException( const EXCEPTION_RECORD* record )
{
    __try {
        if ( record->ExceptionCode != MsvcExceptionCode || record->NumberParameters < 4 ) {
            return nullptr;
        }
        const auto base = static_cast<ULONG_PTR>( record->ExceptionInformation[ 3 ] );
        const auto* object = reinterpret_cast<const char*>( record->ExceptionInformation[ 1 ] );
        const auto* throwInfo
            = reinterpret_cast<const ThrowInfo*>( record->ExceptionInformation[ 2 ] );
        if ( base == 0 || object == nullptr || throwInfo == nullptr ) {
            return nullptr;
        }
        const auto* types
            = reinterpret_cast<const CatchableTypeArray*>( base + throwInfo->catchableTypes );
        for ( int index = 0; index < types->count && index < 64; ++index ) {
            const auto* type
                = reinterpret_cast<const CatchableType*>( base + types->types[ index ] );
            const auto* descriptor
                = reinterpret_cast<const TypeDescriptor*>( base + type->typeDescriptor );
            if ( std::strcmp( descriptor->name, ".?AVexception@std@@" ) == 0 ) {
                return reinterpret_cast<const std::exception*>( object + type->memberDisplacement );
            }
        }
    } __except ( EXCEPTION_EXECUTE_HANDLER ) {
    }
    return nullptr;
}

// Appends what() of an uncaught std::exception.
void appendExceptionText( char* out, size_t capacity, const std::exception* exception )
{
    const char* text = nullptr;
    __try {
        text = exception->what();
        if ( text != nullptr ) {
            append( out, capacity, text );
        }
    } __except ( EXCEPTION_EXECUTE_HANDLER ) {
    }
}

// The reason line: the fixed text, or the exception (with the text of an uncaught std::exception,
// which reaches the unhandled-exception filter rather than std::terminate).
void formatReason( char* out, size_t capacity, const CrashJob& job )
{
    if ( job.reason != nullptr ) {
        append( out, capacity, job.reason );
        return;
    }
    const auto* record = job.info != nullptr ? job.info->ExceptionRecord : nullptr;
    const auto code = record != nullptr ? record->ExceptionCode : 0;
    if ( const auto* exception = record != nullptr ? thrownStdException( record ) : nullptr ) {
        append( out, capacity, "uncaught exception: " );
        appendExceptionText( out, capacity, exception );
    }
    else {
        append( out, capacity, exceptionName( code ) );
    }
    append( out, capacity, " (0x" );
    appendNumber( out, capacity, code, 16, 8 );
    append( out, capacity, ")" );
}

// #321: the snapshot attempt, by the minidump helper in another process, bounded: false with
// `error` WAIT_TIMEOUT and `timedOutStage` the stage the helper was in when the bound ran out, or
// with the helper's own error (its exit code). A dump the helper completed is kept even when only
// freeing its snapshot did not end in time.
bool writeHelperSnapshot( bool full, DWORD* error, int* timedOutStage )
{
    *error = 0;
    if ( forcedDumpFailures > 0 ) {
        --forcedDumpFailures;
        *error = ForcedDumpError;
        return false;
    }
    DWORD bound = attemptBoundMs != 0 ? attemptBoundMs
                  : full                ? FullSnapshotAttemptMs
                                        : SnapshotAttemptMs;
    // Within what is left of the crashed thread's wait, so the result is recorded before it ends.
    if ( const auto started = crashWaitStarted.load() ) {
        const auto used = GetTickCount64() - started;
        const auto left = used + RecordMarginMs < CrashWaitMs
                              ? static_cast<DWORD>( CrashWaitMs - RecordMarginMs - used )
                              : 0;
        bound = left < bound ? left : bound;
    }
    if ( bound == 0 ) {
        // The crashed thread's wait is all but over: no snapshot it could not wait for.
        *error = WAIT_TIMEOUT;
        *timedOutStage = StageOpen;
        return false;
    }
    if ( helperProgram[ 0 ] == 0 ) {
        *error = ERROR_FILE_NOT_FOUND;
        return false;
    }
    stagePath[ 0 ] = 0;
    append( stagePath, PathCapacity, dumpPath );
    append( stagePath, PathCapacity, L".stage" );
    DeleteFileW( stagePath );
    const auto capacity = sizeof( helperCommand ) / sizeof( helperCommand[ 0 ] );
    helperCommand[ 0 ] = 0;
    append( helperCommand, capacity, L"\"" );
    append( helperCommand, capacity, helperProgram );
    append( helperCommand, capacity, L"\" --internal-minidump-writer " );
    appendNumber( helperCommand, capacity, GetCurrentProcessId() );
    append( helperCommand, capacity, L" \"" );
    append( helperCommand, capacity, dumpPath );
    append( helperCommand, capacity, full ? L"\" full --thread " : L"\" small --thread " );
    appendNumber( helperCommand, capacity, crashJob.threadId );
    append( helperCommand, capacity, L" --exception " );
    appendNumber( helperCommand, capacity,
                  static_cast<unsigned long long>( reinterpret_cast<ULONG_PTR>( crashJob.info ) ),
                  16 );
    append( helperCommand, capacity, L" --watchdog " );
    appendNumber( helperCommand, capacity, static_cast<unsigned long long>( bound ) + HelperGraceMs );
    STARTUPINFOW startup{};
    startup.cb = sizeof( startup );
    PROCESS_INFORMATION started{};
    if ( !CreateProcessW( helperProgram, helperCommand, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                          nullptr, nullptr, &startup, &started ) ) {
        *error = GetLastError();
        return false;
    }
    CloseHandle( started.hThread );
    const auto waited = WaitForSingleObject( started.hProcess, bound );
    DWORD exitCode = WAIT_TIMEOUT;
    if ( waited == WAIT_OBJECT_0 ) {
        GetExitCodeProcess( started.hProcess, &exitCode );
    }
    else {
        // Ending the helper also ends a snapshot freeze it holds, and closes its files.
        TerminateProcess( started.hProcess, WAIT_TIMEOUT );
        WaitForSingleObject( started.hProcess, 5000 );
    }
    CloseHandle( started.hProcess );
    // How far the helper got: its last complete line, "<stage>" or "<stage>+" once the dump is
    // written and closed.
    static char stageLines[ 256 ] = {};
    std::memset( stageLines, 0, sizeof( stageLines ) );
    DWORD read = 0;
    const auto stageFile = CreateFileW( stagePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr );
    if ( stageFile != INVALID_HANDLE_VALUE ) {
        ReadFile( stageFile, stageLines, sizeof( stageLines ) - 1, &read, nullptr );
        CloseHandle( stageFile );
    }
    DeleteFileW( stagePath );
    // The last line the helper finished (it ends with a newline).
    char* stageText = stageLines;
    if ( auto* last = std::strrchr( stageLines, '\n' ) ) {
        *last = 0;
        if ( auto* previous = std::strrchr( stageLines, '\n' ) ) {
            stageText = previous + 1;
        }
    }
    else {
        stageLines[ 0 ] = 0; // no complete line
    }
    const auto* plus = std::strchr( stageText, '+' );
    const int stage
        = stageNamed( stageText, plus != nullptr ? static_cast<size_t>( plus - stageText )
                                                 : std::strlen( stageText ) );
    if ( waited == WAIT_OBJECT_0 ) {
        *error = exitCode;
        return exitCode == 0;
    }
    if ( plus != nullptr ) {
        // Only freeing the helper's snapshot did not end in time: the dump is complete.
        return true;
    }
    *error = WAIT_TIMEOUT;
    *timedOutStage = stage != 0 ? stage : StageOpen;
    // The ended helper's handles close a moment after it ends: retry the delete for a while.
    for ( int tries = 0; tries < 20 && !DeleteFileW( dumpPath )
                         && GetLastError() != ERROR_FILE_NOT_FOUND;
          ++tries ) {
        Sleep( 100 );
    }
    return false;
}

// #310: starts the minidump helper as the watcher of the in-process attempts (see dumpToken). False
// when it cannot: the attempts then run unwatched, as before.
bool startDumpWatcher( bool full )
{
    if ( helperProgram[ 0 ] == 0 ) {
        return false;
    }
    static wchar_t tokenName[ 80 ] = {};
    const auto crash = GetTickCount64();
    appendTokenName( tokenName, sizeof( tokenName ) / sizeof( tokenName[ 0 ] ),
                     GetCurrentProcessId(), crash );
    dumpToken = CreateSemaphoreW( nullptr, 1, 1, tokenName );
    if ( dumpToken != nullptr && GetLastError() == ERROR_ALREADY_EXISTS ) {
        CloseHandle( dumpToken ); // not this crash's: its count is not ours to trust
        dumpToken = nullptr;
    }
    if ( dumpToken == nullptr ) {
        return false;
    }
    DWORD bound = attemptBoundMs != 0 ? attemptBoundMs
                  : full              ? FullSnapshotAttemptMs
                                      : SnapshotAttemptMs;
    // The watch and then the watcher's snapshot (of the same bound), within what is left of the
    // crashed thread's wait: a process whose attempts were only slow ends after that wait.
    if ( const auto started = crashWaitStarted.load() ) {
        const auto used = GetTickCount64() - started;
        const auto left = used + RecordMarginMs < CrashWaitMs
                              ? static_cast<DWORD>( CrashWaitMs - RecordMarginMs - used )
                              : 0;
        bound = left / 2 < bound ? left / 2 : bound;
    }
    if ( bound == 0 ) {
        CloseHandle( dumpToken );
        dumpToken = nullptr;
        return false;
    }
    // How the process ends when the watcher ends it: as the crash would have.
    DWORD exitCode = 3; // abort()'s
    if ( crashJob.info != nullptr && crashJob.info->ExceptionRecord != nullptr ) {
        exitCode = crashJob.info->ExceptionRecord->ExceptionCode;
    }
    const auto capacity = sizeof( helperCommand ) / sizeof( helperCommand[ 0 ] );
    helperCommand[ 0 ] = 0;
    append( helperCommand, capacity, L"\"" );
    append( helperCommand, capacity, helperProgram );
    append( helperCommand, capacity, L"\" --internal-minidump-writer " );
    appendNumber( helperCommand, capacity, GetCurrentProcessId() );
    append( helperCommand, capacity, L" \"" );
    append( helperCommand, capacity, dumpPath );
    append( helperCommand, capacity, WatchSuffix );
    append( helperCommand, capacity, full ? L"\" full --thread " : L"\" small --thread " );
    appendNumber( helperCommand, capacity, crashJob.threadId );
    append( helperCommand, capacity, L" --exception " );
    appendNumber( helperCommand, capacity,
                  static_cast<unsigned long long>( reinterpret_cast<ULONG_PTR>( crashJob.info ) ),
                  16 );
    append( helperCommand, capacity, L" --watch " );
    appendNumber( helperCommand, capacity, static_cast<unsigned long long>( bound ) );
    append( helperCommand, capacity, L" --token " );
    appendNumber( helperCommand, capacity, crash );
    append( helperCommand, capacity, L" --exit " );
    appendNumber( helperCommand, capacity, static_cast<unsigned long long>( exitCode ), 16 );
    append( helperCommand, capacity, L" --record \"" );
    append( helperCommand, capacity, recordPath );
    // The watch, then a snapshot dump of the same bound.
    append( helperCommand, capacity, L"\" --watchdog " );
    appendNumber( helperCommand, capacity,
                  2ULL * static_cast<unsigned long long>( bound ) + HelperGraceMs );
    STARTUPINFOW startup{};
    startup.cb = sizeof( startup );
    PROCESS_INFORMATION started{};
    if ( !CreateProcessW( helperProgram, helperCommand, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                          nullptr, nullptr, &startup, &started ) ) {
        CloseHandle( dumpToken );
        dumpToken = nullptr;
        return false;
    }
    CloseHandle( started.hThread );
    watcherProcess = started.hProcess;
    return true;
}

// #310: true when this process keeps the dump (its in-process attempts returned in time); false
// when the watcher took it over, to snapshot, end this process and write the result.
bool keepDumpFromWatcher()
{
    if ( dumpToken == nullptr ) {
        return true; // no watcher
    }
    const bool kept = WaitForSingleObject( dumpToken, 0 ) == WAIT_OBJECT_0;
    if ( kept ) {
        TerminateProcess( watcherProcess, 0 );
        CloseHandle( watcherProcess );
        watcherProcess = nullptr;
        CloseHandle( dumpToken );
        dumpToken = nullptr;
    }
    return kept;
}

// The record (first) and the dump of crashJob, on the helper thread.
DWORD WINAPI crashThread( void* )
{
    const auto& job = crashJob;
    const bool full = fullMemoryFlag.load();
    reasonText[ 0 ] = 0;
    formatReason( reasonText, sizeof( reasonText ), job );

    basePath[ 0 ] = 0;
    append( basePath, PathCapacity, nativeFolder );
    append( basePath, PathCapacity, L"\\crash-" );
    appendStamp( basePath, PathCapacity );
    append( basePath, PathCapacity, L"-" );
    appendNumber( basePath, PathCapacity, GetCurrentProcessId() );
    dumpPath[ 0 ] = 0;
    append( dumpPath, PathCapacity, basePath );
    append( dumpPath, PathCapacity, L".dmp" );
    recordPath[ 0 ] = 0;
    append( recordPath, PathCapacity, basePath );
    append( recordPath, PathCapacity, L".txt" );

    // Shared for writing: a watcher that takes over the dump appends its result (#310).
    const auto file = CreateFileW( recordPath, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr );
    if ( file != INVALID_HANDLE_VALUE ) {
        recordText[ 0 ] = 0;
        auto* text = recordText;
        const auto size = sizeof( recordText );
        append( text, size, "CILogg crash\nreason: " );
        append( text, size, reasonText );
        append( text, size, "\ntime: " );
        appendStamp( text, size );
        append( text, size, " UTC\n" );
        append( text, size, header );
        append( text, size, "pid: " );
        appendNumber( text, size, GetCurrentProcessId() );
        append( text, size, "\nthread: " );
        appendNumber( text, size, job.threadId );
        if ( job.info != nullptr && job.info->ExceptionRecord != nullptr ) {
            append( text, size, "\nexception: 0x" );
            appendNumber( text, size, job.info->ExceptionRecord->ExceptionCode, 16, 8 );
            append( text, size, "\naddress: " );
            appendModuleOffset( text, size, job.info->ExceptionRecord->ExceptionAddress );
        }
        append( text, size, full ? "\ndump: full memory" : "\ndump: small (threads and modules)" );
        append( text, size, "\nstack:\n" );
        writeAll( file, text );
        writeFrames( file, job.frames, job.frameCount );
        if ( job.thrown.count > 0 ) {
            writeAll( file, "last C++ throw on this thread:\n" );
            writeFrames( file, job.thrown.frames, job.thrown.count );
        }
        FlushFileBuffers( file );
    }
    // The dump last: it can take long, and it may not finish. DbgHelp is not thread-safe, and the
    // thread that holds its lock may be the one that crashed: wait a little, then go without.
    bool locked = false;
    for ( int attempt = 0; attempt < DbgHelpCrashAttempts && !locked; ++attempt ) {
        locked = TryAcquireSRWLockExclusive( &dbghelpLock ) != FALSE;
        if ( !locked ) {
            Sleep( 100 );
        }
    }
    // #232: an in-process MiniDumpWriteDump can fail (Windows CI, an uncaught C++ exception): it
    // is tried again, then on a snapshot of the process, whose threads and memory do not change
    // while DbgHelp reads them. Each failure's error goes into the record.
    constexpr int DumpAttempts = 3;
    DWORD errors[ DumpAttempts ] = {};
    ULONGLONG times[ DumpAttempts ] = {};
    int attempts = 0;
    bool written = false;
    // #304: the stage a snapshot attempt was in when its bound ran out, or 0.
    int timedOutStage = 0;
    // #310: the in-process attempts run watched from another process (startDumpWatcher).
    const bool watched = locked && startDumpWatcher( full );
    while ( locked && !written && attempts < DumpAttempts ) {
        if ( attempts == 1 ) {
            Sleep( 100 );
        }
        if ( attempts == DumpAttempts - 1 && watched && !keepDumpFromWatcher() ) {
            break; // the watcher took the dump over: see below
        }
        const auto started = GetTickCount64();
        if ( attempts < DumpAttempts - 1 ) {
            // #310: said before each in-process attempt, so a record whose attempt never returned
            // shows which one (its watcher reads it too).
            if ( file != INVALID_HANDLE_VALUE ) {
                writeAll( file, attempts == 0 ? "dump attempt 1: started\n"
                                              : "dump attempt 2: started\n" );
                FlushFileBuffers( file );
            }
            written = writeMinidumpFile( dumpPath, job.info, job.threadId, full,
                                         &errors[ attempts ] );
        }
        else {
            // #304: said before the snapshot, so a record whose process never got further shows it.
            if ( file != INVALID_HANDLE_VALUE ) {
                writeAll( file, "dump snapshot: started\n" );
                FlushFileBuffers( file );
            }
            written = writeHelperSnapshot( full, &errors[ attempts ], &timedOutStage );
        }
        times[ attempts ] = GetTickCount64() - started;
        ++attempts;
    }
    if ( locked ) {
        ReleaseSRWLockExclusive( &dbghelpLock );
    }
    // #310: the in-process attempts are over (an early success, or before the snapshot above).
    if ( watched && watcherProcess != nullptr && !keepDumpFromWatcher() ) {
        // The watcher took the dump over in the moment the attempts returned: it dumps a snapshot,
        // writes the result and ends this process. Nothing more to write here.
        if ( file != INVALID_HANDLE_VALUE ) {
            CloseHandle( file );
        }
        Sleep( CrashWaitMs );
        return 0;
    }
    if ( file != INVALID_HANDLE_VALUE ) {
        // "dump result: written", "written (attempt 3 of 3, snapshot; earlier errors: ...)" or
        // "failed (errors: ...)"; an error is GetLastError() of the failing call, in hex.
        char result[ 256 ] = {};
        if ( !locked ) {
            append( result, sizeof( result ), "dump result: skipped (DbgHelp was busy)\n" );
        }
        else {
            append( result, sizeof( result ), written ? "dump result: written" : "dump result: failed" );
            if ( attempts > 1 || !written ) {
                if ( written ) {
                    append( result, sizeof( result ), " (attempt " );
                    appendNumber( result, sizeof( result ), static_cast<unsigned long long>( attempts ) );
                    append( result, sizeof( result ),
                            attempts == DumpAttempts ? " of 3, snapshot; earlier errors:"
                                                     : " of 3; earlier errors:" );
                }
                else {
                    append( result, sizeof( result ), " (errors:" );
                }
                const int failed = written ? attempts - 1 : attempts;
                for ( int index = 0; index < failed; ++index ) {
                    append( result, sizeof( result ), " 0x" );
                    appendNumber( result, sizeof( result ), errors[ index ], 16, 8 );
                }
                // #304: "; snapshot timed out in capture" when its bound ran out.
                if ( timedOutStage != 0 ) {
                    append( result, sizeof( result ), "; snapshot timed out in " );
                    append( result, sizeof( result ), stageName( timedOutStage ) );
                }
                append( result, sizeof( result ), ")" );
            }
            // #304: how long each attempt took, so a slow or stuck one shows in the record.
            append( result, sizeof( result ), "\ndump attempt times:" );
            for ( int index = 0; index < attempts; ++index ) {
                append( result, sizeof( result ), " " );
                appendNumber( result, sizeof( result ), times[ index ] );
                append( result, sizeof( result ), " ms" );
            }
            append( result, sizeof( result ), "\n" );
        }
        writeAll( file, result );
        CloseHandle( file );
        lastRecord[ 0 ] = 0;
        append( lastRecord, PathCapacity, recordPath );
    }
    return 0;
}

// A thread that crashes while another one writes the record waits for it (bounded), so the
// process does not end half-way through the record.
void waitForOtherCrash()
{
    for ( DWORD waited = 0; !crashDone.load() && waited < CrashWaitMs; waited += 100 ) {
        Sleep( 100 );
    }
}

void writeCrash( const char* reason, EXCEPTION_POINTERS* info )
{
    if ( crashing.exchange( true ) ) {
        waitForOtherCrash();
        return;
    }
    if ( folderReady.load() ) {
        crashJob.reason = reason;
        crashJob.info = info;
        crashJob.threadId = GetCurrentThreadId();
        crashJob.frameCount
            = static_cast<int>( CaptureStackBackTrace( 0, CrashFrames, crashJob.frames, nullptr ) );
        crashJob.thrown = throwFrozen.load() ? frozenThrow : windowsThrow;
        crashWaitStarted = GetTickCount64();
        if ( const auto thread
             = CreateThread( nullptr, 256 * 1024, crashThread, nullptr, 0, nullptr ) ) {
            WaitForSingleObject( thread, CrashWaitMs );
            CloseHandle( thread );
        }
        else {
            crashThread( nullptr ); // no thread: try on this one
        }
    }
    crashDone = true;
}

LONG WINAPI onUnhandledException( EXCEPTION_POINTERS* info )
{
    writeCrash( nullptr, info );
    return EXCEPTION_CONTINUE_SEARCH; // Windows ends the process as before
}

void onAbortSignal( int )
{
    // std::set_terminate is per thread in the MSVC runtime: on another thread an exception that
    // ends the process (out of a noexcept function, say) arrives here, via the default terminate.
    static char abortReason[ 512 ] = {};
    abortReason[ 0 ] = 0;
    append( abortReason, sizeof( abortReason ), "abort" );
    if ( !crashing.load() ) {
        appendCurrentException( abortReason, sizeof( abortReason ) );
    }
    writeCrash( abortReason, nullptr );
}

void onPureCall()
{
    writeCrash( "pure virtual function call", nullptr );
    std::abort();
}

LONG CALLBACK onFirstChance( EXCEPTION_POINTERS* info )
{
    if ( info != nullptr && info->ExceptionRecord != nullptr
         && info->ExceptionRecord->ExceptionCode == MsvcExceptionCode ) {
        windowsThrow.count = static_cast<int>(
            CaptureStackBackTrace( 1, ThrowSite::Capacity, windowsThrow.frames, nullptr ) );
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

// Symbols for a throw-site frame when a PDB is at hand (a development build). DbgHelp is not
// thread-safe: every DbgHelp call of CILogg takes dbghelpLock (the crash dump too).
QString symbolFor( void* address )
{
    static bool initialized = false;
    AcquireSRWLockExclusive( &dbghelpLock );
    struct Release {
        ~Release()
        {
            ReleaseSRWLockExclusive( &dbghelpLock );
        }
    } release;
    if ( !initialized ) {
        SymSetOptions( SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME | SYMOPT_FAIL_CRITICAL_ERRORS );
        initialized = SymInitialize( GetCurrentProcess(), nullptr, TRUE ) != FALSE;
        if ( !initialized ) {
            return {};
        }
    }
    alignas( SYMBOL_INFO ) char buffer[ sizeof( SYMBOL_INFO ) + 512 ] = {};
    auto* symbol = reinterpret_cast<SYMBOL_INFO*>( buffer );
    symbol->SizeOfStruct = sizeof( SYMBOL_INFO );
    symbol->MaxNameLen = 511;
    DWORD64 displacement = 0;
    if ( !SymFromAddr( GetCurrentProcess(), reinterpret_cast<DWORD64>( address ), &displacement,
                       symbol ) ) {
        return {};
    }
    return QString::fromLocal8Bit( symbol->Name );
}

} // namespace

void installPlatformHandlers()
{
    // #232: tests make the first crash dump attempts fail, to run the retry and the snapshot.
    if ( const auto* failures = std::getenv( "CILOGG_TEST_MINIDUMP_FAILURES" ) ) {
        forcedDumpFailures = std::atoi( failures );
    }
    // #304: tests make the snapshot attempt stall, to check its bound (the helper reads it too).
    stalledStage = stallFromEnvironment();
    if ( const auto* stall = std::getenv( "CILOGG_TEST_MINIDUMP_STALL" ) ) {
        // #310: "inprocess", or "inprocess,<stage>" (the watcher also stalls at <stage>).
        stalledInProcess = std::strncmp( stall, "inprocess", 9 ) == 0
                           && ( stall[ 9 ] == '\0' || stall[ 9 ] == ',' );
    }
    if ( const auto* bound = std::getenv( "CILOGG_TEST_MINIDUMP_ATTEMPT_MS" ) ) {
        attemptBoundMs = static_cast<DWORD>( std::strtoul( bound, nullptr, 10 ) );
    }
    // #321: the snapshot attempt's helper is this program (its main() calls runDumpHelper first)
    // unless setDumpHelper names another.
    if ( helperProgram[ 0 ] == 0 ) {
        GetModuleFileNameW( nullptr, helperProgram, PathCapacity );
    }
    // #315: a stack overflow runs the filter on what is left of the thread's stack, about 15 KB on
    // a machine without AVX-512 and less with it (each saved CONTEXT carries the larger XSAVE
    // area). Capturing the frames and starting the helper thread then overflowed again on a Windows
    // CI runner, which ends the process at once: no record. A guarantee keeps this much stack for
    // the overflow's handler on the thread that installs the handlers (the main thread).
    ULONG guarantee = OverflowStackGuarantee;
    SetThreadStackGuarantee( &guarantee );
    // #317: and on every thread started from now on (the TLS callback below). A worker thread's
    // overflow (QThreadPool, the log-data and filter workers, std::thread) is likelier than the main
    // thread's: deep recursion in a regex or a parser.
    InterlockedExchange( &guaranteeNewThreads, 1 );
    SetUnhandledExceptionFilter( onUnhandledException );
    std::signal( SIGABRT, onAbortSignal );
    _set_purecall_handler( onPureCall );
}

void setNativeDumpHelper( const QString& program )
{
    const auto path = QDir::toNativeSeparators( program ).toStdWString();
    if ( !path.empty() && path.size() < PathCapacity ) {
        std::wcscpy( helperProgram, path.c_str() );
    }
}

unsigned long overflowStackGuarantee()
{
    ULONG current = 0;
    return SetThreadStackGuarantee( &current ) ? current : 0;
}

void writeCrashNow( const char* reason )
{
    writeCrash( reason, nullptr );
}

void freezeThrowSite()
{
    frozenThrow = windowsThrow;
    throwFrozen = true;
}

void resetCrashStateForTest()
{
    crashing = false;
    crashDone = false;
    throwFrozen = false;
}

QString lastRecordPath()
{
    return QString::fromWCharArray( lastRecord );
}

void setNativeFolder( const QString& folder )
{
    const auto native = QDir::toNativeSeparators( folder ).toStdWString();
    nativeFolder[ 0 ] = 0;
    append( nativeFolder, PathCapacity, native.c_str() );
}

QStringList formatThrowFrames( const ThrowSite& site )
{
    QStringList frames;
    for ( int index = 0; index < site.count; ++index ) {
        char text[ MAX_PATH * 3 + 32 ] = {};
        appendModuleOffset( text, sizeof( text ), site.frames[ index ] );
        auto frame = QString::fromUtf8( text );
        // The frames that raise the exception (ntdll, KernelBase, the C++ runtime) come first:
        // start after the runtime's _CxxThrowException.
        if ( frame.startsWith( QLatin1String( "VCRUNTIME" ), Qt::CaseInsensitive ) ) {
            frames.clear();
            continue;
        }
        const auto symbol = symbolFor( site.frames[ index ] );
        frames.push_back( symbol.isEmpty() ? frame : frame + QStringLiteral( " " ) + symbol );
    }
    return frames;
}

namespace {
// The helper's dump file, so its watchdog can remove a dump it cut short.
const wchar_t* helperDumpPath = nullptr;
DWORD helperWatchdogMs = 25 * 1000; // below the caller's 30 s wait; a crash's caller sets its own
// #321: where the crash handler reads how far this helper got ("<dump>.stage"), or empty.
std::wstring helperStagePath;
// Set by the main thread once the dump is written and closed; the watchdog reads it.
std::atomic_bool helperDumpWritten{ false };
std::atomic_int helperCurrentStage{ 0 };

// #310: a watcher (--watch) of a crashed process's in-process attempts. Once it has taken the dump
// over it must end that process and leave a result in its record, whatever happens to the dump.
HANDLE watchedProcess = nullptr;
// Idle, then Owns once the watcher took the dump over, then Finishing for the one thread (main or
// watchdog) that ends the process and writes the result; the other leaves it to that thread.
enum WatchState : int { WatchIdle, WatchOwns, WatchFinishing };
std::atomic_int watchState{ WatchIdle };
bool finishWatch()
{
    int owns = WatchOwns;
    return watchState.compare_exchange_strong( owns, WatchFinishing );
}
unsigned long long watchToken = 0;
const wchar_t* watchRecordPath = nullptr;
DWORD watchExitCode = 3;
DWORD watchBoundMs = 0;
int watchedAttempt = 1;

void appendToWatchedRecord( const char* text )
{
    if ( watchRecordPath == nullptr ) {
        return;
    }
    const auto file = CreateFileW( watchRecordPath, FILE_APPEND_DATA,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                   FILE_ATTRIBUTE_NORMAL, nullptr );
    if ( file != INVALID_HANDLE_VALUE ) {
        writeAll( file, text );
        FlushFileBuffers( file );
        CloseHandle( file );
    }
}

// The in-process attempt that did not return: the last one the record says started.
int lastStartedAttempt()
{
    static char text[ 16 * 1024 ] = {};
    if ( watchRecordPath == nullptr ) {
        return 1;
    }
    const auto file = CreateFileW( watchRecordPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr );
    if ( file == INVALID_HANDLE_VALUE ) {
        return 1;
    }
    DWORD read = 0;
    ReadFile( file, text, sizeof( text ) - 1, &read, nullptr );
    CloseHandle( file );
    text[ read ] = 0;
    return std::strstr( text, "dump attempt 2: started" ) != nullptr ? 2 : 1;
}

// "dump result: written (attempt 1 of 3 did not return within 60000 ms; snapshot by the watcher)",
// or "failed (...; the watcher's snapshot failed: 0x...)" / "... timed out in <stage>)".
void appendWatcherResult( bool written, DWORD why, int timedOutStage )
{
    char line[ 256 ] = {};
    append( line, sizeof( line ), written ? "dump result: written (attempt "
                                          : "dump result: failed (attempt " );
    appendNumber( line, sizeof( line ), static_cast<unsigned long long>( watchedAttempt ) );
    append( line, sizeof( line ), " of 3 did not return within " );
    appendNumber( line, sizeof( line ), static_cast<unsigned long long>( watchBoundMs ) );
    append( line, sizeof( line ), " ms; " );
    if ( written ) {
        append( line, sizeof( line ), "snapshot by the watcher)\n" );
    }
    else if ( timedOutStage != 0 ) {
        append( line, sizeof( line ), "the watcher's snapshot timed out in " );
        append( line, sizeof( line ), stageName( timedOutStage ) );
        append( line, sizeof( line ), ")\n" );
    }
    else {
        append( line, sizeof( line ), "the watcher's snapshot failed: 0x" );
        appendNumber( line, sizeof( line ), why, 16, 8 );
        append( line, sizeof( line ), ")\n" );
    }
    appendToWatchedRecord( line );
}

// Says the watcher took over, then ends the crashed process. The line also renews the record's
// time: a CILogg that starts meanwhile leaves a record younger than 10 s alone, and the result
// follows within that (crashdumps.cpp, MinRecordAgeMs).
void endWatchedProcess()
{
    appendToWatchedRecord( "dump watcher: took over\n" );
    if ( watchedProcess != nullptr ) {
        TerminateProcess( watchedProcess, watchExitCode );
        WaitForSingleObject( watchedProcess, 4000 );
    }
    // Read now that the process cannot start another attempt.
    watchedAttempt = lastStartedAttempt();
}

// The thread that finishes the watch (finishWatch() returned true): ends the crashed process, its
// hung attempt's dump file closes with it, the snapshot's dump (<dump>.watch, written and closed)
// takes that file's name, and the record gets the result. Ends this helper.
[[noreturn]] void publishWatcherDump()
{
    endWatchedProcess();
    std::wstring target( helperDumpPath );
    const auto suffix = std::wcslen( WatchSuffix );
    if ( target.size() > suffix
         && target.compare( target.size() - suffix, suffix, WatchSuffix ) == 0 ) {
        target.resize( target.size() - suffix );
    }
    DWORD why = 0;
    BOOL moved = FALSE;
    for ( int tries = 0; tries < 30 && !moved; ++tries ) { // 3 s: within MinRecordAgeMs
        moved = MoveFileExW( helperDumpPath, target.c_str(), MOVEFILE_REPLACE_EXISTING );
        if ( !moved ) {
            why = GetLastError();
            Sleep( 100 );
        }
    }
    if ( !moved ) {
        DeleteFileW( helperDumpPath );
        DeleteFileW( target.c_str() );
    }
    appendWatcherResult( moved != FALSE, why, 0 );
    ExitProcess( moved ? 0 : why );
}

// #310: a thread that could not finish the watch because the other one is finishing it waits for
// that one to end this helper; returning (main() would exit) could cut its result short.
void waitWhileOtherThreadFinishesWatch()
{
    if ( watchState.load() == WatchFinishing ) {
        Sleep( INFINITE );
    }
}

DWORD WINAPI helperWatchdog( void* )
{
    Sleep( helperWatchdogMs );
    // #310: a watcher whose own snapshot stalled still ends the crashed process and says so. A
    // dump already written and closed (the stall was in freeing the snapshot) is kept.
    if ( finishWatch() ) {
        if ( helperDumpWritten.load() ) {
            publishWatcherDump();
        }
        endWatchedProcess();
        const int stage = helperCurrentStage.load();
        appendWatcherResult( false, WAIT_TIMEOUT, stage != 0 ? stage : StageOpen );
    }
    else {
        waitWhileOtherThreadFinishesWatch(); // the main thread writes the result, then exits
    }
    if ( helperDumpPath != nullptr ) {
        DeleteFileW( helperDumpPath ); // fails while the file is open; the caller removes it then
    }
    ExitProcess( 6 );
}

// #321: says the helper's stage to the crash handler that started it ("+" once the dump is
// written and closed), then stalls there for good when a test asks for it.
void helperStage( int stage )
{
    helperCurrentStage = stage;
    if ( !helperStagePath.empty() ) {
        char text[ 32 ] = {};
        append( text, sizeof( text ), stageName( stage ) );
        if ( helperDumpWritten ) {
            append( text, sizeof( text ), "+" );
        }
        // Appended, one line per stage: ending this helper mid-write never loses an earlier one.
        append( text, sizeof( text ), "\n" );
        const auto file = CreateFileW( helperStagePath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ,
                                       nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr );
        if ( file != INVALID_HANDLE_VALUE ) {
            writeAll( file, text );
            FlushFileBuffers( file );
            CloseHandle( file );
        }
    }
    if ( stage == stalledStage ) {
        Sleep( INFINITE );
    }
}
} // namespace

bool processAlive( long long pid )
{
    if ( pid <= 0 ) {
        return false;
    }
    const auto process
        = OpenProcess( PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>( pid ) );
    if ( process == nullptr ) {
        return GetLastError() == ERROR_ACCESS_DENIED; // it exists, but is not ours to open
    }
    DWORD exitCode = 0;
    const bool running = GetExitCodeProcess( process, &exitCode ) && exitCode == STILL_ACTIVE;
    CloseHandle( process );
    return running;
}

int runDumpHelper( int, char** )
{
    // Wide arguments: the dump path can hold any character (the user name), which the ANSI argv
    // of main() cannot carry.
    int count = 0;
    auto** arguments = CommandLineToArgvW( GetCommandLineW(), &count );
    if ( arguments == nullptr ) {
        return -1;
    }
    struct Free {
        LPWSTR* arguments;
        ~Free()
        {
            LocalFree( arguments );
        }
    } release{ arguments };
    const auto flag = QString::fromLatin1( DumpHelperFlag ).toStdWString();
    if ( count < 5 || flag != arguments[ 1 ] ) {
        return -1;
    }
    const auto pid = static_cast<DWORD>( std::wcstoul( arguments[ 2 ], nullptr, 10 ) );
    helperDumpPath = arguments[ 3 ];
    const bool full = std::wcscmp( arguments[ 4 ], L"full" ) == 0;
    // #321: a crashed process's snapshot attempt adds the crashed thread, its exception pointers
    // (an address in that process) and how long this helper may take.
    DWORD crashedThread = 0;
    ULONG_PTR exceptionPointers = 0;
    for ( int index = 5; index + 1 < count; index += 2 ) {
        if ( std::wcscmp( arguments[ index ], L"--thread" ) == 0 ) {
            crashedThread = static_cast<DWORD>( std::wcstoul( arguments[ index + 1 ], nullptr, 10 ) );
        }
        else if ( std::wcscmp( arguments[ index ], L"--exception" ) == 0 ) {
            exceptionPointers
                = static_cast<ULONG_PTR>( std::wcstoull( arguments[ index + 1 ], nullptr, 16 ) );
        }
        else if ( std::wcscmp( arguments[ index ], L"--watchdog" ) == 0 ) {
            helperWatchdogMs = static_cast<DWORD>( std::wcstoul( arguments[ index + 1 ], nullptr, 10 ) );
        }
        // #310: a watcher of the crashed process's in-process attempts.
        else if ( std::wcscmp( arguments[ index ], L"--watch" ) == 0 ) {
            watchBoundMs = static_cast<DWORD>( std::wcstoul( arguments[ index + 1 ], nullptr, 10 ) );
        }
        else if ( std::wcscmp( arguments[ index ], L"--exit" ) == 0 ) {
            watchExitCode = static_cast<DWORD>( std::wcstoul( arguments[ index + 1 ], nullptr, 16 ) );
        }
        else if ( std::wcscmp( arguments[ index ], L"--record" ) == 0 ) {
            watchRecordPath = arguments[ index + 1 ];
        }
        else if ( std::wcscmp( arguments[ index ], L"--token" ) == 0 ) {
            watchToken = std::wcstoull( arguments[ index + 1 ], nullptr, 10 );
        }
    }
    const bool crash = crashedThread != 0;
    const bool watch = crash && watchBoundMs != 0;
    if ( crash && !watch ) {
        helperStagePath = std::wstring( helperDumpPath ) + L".stage";
    }
    if ( crash ) {
        stalledStage = stallFromEnvironment();
    }
    // A crash's helper says why it failed in its exit code (the Windows error, or an HRESULT,
    // which an int return would make negative: main() would take that for "not a helper"), so it
    // ends itself; the process dump of an exception report keeps its fixed codes. A watcher that
    // took the dump over ends the crashed process first and records the failure (#310).
    const auto failed = [ crash ]( int fixed, DWORD why ) {
        if ( finishWatch() ) {
            endWatchedProcess();
            appendWatcherResult( false, why != 0 ? why : static_cast<DWORD>( fixed ), 0 );
        }
        else {
            waitWhileOtherThreadFinishesWatch(); // the watchdog writes the result, then exits
        }
        if ( crash ) {
            ExitProcess( why != 0 ? why : static_cast<DWORD>( fixed ) );
        }
        return fixed;
    };
    // Never outlive the caller's wait: whatever stalls the dump, end before it gives up.
    if ( const auto watchdog = CreateThread( nullptr, 0, helperWatchdog, nullptr, 0, nullptr ) ) {
        CloseHandle( watchdog );
    }
    if ( watch ) {
        // #310: wait for the in-process attempts; take the dump over only when they outlast the
        // bound and the crash handler has not taken its token (it does when they return).
        watchedProcess = OpenProcess( SYNCHRONIZE | PROCESS_TERMINATE, FALSE, pid );
        wchar_t tokenName[ 80 ] = {};
        appendTokenName( tokenName, sizeof( tokenName ) / sizeof( tokenName[ 0 ] ), pid,
                         watchToken );
        const auto token = OpenSemaphoreW( SYNCHRONIZE, FALSE, tokenName );
        if ( watchedProcess == nullptr || token == nullptr
             || WaitForSingleObject( watchedProcess, watchBoundMs ) != WAIT_TIMEOUT
             || WaitForSingleObject( token, 0 ) != WAIT_OBJECT_0 ) {
            ExitProcess( 0 ); // nothing to do: the attempts returned, or the process ended
        }
        watchState = WatchOwns;
    }
    helperStage( StageOpen );
    const auto process = OpenProcess( PROCESS_CREATE_PROCESS | PROCESS_QUERY_INFORMATION
                                          | PROCESS_VM_READ | PROCESS_DUP_HANDLE,
                                      FALSE, pid );
    if ( process == nullptr ) {
        return failed( 3, GetLastError() );
    }
    // Shared for deletion: a crashed process that ends this helper removes an unfinished dump.
    const auto file = CreateFileW( helperDumpPath, GENERIC_WRITE, FILE_SHARE_DELETE, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr );
    if ( file == INVALID_HANDLE_VALUE ) {
        const auto why = GetLastError();
        CloseHandle( process );
        return failed( 4, why );
    }
    // The crashed thread's exception, read from the target (a snapshot's clone holds it at the
    // same address).
    MINIDUMP_EXCEPTION_INFORMATION exception{
        crashedThread, reinterpret_cast<PEXCEPTION_POINTERS>( exceptionPointers ), TRUE };
    auto* exceptionInfo = crash && exceptionPointers != 0 ? &exception : nullptr;
    // Dump a snapshot (a copy-on-write clone of its memory): the running CILogg is paused only for
    // the snapshot, not for the whole dump, so its own timeout keeps working.
    HPSS snapshot = nullptr;
    constexpr auto SnapshotFlags = static_cast<PSS_CAPTURE_FLAGS>(
        PSS_CAPTURE_VA_CLONE | PSS_CAPTURE_HANDLES | PSS_CAPTURE_HANDLE_NAME_INFORMATION
        | PSS_CAPTURE_HANDLE_BASIC_INFORMATION | PSS_CAPTURE_HANDLE_TYPE_SPECIFIC_INFORMATION
        | PSS_CAPTURE_HANDLE_TRACE | PSS_CAPTURE_THREADS | PSS_CAPTURE_THREAD_CONTEXT
        | PSS_CAPTURE_THREAD_CONTEXT_EXTENDED | PSS_CREATE_BREAKAWAY | PSS_CREATE_BREAKAWAY_OPTIONAL
        | PSS_CREATE_USE_VM_ALLOCATIONS | PSS_CREATE_RELEASE_SECTION );
    BOOL written = FALSE;
    DWORD why = 0;
    helperStage( StageCapture );
    if ( PssCaptureSnapshot( process, SnapshotFlags, CONTEXT_ALL, &snapshot ) == ERROR_SUCCESS ) {
        MINIDUMP_CALLBACK_INFORMATION callback{ snapshotCallback, nullptr };
        helperStage( StageDump );
        written = MiniDumpWriteDump( reinterpret_cast<HANDLE>( snapshot ), pid, file,
                                     full ? FullDump : SmallDump, exceptionInfo, nullptr,
                                     &callback );
        why = written ? 0 : GetLastError();
        CloseHandle( file );
        helperDumpWritten = written != FALSE;
        helperStage( StageFree );
        PssFreeSnapshot( GetCurrentProcess(), snapshot );
        std::fputs( "dumped: snapshot\n", stdout ); // tests check the snapshot path is taken
    }
    else {
        // No snapshot (an old Windows, say): dump the process itself; the watchdog still holds.
        std::fputs( "dumped: process\n", stdout );
        helperStage( StageDump );
        written = MiniDumpWriteDump( process, pid, file, full ? FullDump : SmallDump,
                                     exceptionInfo, nullptr, nullptr );
        why = written ? 0 : GetLastError();
        CloseHandle( file );
        helperDumpWritten = written != FALSE;
    }
    CloseHandle( process );
    if ( !written ) {
        DeleteFileW( helperDumpPath );
        return failed( 5, why );
    }
    if ( watch ) {
        if ( finishWatch() ) {
            publishWatcherDump(); // #310
        }
        waitWhileOtherThreadFinishesWatch(); // the watchdog publishes this dump, then exits
    }
    return 0;
}

void enableThrowSiteCapture()
{
    static std::atomic_bool added{ false };
    if ( !added.exchange( true ) ) {
        AddVectoredExceptionHandler( 0, onFirstChance ); // last: after any debugger hook
    }
}

const ThrowSite& throwSite()
{
    return windowsThrow;
}

} // namespace cilogg::diagnostics::detail

// #317: a TLS callback runs on every thread the process starts (DLL_THREAD_ATTACH), on that thread,
// before its own code. Once the handlers are installed it keeps the overflow handler's stack there
// too, as installPlatformHandlers does on the installing thread. A thread started before then keeps
// the default. The flag is set only by installPlatformHandlers, so the minidump helper process
// (runDumpHelper returns before install) never sets a guarantee.
// It runs under the loader lock: only kernel32 calls, no CRT, Qt, logging or heap. Nothing on
// DLL_PROCESS_ATTACH, which an exe's TLS callback gets before the CRT is initialized.
// The callback lives in the static crash_handler library, so the /INCLUDE lines below keep the
// linker from dropping it, and the CRT's TLS directory (_tls_used) with it.
namespace {
// A thread keeps the guarantee only when its stack reserve is at least this many times it: the
// guarantee is committed from the reserve, and a small thread would be left almost no stack.
constexpr ULONG_PTR GuaranteeReserveFactor = 4;

void NTAPI keepOverflowStackOnNewThread( PVOID, DWORD reason, PVOID )
{
    using cilogg::diagnostics::detail::OverflowStackGuarantee;
    if ( reason != DLL_THREAD_ATTACH
         || InterlockedCompareExchange( &cilogg::diagnostics::detail::guaranteeNewThreads, 0, 0 )
                == 0 ) {
        return;
    }
    ULONG_PTR low = 0;
    ULONG_PTR high = 0;
    GetCurrentThreadStackLimits( &low, &high );
    if ( high - low < GuaranteeReserveFactor * OverflowStackGuarantee ) {
        return;
    }
    ULONG guarantee = OverflowStackGuarantee;
    SetThreadStackGuarantee( &guarantee );
}
} // namespace

#ifdef _MSC_VER
// .CRT$XLB..XLY hold TLS callbacks; the CRT's own sit in .CRT$XLA/.CRT$XLZ around them. extern "C"
// and extern const: a named, unmangled symbol the /INCLUDE below can keep.
#pragma const_seg( ".CRT$XLC" )
extern "C" {
extern const PIMAGE_TLS_CALLBACK ciloggOverflowStackTlsCallback;
const PIMAGE_TLS_CALLBACK ciloggOverflowStackTlsCallback = keepOverflowStackOnNewThread;
}
#pragma const_seg()
#if defined( _M_IX86 )
#pragma comment( linker, "/INCLUDE:__tls_used" )
#pragma comment( linker, "/INCLUDE:_ciloggOverflowStackTlsCallback" )
#else
#pragma comment( linker, "/INCLUDE:_tls_used" )
#pragma comment( linker, "/INCLUDE:ciloggOverflowStackTlsCallback" )
#endif
#endif
