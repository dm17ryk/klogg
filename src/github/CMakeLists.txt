# Sign in with GitHub (issue #339): the OAuth browser flow with a loopback redirect and PKCE, the
# token in the operating system credential store, and the account the update check and GitHub
# plugin repositories use.
#
# The OAuth App's client ID may be committed (CILOGG_GITHUB_OAUTH_CLIENT_ID). Its client secret
# never is: a build reads it from the environment variable CILOGG_GITHUB_OAUTH_SECRET at configure
# time (a GitHub Actions secret in CI), and it is never put in the CMake cache. A build without
# both values hides "Sign in with GitHub"; personal access tokens keep working.
# The CILogg OAuth App, registered by Dmitry on 2026-12-08 with the callback
# http://127.0.0.1/callback (GitHub accepts any port on a loopback callback).
set(CILOGG_GITHUB_OAUTH_CLIENT_ID "Ov23liGQQAITysRgYTGN" CACHE STRING
  "Client ID of CILogg's GitHub OAuth App (public). Empty: no Sign in with GitHub.")

set(_cilogg_github_secret "$ENV{CILOGG_GITHUB_OAUTH_SECRET}")
foreach(_value IN ITEMS "${CILOGG_GITHUB_OAUTH_CLIENT_ID}" "${_cilogg_github_secret}")
  if(NOT _value MATCHES "^[A-Za-z0-9._-]*$")
    # The value itself is never printed: it may be the secret.
    message(FATAL_ERROR "The GitHub OAuth client ID or secret has characters outside [A-Za-z0-9._-].")
  endif()
endforeach()
if(CILOGG_GITHUB_OAUTH_CLIENT_ID STREQUAL "" OR _cilogg_github_secret STREQUAL "")
  message(STATUS "Sign in with GitHub: off (no OAuth client ID or no CILOGG_GITHUB_OAUTH_SECRET)")
else()
  message(STATUS "Sign in with GitHub: on")
endif()
set(CILOGG_GITHUB_OAUTH_CLIENT_SECRET "${_cilogg_github_secret}")
# A generated header in the build folder, included by one source file only, so the secret is not
# on every compile command line.
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/src/githuboauthbuild.h.in
  ${CMAKE_CURRENT_BINARY_DIR}/generated/githuboauthbuild.h @ONLY)
unset(CILOGG_GITHUB_OAUTH_CLIENT_SECRET)
unset(_cilogg_github_secret)

add_library(klogg_github STATIC
  include/githuboauth.h src/githuboauth.cpp
  include/githubaccount.h src/githubaccount.cpp
  include/githubtokenstore.h src/githubtokenstore.cpp
  src/githuboauthbuild.cpp)
set_target_properties(klogg_github PROPERTIES AUTOMOC ON)
target_include_directories(klogg_github PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(klogg_github PUBLIC project_options project_warnings klogg_logging
  Qt${QT_VERSION_MAJOR}::Core Qt${QT_VERSION_MAJOR}::Network
  PRIVATE klogg_version)
if(TARGET klogg_qtkeychain)
  target_sources(klogg_github PRIVATE src/githubkeychaintokenstore.cpp)
  target_link_libraries(klogg_github PRIVATE klogg_qtkeychain)
endif()
