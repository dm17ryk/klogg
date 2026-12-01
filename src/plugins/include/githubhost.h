#pragma once

#include <QByteArray>
#include <QDate>
#include <QString>
#include <optional>

// Propose Changes (E16e, docs/plugin-repositories.md 4.8): the pack's source repository on GitHub
// or Azure DevOps, and the names Propose gives what it creates.
namespace cilogg::plugins {
inline const QString GitHubHost = QStringLiteral( "github.com" );
inline const QString GitHubApiHost = QStringLiteral( "api.github.com" );

// A repository on github.com: https://github.com/<owner>/<repository>[.git][/].
struct GitHubRepository {
    QString owner;
    QString repository;

    // https://api.github.com/repos/<owner>/<repository>, encoded.
    QString apiAddress() const;
};

// The repository a github.com address names, or nothing (another host, user information, a query,
// a fragment, more or fewer than two path segments, names outside GitHub's characters).
std::optional<GitHubRepository> parseGitHubRepository( const QString& address );

// GitHub takes a personal access token as a Bearer token.
QByteArray authorizationForGitHubToken( const QByteArray& token );

// A plugin catalog in a GitHub repository (issue #242): the file `path` (relative to the
// repository root) on `branch` (empty: the default branch), read through the contents API with
// the repository's GitHub sign-in.
struct GitHubCatalogLocation {
    GitHubRepository repository;
    QString branch;
    QString path;

    // https://github.com/<owner>/<repository>
    QString repositoryAddress() const;
    // https://api.github.com/repos/<owner>/<repository>/contents/<path>[?ref=<branch>]
    QString contentsAddress() const;
};

struct GitHubCatalogParse {
    std::optional<GitHubCatalogLocation> location;
    QString error;
};

// The catalog a repository address, branch and path name. The address is
// https://github.com/<owner>/<repository>[.git]; the path defaults to plugins.json and may start
// with "/"; an empty branch means the default branch.
GitHubCatalogParse parseGitHubCatalog( const QString& address, const QString& branch,
                                       const QString& path );

// True for an https://api.github.com/repos/<owner>/<repository>/contents/... address: the form of
// a GitHub catalog's package entries, read with Accept: application/vnd.github.raw.
bool isGitHubContentsAddress( const QString& address );

// A package address of the catalog at `location`: a contents API address of the same repository
// without a `ref` is read from the catalog's branch, as the catalog was (Codex review of #253);
// any other address is returned as it is.
QString onCatalogBranch( const QString& address, const GitHubCatalogLocation& location );

// The branch Propose creates (decided by Dmitry on 2026-11-30):
// cilogg/<login>/<pack>-<YYYYMMDD>, with "-<attempt>" from the second attempt on. The login is
// lower case, with characters outside [a-z0-9._-] replaced by "-" ("user" when nothing is left).
QString proposeBranchName( const QString& login, const QString& packId, const QDate& date,
                           int attempt = 1 );
// The login part of a sign-in name: the part before "@" of an e-mail address, as it is otherwise.
QString loginOf( const QString& signInName );
// A file name of a pack's source repository that is safe to write below a local folder:
// relative, "/"-separated, without "\" (a separator on Windows), ":" (drives, alternate data
// streams), empty, "." or ".." parts, parts ending in "." or " ", control characters or Windows
// device names (independent review of #237).
bool safeSourcePath( const QString& path );
} // namespace cilogg::plugins
