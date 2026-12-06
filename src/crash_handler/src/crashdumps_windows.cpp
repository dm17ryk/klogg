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

// #304: the snapshot attempt runs on a thread of its own, bounded, so that a call that never
// returns (seen once on Windows CI) still leaves the record and lets the process end. Where it
// is (DumpStage), for the record when it does not return in time.
enum DumpStage : int { StageOpen = 1, StageCapture, StageDump, StageFree, StageDone };
std::atomic_int snapshotStage{ 0 };
// Set as soon as the snapshot's dump is written and closed, before the snapshot is freed: a
// stall in freeing it keeps the dump (review of #307).
std::atomic_bool snapshotDumpWritten{ false };
// When the crashed thread started to wait for crashThread (CrashWaitMs from then): the snapshot's
// bound ends before that wait does, so the result is recorded (review of #307).
std::atomic<ULONGLONG> crashWaitStarted{ 0 };
constexpr DWORD RecordMarginMs = 5000;
constexpr DWORD SnapshotAttemptMs = 60 * 1000;          // a small dump of a snapshot: seconds
constexpr DWORD FullSnapshotAttemptMs = 4 * 60 * 1000;  // a full one: minutes, within CrashWaitMs
// Test hooks (read when the handlers are installed): CILOGG_TEST_MINIDUMP_STALL names a stage
// ("capture", "dump" or "free") where the snapshot attempt blocks for good; CILOGG_TEST_MINIDUMP_ATTEMPT_MS
// shortens its bound.
int stalledStage = 0;
DWORD attemptBoundMs = 0;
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
    case StageDone:
        return "done";
    default:
        return "start";
    }
}
void enterStage( int stage )
{
    snapshotStage = stage;
    if ( stage == stalledStage ) {
        Sleep( INFINITE );
    }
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

// Writes the crash dump to `path`, of this process itself or (`snapshot`) of a PSS snapshot of it,
// whose threads and memory stand still while DbgHelp reads them. On failure `error` is why:
// GetLastError() of the call that failed (MiniDumpWriteDump gives an HRESULT).
bool writeMinidumpFile( const wchar_t* path, EXCEPTION_POINTERS* info, DWORD threadId, bool full,
                        bool snapshot, DWORD* error )
{
    *error = 0;
    if ( forcedDumpFailures > 0 ) {
        --forcedDumpFailures;
        *error = ForcedDumpError;
        return false;
    }
    if ( snapshot ) {
        enterStage( StageOpen );
    }
    // Shared for deletion (#304): a snapshot attempt that does not return in time still holds it,
    // and its partial dump is deleted when the process ends.
    auto file = CreateFileW( path, GENERIC_WRITE, FILE_SHARE_DELETE, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr );
    if ( file == INVALID_HANDLE_VALUE ) {
        *error = GetLastError();
        return false;
    }
    MINIDUMP_EXCEPTION_INFORMATION exception{ threadId, info, FALSE };
    BOOL written = FALSE;
    if ( snapshot ) {
        // The snapshot's threads include the crashing one, waiting for this thread; its memory
        // (a clone) holds the exception pointers at the same addresses. The flags of the minidump
        // helper (runDumpHelper), which Windows CI runs: the clone breaks away from the job when
        // the job allows it (PSS_CREATE_BREAKAWAY_OPTIONAL is only valid with
        // PSS_CREATE_BREAKAWAY; alone, PssCaptureSnapshot refuses it with ERROR_INVALID_PARAMETER).
        constexpr auto SnapshotFlags = static_cast<PSS_CAPTURE_FLAGS>(
            PSS_CAPTURE_VA_CLONE | PSS_CAPTURE_HANDLES | PSS_CAPTURE_THREADS
            | PSS_CAPTURE_THREAD_CONTEXT | PSS_CREATE_BREAKAWAY | PSS_CREATE_BREAKAWAY_OPTIONAL
            | PSS_CREATE_USE_VM_ALLOCATIONS | PSS_CREATE_RELEASE_SECTION );
        HPSS handle = nullptr;
        enterStage( StageCapture );
        const auto captured
            = PssCaptureSnapshot( GetCurrentProcess(), SnapshotFlags, CONTEXT_ALL, &handle );
        if ( captured != ERROR_SUCCESS ) {
            *error = captured;
        }
        else {
            MINIDUMP_CALLBACK_INFORMATION callback{ snapshotCallback, nullptr };
            // The exception pointers are read from the snapshot's memory, where they are at the
            // same addresses.
            MINIDUMP_EXCEPTION_INFORMATION cloned{ threadId, info, TRUE };
            enterStage( StageDump );
            written = MiniDumpWriteDump( reinterpret_cast<HANDLE>( handle ),
                                         GetCurrentProcessId(), file, full ? FullDump : SmallDump,
                                         info != nullptr ? &cloned : nullptr, nullptr,
                                         &callback );
            if ( !written ) {
                *error = GetLastError();
            }
            else {
                // Complete before the snapshot is freed: closed, and said so.
                CloseHandle( file );
                file = INVALID_HANDLE_VALUE;
                snapshotDumpWritten = true;
            }
            enterStage( StageFree );
            PssFreeSnapshot( GetCurrentProcess(), handle );
        }
    }
    else {
        written = MiniDumpWriteDump( GetCurrentProcess(), GetCurrentProcessId(), file,
                                     full ? FullDump : SmallDump,
                                     info != nullptr ? &exception : nullptr, nullptr, nullptr );
        if ( !written ) {
            *error = GetLastError();
        }
    }
    if ( file != INVALID_HANDLE_VALUE ) {
        CloseHandle( file );
    }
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

// #304: the snapshot attempt's own thread and what it found.
struct SnapshotAttempt {
    bool full = false;
    DWORD error = 0;
    std::atomic_bool written{ false };
};
SnapshotAttempt snapshotAttempt;
DWORD WINAPI snapshotThread( void* )
{
    DWORD error = 0;
    const bool written = writeMinidumpFile( dumpPath, crashJob.info, crashJob.threadId,
                                            snapshotAttempt.full, true, &error );
    snapshotAttempt.error = error;
    snapshotAttempt.written = written;
    // Last: the result above is published (review of #307).
    snapshotStage = StageDone;
    return 0;
}
// The snapshot attempt, bounded: false with `error` WAIT_TIMEOUT and `timedOutStage` the stage it
// was in when it did not return in time. The partial dump goes when the process ends.
bool writeSnapshotBounded( bool full, DWORD* error, int* timedOutStage )
{
    snapshotAttempt.full = full;
    snapshotAttempt.error = 0;
    snapshotAttempt.written = false;
    snapshotStage = 0;
    snapshotDumpWritten = false;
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
    const auto thread = CreateThread( nullptr, 256 * 1024, snapshotThread, nullptr, 0, nullptr );
    if ( thread == nullptr ) {
        // No thread to bound it: no snapshot, rather than an attempt that could block for good.
        *error = GetLastError();
        return false;
    }
    // While PssCaptureSnapshot freezes the process this thread is frozen too, so the bound covers
    // what follows the freeze (the dump, freeing the snapshot); the record already says the
    // snapshot started (crashThread), whatever happens. In-process, no thread could do better: the
    // freeze takes them all.
    const auto waited = WaitForSingleObject( thread, bound );
    CloseHandle( thread );
    const int stage = snapshotStage.load();
    if ( waited == WAIT_OBJECT_0 || stage == StageDone ) {
        // Ended (StageDone: its result is published, it was only returning).
        *error = snapshotAttempt.error;
        return snapshotAttempt.written.load();
    }
    if ( snapshotDumpWritten.load() ) {
        // Only freeing the snapshot did not end in time: the dump is complete.
        *error = 0;
        return true;
    }
    // A dump that completes in the microseconds between the bound and this delete is lost; the
    // record still says the snapshot timed out in its dump, which is close to what happened.
    *error = WAIT_TIMEOUT;
    *timedOutStage = qMax( 1, stage );
    DeleteFileW( dumpPath );
    return false;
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

    const auto file = CreateFileW( recordPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                   CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr );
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
    while ( locked && !written && attempts < DumpAttempts ) {
        if ( attempts == 1 ) {
            Sleep( 100 );
        }
        const auto started = GetTickCount64();
        if ( attempts < DumpAttempts - 1 ) {
            written = writeMinidumpFile( dumpPath, job.info, job.threadId, full, false,
                                         &errors[ attempts ] );
        }
        else {
            // #304: said before the snapshot, so a record whose process never got further shows it.
            if ( file != INVALID_HANDLE_VALUE ) {
                writeAll( file, "dump snapshot: started\n" );
                FlushFileBuffers( file );
            }
            written = writeSnapshotBounded( full, &errors[ attempts ], &timedOutStage );
        }
        times[ attempts ] = GetTickCount64() - started;
        ++attempts;
    }
    // A snapshot attempt that did not return may still be inside DbgHelp: the lock stays taken.
    if ( locked && timedOutStage == 0 ) {
        ReleaseSRWLockExclusive( &dbghelpLock );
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
    // #304: tests make the snapshot attempt stall, to check its bound.
    if ( const auto* stall = std::getenv( "CILOGG_TEST_MINIDUMP_STALL" ) ) {
        stalledStage = std::strcmp( stall, "capture" ) == 0 ? StageCapture
                       : std::strcmp( stall, "dump" ) == 0  ? StageDump
                       : std::strcmp( stall, "free" ) == 0  ? StageFree
                                                            : 0;
    }
    if ( const auto* bound = std::getenv( "CILOGG_TEST_MINIDUMP_ATTEMPT_MS" ) ) {
        attemptBoundMs = static_cast<DWORD>( std::strtoul( bound, nullptr, 10 ) );
    }
    // #315: a stack overflow runs the filter on what is left of the thread's stack, about 15 KB on
    // a machine without AVX-512 and less with it (each saved CONTEXT carries the larger XSAVE
    // area). Capturing the frames and starting the helper thread then overflowed again on a Windows
    // CI runner, which ends the process at once: no record. A guarantee keeps this much stack for
    // the overflow's handler on the thread that installs the handlers (the main thread).
    ULONG guarantee = OverflowStackGuarantee;
    SetThreadStackGuarantee( &guarantee );
    SetUnhandledExceptionFilter( onUnhandledException );
    std::signal( SIGABRT, onAbortSignal );
    _set_purecall_handler( onPureCall );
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
constexpr DWORD HelperWatchdogMs = 25 * 1000; // below the caller's 30 s wait

DWORD WINAPI helperWatchdog( void* )
{
    Sleep( HelperWatchdogMs );
    if ( helperDumpPath != nullptr ) {
        DeleteFileW( helperDumpPath ); // fails while the file is open; the caller removes it then
    }
    ExitProcess( 6 );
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
    // Never outlive the caller's wait: whatever stalls the dump, end before it gives up.
    if ( const auto watchdog = CreateThread( nullptr, 0, helperWatchdog, nullptr, 0, nullptr ) ) {
        CloseHandle( watchdog );
    }
    const auto process = OpenProcess( PROCESS_CREATE_PROCESS | PROCESS_QUERY_INFORMATION
                                          | PROCESS_VM_READ | PROCESS_DUP_HANDLE,
                                      FALSE, pid );
    if ( process == nullptr ) {
        return 3;
    }
    const auto file = CreateFileW( helperDumpPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr );
    if ( file == INVALID_HANDLE_VALUE ) {
        CloseHandle( process );
        return 4;
    }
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
    if ( PssCaptureSnapshot( process, SnapshotFlags, CONTEXT_ALL, &snapshot ) == ERROR_SUCCESS ) {
        MINIDUMP_CALLBACK_INFORMATION callback{ snapshotCallback, nullptr };
        written = MiniDumpWriteDump( reinterpret_cast<HANDLE>( snapshot ), pid, file,
                                     full ? FullDump : SmallDump, nullptr, nullptr, &callback );
        PssFreeSnapshot( GetCurrentProcess(), snapshot );
        std::fputs( "dumped: snapshot\n", stdout ); // tests check the snapshot path is taken
    }
    else {
        // No snapshot (an old Windows, say): dump the process itself; the watchdog still holds.
        std::fputs( "dumped: process\n", stdout );
        written = MiniDumpWriteDump( process, pid, file, full ? FullDump : SmallDump, nullptr,
                                     nullptr, nullptr );
    }
    CloseHandle( file );
    CloseHandle( process );
    if ( !written ) {
        DeleteFileW( helperDumpPath );
        return 5;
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
