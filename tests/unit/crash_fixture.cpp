// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// R06b test fixture: installs CILogg's crash handlers with <folder> and crashes as <mode> asks:
// segv; thread (segv on a worker thread); throw (an uncaught exception); thread-throw (the same on
// a worker thread); noexcept (an exception out of a noexcept function); thread-noexcept (the same
// on a worker thread); overflow (a stack overflow); thread-overflow (the same on a worker
// thread); abort; guarantee and thread-guarantee print the overflow stack guarantee of the main or
// a worker thread. crashdumps_test.cpp checks the crash
// record (and minidump) it leaves. It is also the tests' minidump helper (runDumpHelper).

#include "crashdumps.h"

#include <QCoreApplication>
#include <QStringList>

#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace {
// Volatile, so the compiler cannot turn the write into a trap of its own.
int* volatile nullPointer = nullptr;
// Never reached: keeps the recursion below from looking infinite to the compiler.
volatile int recursionLimit = -1;

[[noreturn]] void throwUncaught()
{
    throw std::runtime_error( "fixture boom" );
}

// An exception that leaves a noexcept function calls std::terminate directly, on every platform.
void throwThroughNoexcept() noexcept
{
    throwUncaught();
}

// Recurses until the stack runs out; the frame holds a buffer so that happens soon.
int recurse( int depth )
{
    volatile char frame[ 4096 ];
    frame[ 0 ] = static_cast<char>( depth );
    if ( depth == recursionLimit ) {
        return frame[ 0 ];
    }
    return recurse( depth + 1 ) + frame[ 0 ];
}
} // namespace

int main( int argc, char** argv )
{
    // Also the minidump helper of the tests (CILogg itself is that helper in the app).
    if ( const auto code = cilogg::diagnostics::CrashDumps::runDumpHelper( argc, argv );
         code >= 0 ) {
        return code;
    }
    QCoreApplication app( argc, argv );
    // Qt's arguments: the folder may hold any character (the user's temporary folder).
    const auto arguments = QCoreApplication::arguments();
    if ( arguments.size() < 3 ) {
        return 2;
    }
#ifdef _WIN32
    // No Windows Error Reporting or abort() message box: the test runs unattended.
    SetErrorMode( SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX );
    _set_abort_behavior( 0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT );
#else
    // No core dump (a core_pattern pipe to apport or systemd-coredump could also stall the test).
    rlimit noCore{};
    setrlimit( RLIMIT_CORE, &noCore );
#endif
    cilogg::diagnostics::installThrowSiteCapture();
    if ( !cilogg::diagnostics::CrashDumps::install( arguments.at( 1 ) ) ) {
        return 3;
    }
    const auto& mode = arguments.at( 2 );
    // #315: the stack this thread keeps for a stack overflow's handler, printed; no crash.
    if ( mode == QLatin1String( "guarantee" ) ) {
        std::printf( "guarantee=%lu\n", cilogg::diagnostics::CrashDumps::overflowStackGuarantee() );
        std::fflush( stdout );
        return 0;
    }
    // #317: the same on a thread started after the handlers are installed.
    if ( mode == QLatin1String( "thread-guarantee" ) ) {
        unsigned long guarantee = 0;
        std::thread( [ &guarantee ] {
            guarantee = cilogg::diagnostics::CrashDumps::overflowStackGuarantee();
        } ).join();
        std::printf( "guarantee=%lu\n", guarantee );
        std::fflush( stdout );
        return 0;
    }
#ifdef __linux__
    // #328: the address space (VmSize, KiB) before and after many threads started and ended one
    // after another; each thread's alternate stack is given back when it ends.
    if ( mode == QLatin1String( "thread-release" ) ) {
        const auto vmSizeKiB = [] {
            unsigned long size = 0;
            if ( auto* status = std::fopen( "/proc/self/status", "r" ) ) {
                char line[ 256 ] = {};
                while ( std::fgets( line, sizeof( line ), status ) != nullptr ) {
                    if ( std::sscanf( line, "VmSize: %lu", &size ) == 1 ) {
                        break;
                    }
                }
                std::fclose( status );
            }
            return size;
        };
        std::thread( [] {} ).join(); // the first thread's own stack, cached for the others
        const auto before = vmSizeKiB();
        for ( int index = 0; index < 500; ++index ) {
            std::thread( [] {} ).join();
        }
        std::printf( "vmsize=%lu %lu\n", before, vmSizeKiB() );
        std::fflush( stdout );
        return 0;
    }
#endif
    if ( mode == QLatin1String( "segv" ) ) {
        *nullPointer = 1;
    }
    else if ( mode == QLatin1String( "thread" ) ) {
        std::thread( [] { *nullPointer = 1; } ).join();
    }
    else if ( mode == QLatin1String( "throw" ) ) {
        throwUncaught();
    }
    else if ( mode == QLatin1String( "thread-throw" ) ) {
        std::thread( [] { throwUncaught(); } ).join();
    }
    else if ( mode == QLatin1String( "noexcept" ) ) {
        throwThroughNoexcept();
    }
    else if ( mode == QLatin1String( "thread-noexcept" ) ) {
        std::thread( [] { throwThroughNoexcept(); } ).join();
    }
    else if ( mode == QLatin1String( "overflow" ) ) {
        return recurse( 0 );
    }
    else if ( mode == QLatin1String( "thread-overflow" ) ) {
        int result = 0;
        std::thread( [ &result ] { result = recurse( 0 ); } ).join();
        return result;
    }
    else if ( mode == QLatin1String( "abort" ) ) {
        std::abort();
    }
    return 4;
}
