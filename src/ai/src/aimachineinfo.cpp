// What this machine offers a local model (#311): RAM and the GPU with the most dedicated memory.
#include "ailocalsetup.h"

#include <QDir>
#include <QFile>

#include <cmath>

#if defined( Q_OS_WIN )
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi.h>
#elif defined( Q_OS_MACOS )
#include <sys/sysctl.h>
#include <sys/types.h>
#elif defined( Q_OS_LINUX )
#include <sys/sysinfo.h>
#endif

namespace cilogg::ai {

namespace {
constexpr double BytesPerGiB = 1024.0 * 1024.0 * 1024.0;

#if defined( Q_OS_WIN )
void detectWindows( MachineInfo& info )
{
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof( memory );
    if ( GlobalMemoryStatusEx( &memory ) ) {
        info.ramBytes = memory.ullTotalPhys;
    }
    // DXGI is loaded only here: a machine without it (or a stripped-down Windows) still starts.
    // From System32 only: never a dxgi.dll planted next to the executable or in the current
    // directory.
    const auto dxgi = LoadLibraryExW( L"dxgi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32 );
    if ( !dxgi ) {
        return;
    }
    using CreateFactory = HRESULT( WINAPI* )( REFIID, void** );
    const auto create
        = reinterpret_cast<CreateFactory>( reinterpret_cast<void*>( GetProcAddress( dxgi, "CreateDXGIFactory1" ) ) );
    // IID_IDXGIFactory1 (770aae78-f26f-4dba-a829-253c83d1b387), spelled out so neither dxguid.lib
    // nor the __uuidof extension is needed.
    static constexpr GUID FactoryId
        = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
    IDXGIFactory1* factory = nullptr;
    if ( create && SUCCEEDED( create( FactoryId, reinterpret_cast<void**>( &factory ) ) ) ) {
        // Ends at the last adapter (DXGI_ERROR_NOT_FOUND) or at any other failure.
        for ( UINT index = 0;; ++index ) {
            IDXGIAdapter1* adapter = nullptr;
            if ( FAILED( factory->EnumAdapters1( index, &adapter ) ) || !adapter ) {
                break;
            }
            DXGI_ADAPTER_DESC1 description{};
            if ( SUCCEEDED( adapter->GetDesc1( &description ) )
                 && !( description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE )
                 && description.DedicatedVideoMemory > info.gpuMemoryBytes ) {
                info.gpuMemoryBytes = description.DedicatedVideoMemory;
                info.gpuName = QString::fromWCharArray( description.Description ).trimmed();
            }
            adapter->Release();
        }
        factory->Release();
    }
    FreeLibrary( dxgi );
}
#elif defined( Q_OS_MACOS )
void detectMac( MachineInfo& info )
{
    quint64 memory = 0;
    size_t size = sizeof( memory );
    if ( sysctlbyname( "hw.memsize", &memory, &size, nullptr, 0 ) == 0 ) {
        info.ramBytes = memory;
    }
#if defined( Q_PROCESSOR_ARM )
    // Apple silicon: the GPU shares the RAM.
    info.unifiedMemory = true;
    info.gpuName = QStringLiteral( "Apple silicon GPU (unified memory)" );
#else
    // Intel Macs: the local engines (Ollama, LM Studio, llama.cpp builds) run models on the CPU
    // there, so no GPU memory is reported and the recommendations are for the CPU.
    info.gpuName = QStringLiteral( "GPU not used by local engines on Intel Macs" );
#endif
}
#elif defined( Q_OS_LINUX )
void detectLinux( MachineInfo& info )
{
    struct sysinfo stats {};
    if ( sysinfo( &stats ) == 0 ) {
        info.ramBytes = static_cast<quint64>( stats.totalram ) * stats.mem_unit;
    }
    // GPUs whose driver reports its memory (amdgpu, Intel discrete); others stay unknown.
    const QDir drm( QStringLiteral( "/sys/class/drm" ) );
    for ( const auto& card : drm.entryList( { QStringLiteral( "card*" ) }, QDir::Dirs | QDir::System ) ) {
        QFile file( drm.filePath( card + QStringLiteral( "/device/mem_info_vram_total" ) ) );
        if ( !file.open( QIODevice::ReadOnly ) ) {
            continue;
        }
        bool ok = false;
        const auto bytes = file.readAll().trimmed().toULongLong( &ok );
        if ( ok && bytes > info.gpuMemoryBytes ) {
            info.gpuMemoryBytes = bytes;
            QFile name( drm.filePath( card + QStringLiteral( "/device/product_name" ) ) );
            info.gpuName = name.open( QIODevice::ReadOnly ) ? QString::fromUtf8( name.readAll() ).trimmed()
                                                            : card;
        }
    }
}
#endif

double roundedGiB( quint64 bytes )
{
    return std::round( static_cast<double>( bytes ) / BytesPerGiB * 10.0 ) / 10.0;
}
} // namespace

MachineInfo detectMachine()
{
    MachineInfo info;
#if defined( Q_OS_WIN )
    detectWindows( info );
#elif defined( Q_OS_MACOS )
    detectMac( info );
#elif defined( Q_OS_LINUX )
    detectLinux( info );
#endif
    return info;
}

QVariantMap MachineInfo::toVariantMap() const
{
    return { { "ramBytes", static_cast<qulonglong>( ramBytes ) },
             { "ramGiB", roundedGiB( ramBytes ) },
             { "gpuMemoryBytes", static_cast<qulonglong>( gpuMemoryBytes ) },
             { "gpuMemoryGiB", roundedGiB( gpuMemoryBytes ) },
             { "gpuName", gpuName },
             { "unifiedMemory", unifiedMemory } };
}

} // namespace cilogg::ai
