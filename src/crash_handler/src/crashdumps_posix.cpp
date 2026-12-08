// Copyright (C) 2026 CILogg contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// R06b on Linux and macOS: fatal signals write a crash record with the stack (no minidump; a core
// dump when the system keeps one). Throw sites come from throwsite_posix.cpp.

#if !defined( _WIN32 )

#include "crashdumps_platform.h"

#include <QFile>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>

#include <time.h>

#include <cxxabi.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#if defined( __APPLE__ )
#include <pthread/introspection.h>
#endif

// #328: Linux starts every thread through pthread_create below; sanitizers interpose it themselves.
#if defined( __has_feature )
#if __has_feature( address_sanitizer ) || __has_feature( thread_sanitizer )                       \
    || __has_feature( memory_sanitizer )
#define CILOGG_SANITIZED_THREADS 1
#endif
#endif
#if defined( __SANITIZE_ADDRESS__ ) || defined( __SANITIZE_THREAD__ )
#define CILOGG_SANITIZED_THREADS 1
#endif
// glibc only: its C++ declaration (noexcept) is the one the definition below matches.
#if defined( __linux__ ) && defined( __GLIBC__ ) && !defined( CILOGG_SANITIZED_THREADS )
#define CILOGG_HOOK_PTHREAD_CREATE 1
#endif

namespace cilogg::diagnostics::detail {
namespace {

char nativeFolder[ PathCapacity ] = {};
char lastRecord[ PathCapacity ] = {};
constexpr size_t AlternateStackBytes = 64 * 1024;
alignas( 16 ) char alternateStack[ AlternateStackBytes ];

// #328: sigaltstack is per thread, so each thread started after install() gets its own alternate
// stack, mapped below a guard page, and a stack overflow there still reaches the handler. The
// pthread key's destructor gives it back when the thread ends.
std::atomic_bool alternateStacksForNewThreads{ false };
pthread_key_t alternateStackKey{};
size_t threadStackBytes = AlternateStackBytes; // set by install(), before the flag
size_t pageBytes = 4096;

void releaseThreadAlternateStack( void* mapping )
{
    stack_t current{};
    if ( sigaltstack( nullptr, &current ) == 0
         && current.ss_sp == static_cast<char*>( mapping ) + pageBytes ) {
        stack_t off{};
        off.ss_flags = SS_DISABLE;
        sigaltstack( &off, nullptr );
    }
    munmap( mapping, pageBytes + threadStackBytes );
}

[[maybe_unused]] void giveThreadAlternateStack()
{
    if ( !alternateStacksForNewThreads.load( std::memory_order_acquire ) ) {
        return;
    }
    stack_t current{};
    if ( sigaltstack( nullptr, &current ) == 0 && ( current.ss_flags & SS_DISABLE ) == 0 ) {
        return; // the thread has one already
    }
    void* mapping = mmap( nullptr, pageBytes + threadStackBytes, PROT_READ | PROT_WRITE,
                          MAP_PRIVATE | MAP_ANON, -1, 0 );
    if ( mapping == MAP_FAILED ) {
        return;
    }
    // A handler that overruns its stack faults on the guard page, not in the next mapping.
    mprotect( mapping, pageBytes, PROT_NONE );
    stack_t stack{};
    stack.ss_sp = static_cast<char*>( mapping ) + pageBytes;
    stack.ss_size = threadStackBytes;
    if ( sigaltstack( &stack, nullptr ) != 0
         || pthread_setspecific( alternateStackKey, mapping ) != 0 ) {
        stack_t off{};
        off.ss_flags = SS_DISABLE;
        sigaltstack( &off, nullptr );
        munmap( mapping, pageBytes + threadStackBytes );
    }
}

#if defined( __APPLE__ )
// #328: on macOS a hook the system calls on each new thread, before its start routine.
// Atomic: a thread may start while install() is still storing it.
std::atomic<pthread_introspection_hook_t> previousThreadHook{ nullptr };

void onThreadEvent( unsigned int event, pthread_t thread, void* address, size_t size )
{
    if ( event == PTHREAD_INTROSPECTION_THREAD_START ) {
        giveThreadAlternateStack();
    }
    if ( const auto previous = previousThreadHook.load() ) {
        previous( event, thread, address, size );
    }
}
#endif

#if defined( CILOGG_HOOK_PTHREAD_CREATE )
struct ThreadStart {
    void* ( *routine )( void* );
    void* argument;
};

void* startWithAlternateStack( void* raw )
{
    const auto start = *static_cast<ThreadStart*>( raw );
    std::free( raw );
    giveThreadAlternateStack();
    return start.routine( start.argument );
}
#endif
std::atomic_bool crashDone{ false };
constexpr int CrashWaitSteps = 300; // 100 ms each

void writeAll( int file, const char* text )
{
    auto length = std::strlen( text );
    while ( length > 0 ) {
        const auto written = ::write( file, text, length );
        if ( written <= 0 ) {
            return;
        }
        text += written;
        length -= static_cast<size_t>( written );
    }
}

const char* signalName( int number )
{
    switch ( number ) {
    case SIGSEGV:
        return "segmentation fault (SIGSEGV)";
    case SIGBUS:
        return "bus error (SIGBUS)";
    case SIGFPE:
        return "arithmetic error (SIGFPE)";
    case SIGILL:
        return "illegal instruction (SIGILL)";
    case SIGABRT:
        return "abort (SIGABRT)";
    default:
        return "fatal signal";
    }
}

// A thread that crashes while another one writes the record waits for it (bounded), so the
// process does not end half-way through the record. nanosleep is async-signal-safe.
void waitForOtherCrash()
{
    const timespec step{ 0, 100 * 1000 * 1000 };
    for ( int waited = 0; !crashDone.load() && waited < CrashWaitSteps; ++waited ) {
        nanosleep( &step, nullptr );
    }
}

void writeRecord( const char* reason, const void* address, bool inSignalHandler );

void writeCrash( const char* reason, const void* address, bool inSignalHandler )
{
    if ( crashing.exchange( true ) ) {
        waitForOtherCrash();
        return;
    }
    if ( folderReady.load() ) {
        writeRecord( reason, address, inSignalHandler );
    }
    crashDone = true;
}

void writeRecord( const char* reason, const void* address, bool inSignalHandler )
{
    char recordPath[ PathCapacity ] = {};
    append( recordPath, PathCapacity, nativeFolder );
    append( recordPath, PathCapacity, "/crash-" );
    appendStamp( recordPath, PathCapacity );
    append( recordPath, PathCapacity, "-" );
    appendNumber( recordPath, PathCapacity, static_cast<unsigned long long>( getpid() ) );
    append( recordPath, PathCapacity, ".txt" );
    const auto file = ::open( recordPath, O_WRONLY | O_CREAT | O_TRUNC, 0600 );
    if ( file < 0 ) {
        return;
    }
    char text[ 2048 ] = "CILogg crash\nreason: ";
    append( text, sizeof( text ), reason );
    append( text, sizeof( text ), "\ntime: " );
    appendStamp( text, sizeof( text ) );
    append( text, sizeof( text ), " UTC\n" );
    append( text, sizeof( text ), header );
    append( text, sizeof( text ), "pid: " );
    appendNumber( text, sizeof( text ), static_cast<unsigned long long>( getpid() ) );
    if ( address != nullptr ) {
        append( text, sizeof( text ), "\naddress: 0x" );
        appendNumber( text, sizeof( text ), reinterpret_cast<unsigned long long>( address ), 16 );
    }
    rlimit core{};
    append( text, sizeof( text ), "\ncore dump limit: " );
    if ( getrlimit( RLIMIT_CORE, &core ) == 0 ) {
        if ( core.rlim_cur == RLIM_INFINITY ) {
            append( text, sizeof( text ), "unlimited" );
        }
        else {
            appendNumber( text, sizeof( text ), static_cast<unsigned long long>( core.rlim_cur ) );
        }
    }
    append( text, sizeof( text ), "\ndump: none\nstack:\n" );
    writeAll( file, text );
    void* frames[ CrashFrames ] = {};
    const auto count = backtrace( frames, CrashFrames );
    backtrace_symbols_fd( frames, count, file );
#if defined( __APPLE__ )
    // macOS allocates a thread's thread_local block on first use: not inside a signal handler.
    const bool readThrowSite = !inSignalHandler;
#else
    static_cast<void>( inSignalHandler );
    const bool readThrowSite = true;
#endif
    if ( readThrowSite ) {
        const auto& thrown = throwSite();
        if ( thrown.count > 1 ) {
            writeAll( file, "last C++ throw on this thread:\n" );
            backtrace_symbols_fd( thrown.frames + 1, thrown.count - 1, file );
        }
    }
    ::close( file );
    lastRecord[ 0 ] = 0;
    append( lastRecord, PathCapacity, recordPath );
}

void onFatalSignal( int number, siginfo_t* info, void* )
{
    writeCrash( signalName( number ), info != nullptr ? info->si_addr : nullptr, true );
    // SA_RESETHAND restored the default action: end the process as the system would have.
    ::raise( number );
}

// "module(function+0x12) [0x...]" with the C++ name demangled.
QString demangledFrame( const char* raw )
{
    auto frame = QString::fromLocal8Bit( raw );
    const auto open = frame.indexOf( QLatin1Char( '(' ) );
    const auto plus = frame.indexOf( QLatin1Char( '+' ), open + 1 );
    if ( open < 0 || plus <= open + 1 ) {
        return frame;
    }
    const auto mangled = frame.mid( open + 1, plus - open - 1 ).toLocal8Bit();
    int status = 0;
    char* name = abi::__cxa_demangle( mangled.constData(), nullptr, nullptr, &status );
    if ( status == 0 && name != nullptr ) {
        frame.replace( open + 1, plus - open - 1, QString::fromLocal8Bit( name ) );
    }
    std::free( name );
    return frame;
}

// #328: the kill switch of the worker threads' alternate stacks, read once by install().
bool threadAlternateStacksSwitchedOff()
{
    const char* value = std::getenv( "CILOGG_NO_THREAD_ALTSTACK" );
    return value != nullptr && value[ 0 ] != '\0' && std::strcmp( value, "0" ) != 0;
}

} // namespace

void installPlatformHandlers()
{
    stack_t stack{};
    stack.ss_sp = alternateStack;
    stack.ss_size = sizeof( alternateStack );
    // A stack overflow of this thread (the main thread) still reaches the handler.
    sigaltstack( &stack, nullptr );
    // #328: so does one of a thread started from now on: a worker thread's (QThreadPool, the
    // log-data and filter workers, std::thread) is the likelier one, with deep recursion in a regex
    // or a parser. Threads started before this keep none. CILOGG_NO_THREAD_ALTSTACK (set, not
    // empty or 0) turns this off: the pthread_create hook then only passes the call on.
    if ( !alternateStacksForNewThreads.load() && !threadAlternateStacksSwitchedOff()
         && pthread_key_create( &alternateStackKey, releaseThreadAlternateStack ) == 0 ) {
        if ( const auto page = sysconf( _SC_PAGESIZE ); page > 0 ) {
            pageBytes = static_cast<size_t>( page );
        }
        threadStackBytes = AlternateStackBytes;
#if defined( _SC_MINSIGSTKSZ )
        // A signal frame is larger on machines with wide vector registers (AVX-512, AMX).
        if ( const auto minimum = sysconf( _SC_MINSIGSTKSZ );
             minimum > 0 && static_cast<size_t>( minimum ) * 4 > threadStackBytes ) {
            threadStackBytes = static_cast<size_t>( minimum ) * 4;
        }
#endif
        threadStackBytes = ( threadStackBytes + pageBytes - 1 ) / pageBytes * pageBytes;
#if defined( __APPLE__ )
        previousThreadHook = pthread_introspection_hook_install( onThreadEvent );
#endif
        alternateStacksForNewThreads.store( true, std::memory_order_release );
    }
    // backtrace() loads its unwinder on first use: do that now, not inside a crash.
    void* frames[ 1 ];
    backtrace( frames, 1 );
    struct sigaction action{};
    action.sa_sigaction = onFatalSignal;
    // glibc's SA_RESETHAND is 0x80000000 (unsigned); sa_flags is an int.
    action.sa_flags = static_cast<decltype( action.sa_flags )>(
        static_cast<unsigned>( SA_SIGINFO ) | static_cast<unsigned>( SA_ONSTACK )
        | static_cast<unsigned>( SA_RESETHAND ) );
    sigemptyset( &action.sa_mask );
    for ( const auto number : { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT } ) {
        sigaction( number, &action, nullptr );
    }
}

void writeCrashNow( const char* reason )
{
    writeCrash( reason, nullptr, false );
}

void freezeThrowSite()
{
    // Nothing to do: std::rethrow_exception does not go through __cxa_throw, so the site stays.
}

void resetCrashStateForTest()
{
    crashing = false;
    crashDone = false;
}

QString lastRecordPath()
{
    return QFile::decodeName( lastRecord );
}

void setNativeFolder( const QString& folder )
{
    const auto native = QFile::encodeName( folder );
    nativeFolder[ 0 ] = 0;
    append( nativeFolder, PathCapacity, native.constData() );
}

QStringList formatThrowFrames( const ThrowSite& site )
{
    QStringList frames;
    if ( site.count <= 1 ) {
        return frames;
    }
    // Frame 0 is __cxa_throw itself.
    char** symbols = backtrace_symbols( site.frames + 1, site.count - 1 );
    if ( symbols == nullptr ) {
        return frames;
    }
    for ( int index = 0; index < site.count - 1; ++index ) {
        frames.push_back( withoutModuleFolders( demangledFrame( symbols[ index ] ) ) );
    }
    std::free( symbols );
    return frames;
}

int runDumpHelper( int, char** )
{
    return -1; // no minidumps on Linux and macOS
}

bool processAlive( long long pid )
{
    return pid > 0 && ( ::kill( static_cast<pid_t>( pid ), 0 ) == 0 || errno == EPERM );
}

unsigned long overflowStackGuarantee()
{
    // The signal handlers run on the thread's alternate stack: its size, 0 when it has none.
    stack_t current{};
    if ( sigaltstack( nullptr, &current ) != 0 || ( current.ss_flags & SS_DISABLE ) != 0 ) {
        return 0;
    }
    return static_cast<unsigned long>( current.ss_size );
}

void setNativeDumpHelper( const QString& )
{
}

} // namespace cilogg::diagnostics::detail

#if defined( CILOGG_HOOK_PTHREAD_CREATE )
// #328: Linux has no hook that runs on every new thread, so the executable defines pthread_create.
// ELF symbol interposition makes this definition the one Qt (QThread, QThreadPool), libstdc++
// (std::thread) and every other library call; it starts the thread through the real one
// (RTLD_NEXT), on a trampoline that gives it its alternate stack first. Before install() it only
// passes the call on. glibc declares pthread_create noexcept in C++.
extern "C" int pthread_create( pthread_t* thread, const pthread_attr_t* attributes,
                               void* ( *routine )( void* ), void* argument ) noexcept
{
    using Create = int ( * )( pthread_t*, const pthread_attr_t*, void* ( * )( void* ), void* );
    static const Create real = [] {
        Create found = nullptr;
        void* symbol = dlsym( RTLD_NEXT, "pthread_create" );
        std::memcpy( &found, &symbol, sizeof( found ) );
        return found;
    }();
    if ( real == nullptr ) {
        return EAGAIN;
    }
    using namespace cilogg::diagnostics::detail;
    if ( !alternateStacksForNewThreads.load( std::memory_order_acquire ) ) {
        return real( thread, attributes, routine, argument );
    }
    auto* start = static_cast<ThreadStart*>( std::malloc( sizeof( ThreadStart ) ) );
    if ( start == nullptr ) {
        return real( thread, attributes, routine, argument );
    }
    start->routine = routine;
    start->argument = argument;
    const auto result = real( thread, attributes, startWithAlternateStack, start );
    if ( result != 0 ) {
        std::free( start );
    }
    return result;
}
#endif

#endif
