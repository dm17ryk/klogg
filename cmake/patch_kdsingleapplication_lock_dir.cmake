# dm17ryk/klogg#229: KDSingleApplication elects the primary instance with a lock file in
# QDir::tempPath(), which follows the TEMP/TMP of the environment a process was started from.
# On Windows the instance's named pipe ("kdsingleapp-<session>-<exe>") is the same for every
# process of the session, so two processes with different TEMP values (for example CILogg
# relaunched by the updater, which inherits the old instance's environment, and a start from
# Explorer or an MCP client) each took "their" lock, both became primary and served the same
# pipe: Commander and MCP clients reported "No running CILogg instance" and a second start
# opened a full duplicate instance. On Windows the lock now lives in a per-user folder that
# does not depend on the environment. Elsewhere the socket itself is created in
# QDir::tempPath(), so the lock stays next to it.
if(NOT DEFINED PATCH_ROOT)
  set(PATCH_ROOT "${CMAKE_SOURCE_DIR}")
endif()

set(_kdsa_file "${PATCH_ROOT}/src/kdsingleapplication_localsocket.cpp")
if(NOT EXISTS "${_kdsa_file}")
  message(FATAL_ERROR "KDSingleApplication patch: missing ${_kdsa_file}")
endif()

file(READ "${_kdsa_file}" _kdsa_content)
set(_kdsa_marker "cilogg_kdsaLockDirectory")

string(FIND "${_kdsa_content}" "${_kdsa_marker}" _kdsa_already_patched)
if(_kdsa_already_patched GREATER -1)
  return()
endif()

set(_kdsa_include_anchor "#include <QtCore/QDir>")
set(_kdsa_function_anchor
    [=[Q_LOGGING_CATEGORY(kdsaLocalSocket, "kdsingleapplication.localsocket", QtWarningMsg);]=])
set(_kdsa_lock_anchor [=[QDir::tempPath() + QLatin1Char('/') + m_socketName]=])

foreach(_kdsa_anchor IN ITEMS _kdsa_include_anchor _kdsa_function_anchor _kdsa_lock_anchor)
  string(FIND "${_kdsa_content}" "${${_kdsa_anchor}}" _kdsa_position)
  if(_kdsa_position EQUAL -1)
    message(FATAL_ERROR "KDSingleApplication patch: anchor not found: ${${_kdsa_anchor}}")
  endif()
endforeach()

set(_kdsa_function [=[

// CILogg (dm17ryk/klogg#229): the lock that elects the primary instance must not depend on the
// TEMP of the environment a process was started from. On Windows the named pipe is shared by
// the whole session, so the lock lives in a per-user folder resolved without environment
// variables (the Local AppData known folder). Elsewhere the socket is created in
// QDir::tempPath(), so the lock stays next to it.
static QString cilogg_kdsaLockDirectory()
{
#if defined(Q_OS_WIN)
    const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    if (!base.isEmpty()) {
        const QString directory = base + QLatin1String("/kdsingleapplication");
        if (QDir().mkpath(directory))
            return directory;
    }
#endif
    return QDir::tempPath();
}]=])

string(REPLACE "${_kdsa_include_anchor}"
               "${_kdsa_include_anchor}\n#include <QtCore/QStandardPaths>"
               _kdsa_content "${_kdsa_content}")
string(REPLACE "${_kdsa_function_anchor}" "${_kdsa_function_anchor}${_kdsa_function}"
               _kdsa_content "${_kdsa_content}")
string(REPLACE "${_kdsa_lock_anchor}"
               [=[cilogg_kdsaLockDirectory() + QLatin1Char('/') + m_socketName]=]
               _kdsa_content "${_kdsa_content}")

file(WRITE "${_kdsa_file}" "${_kdsa_content}")
message(STATUS "KDSingleApplication patched: environment-independent lock directory (#229)")
