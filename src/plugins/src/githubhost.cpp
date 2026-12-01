#include "githubhost.h"

#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>

namespace cilogg::plugins {
QString GitHubRepository::apiAddress() const
{
    return QStringLiteral( "https://%1/repos/%2/%3" )
        .arg( GitHubApiHost, QString::fromLatin1( QUrl::toPercentEncoding( owner ) ),
              QString::fromLatin1( QUrl::toPercentEncoding( repository ) ) );
}

std::optional<GitHubRepository> parseGitHubRepository( const QString& address )
{
    const QUrl url( address, QUrl::StrictMode );
    if ( !url.isValid() || url.scheme() != QLatin1String( "https" )
         || url.host().compare( GitHubHost, Qt::CaseInsensitive ) != 0 || url.port( 443 ) != 443
         || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment() ) {
        return std::nullopt;
    }
    auto path = url.path( QUrl::FullyDecoded );
    while ( path.endsWith( '/' ) ) {
        path.chop( 1 );
    }
    const auto parts = path.mid( 1 ).split( '/' );
    if ( !path.startsWith( '/' ) || parts.size() != 2 ) {
        return std::nullopt;
    }
    auto repository = parts.at( 1 );
    if ( repository.endsWith( QLatin1String( ".git" ), Qt::CaseInsensitive ) ) {
        repository.chop( 4 );
    }
    // GitHub's owner and repository characters.
    static const QRegularExpression owner(
        QRegularExpression::anchoredPattern( QStringLiteral( "[A-Za-z0-9](?:[A-Za-z0-9-]{0,38})" ) ) );
    static const QRegularExpression name(
        QRegularExpression::anchoredPattern( QStringLiteral( "[A-Za-z0-9._-]{1,100}" ) ) );
    if ( !owner.match( parts.at( 0 ) ).hasMatch() || !name.match( repository ).hasMatch()
         || repository == QLatin1String( "." ) || repository == QLatin1String( ".." ) ) {
        return std::nullopt;
    }
    return GitHubRepository{ parts.at( 0 ), repository };
}

QByteArray authorizationForGitHubToken( const QByteArray& token )
{
    return "Bearer " + token;
}

namespace {
// A Git branch name as `git check-ref-format --branch` takes it, within what a URL query carries.
bool validGitBranch( const QString& branch )
{
    static const QRegularExpression refused( QStringLiteral( "[\\x00-\\x20\\x7f~^:?*\\[\\\\]" ) );
    return !branch.isEmpty() && branch.size() <= 255 && !refused.match( branch ).hasMatch()
           && !branch.startsWith( '-' ) && !branch.startsWith( '/' ) && !branch.endsWith( '/' )
           && !branch.endsWith( '.' ) && !branch.endsWith( QLatin1String( ".lock" ) )
           && !branch.contains( QLatin1String( ".." ) ) && !branch.contains( QLatin1String( "//" ) )
           && !branch.contains( QLatin1String( "@{" ) ) && branch != QLatin1String( "@" );
}

QString encodedPath( const QString& path )
{
    QStringList parts;
    for ( const auto& part : path.split( '/' ) ) {
        parts.append( QString::fromLatin1( QUrl::toPercentEncoding( part ) ) );
    }
    return parts.join( '/' );
}
} // namespace

QString GitHubCatalogLocation::repositoryAddress() const
{
    return QStringLiteral( "https://%1/%2/%3" ).arg( GitHubHost, repository.owner, repository.repository );
}

QString GitHubCatalogLocation::contentsAddress() const
{
    auto address = repository.apiAddress() + QStringLiteral( "/contents/" ) + encodedPath( path );
    if ( !branch.isEmpty() ) {
        address += QStringLiteral( "?ref=" ) + QString::fromLatin1( QUrl::toPercentEncoding( branch ) );
    }
    return address;
}

GitHubCatalogParse parseGitHubCatalog( const QString& address, const QString& branch,
                                       const QString& path )
{
    const auto repository = parseGitHubRepository( address.trimmed() );
    if ( !repository ) {
        return { std::nullopt, QStringLiteral( "A GitHub repository address is "
                                               "https://github.com/<owner>/<repository>." ) };
    }
    const auto ref = branch.trimmed();
    if ( !ref.isEmpty() && !validGitBranch( ref ) ) {
        return { std::nullopt, QStringLiteral( "The branch is not a Git branch name." ) };
    }
    auto file = path.trimmed();
    while ( file.startsWith( '/' ) ) {
        file.remove( 0, 1 );
    }
    if ( file.isEmpty() ) {
        file = QStringLiteral( "plugins.json" );
    }
    if ( !safeSourcePath( file ) ) {
        return { std::nullopt, QStringLiteral( "The path must be a file in the repository, such as "
                                               "catalog/plugins.json." ) };
    }
    return { GitHubCatalogLocation{ *repository, ref, file }, {} };
}

bool isGitHubContentsAddress( const QString& address )
{
    const QUrl url( address, QUrl::StrictMode );
    if ( !url.isValid() || url.scheme() != QLatin1String( "https" )
         || url.host().compare( GitHubApiHost, Qt::CaseInsensitive ) != 0 || url.port( 443 ) != 443
         || !url.userInfo().isEmpty() || url.hasFragment() ) {
        return false;
    }
    const auto parts = url.path( QUrl::FullyEncoded ).split( '/' );
    // "", "repos", <owner>, <repository>, "contents", <file>...
    return parts.size() >= 6 && parts.at( 0 ).isEmpty() && parts.at( 1 ) == QLatin1String( "repos" )
           && parts.at( 4 ) == QLatin1String( "contents" ) && !parts.last().isEmpty();
}

QString onCatalogBranch( const QString& address, const GitHubCatalogLocation& location )
{
    if ( location.branch.isEmpty() || !isGitHubContentsAddress( address ) ) {
        return address;
    }
    QUrl url( address, QUrl::StrictMode );
    const auto parts = url.path( QUrl::FullyDecoded ).split( '/' );
    // Another repository's file keeps its own branch.
    if ( parts.at( 2 ).compare( location.repository.owner, Qt::CaseInsensitive ) != 0
         || parts.at( 3 ).compare( location.repository.repository, Qt::CaseInsensitive ) != 0 ) {
        return address;
    }
    QUrlQuery query( url );
    if ( query.hasQueryItem( QStringLiteral( "ref" ) ) ) {
        return address;
    }
    // QUrlQuery takes the value decoded and encodes it itself (Codex review of #253).
    query.addQueryItem( QStringLiteral( "ref" ), location.branch );
    url.setQuery( query );
    return url.toString( QUrl::FullyEncoded );
}

bool safeSourcePath( const QString& path )
{
    if ( path.isEmpty() || path.size() > 512 || path.startsWith( '/' ) || path.contains( '\\' )
         || path.contains( ':' ) ) {
        return false;
    }
    static const QRegularExpression device(
        QStringLiteral( "^(con|prn|aux|nul|com[0-9]|lpt[0-9])(\\..*)?$" ),
        QRegularExpression::CaseInsensitiveOption );
    const auto parts = path.split( '/' );
    return std::none_of( parts.cbegin(), parts.cend(), []( const QString& part ) {
        return part.isEmpty() || part == QLatin1String( "." ) || part == QLatin1String( ".." )
               || part.endsWith( '.' ) || part.endsWith( ' ' ) || device.match( part ).hasMatch()
               || std::any_of( part.cbegin(), part.cend(),
                               []( QChar c ) { return c.unicode() < 0x20 || c.unicode() == 0x7f; } );
    } );
}

QString loginOf( const QString& signInName )
{
    const auto at = signInName.indexOf( '@' );
    return at > 0 ? signInName.left( at ) : signInName;
}

QString proposeBranchName( const QString& login, const QString& packId, const QDate& date,
                           int attempt )
{
    static const QRegularExpression outside( QStringLiteral( "[^a-z0-9._-]" ) );
    auto user = loginOf( login ).toLower();
    user.replace( outside, QStringLiteral( "-" ) );
    // No part may start with "." or end with ".lock" in a Git branch name.
    while ( user.startsWith( '.' ) ) {
        user.remove( 0, 1 );
    }
    if ( user.endsWith( QLatin1String( ".lock" ) ) ) {
        user.chop( 5 );
    }
    if ( user.isEmpty() || user == QLatin1String( "-" ) ) {
        user = QStringLiteral( "user" );
    }
    // Git refuses ".." anywhere in a ref name; a pack ID may have it (Codex review of #237).
    static const QRegularExpression dots( QStringLiteral( "\\.{2,}" ) );
    user.replace( dots, QStringLiteral( "." ) );
    auto pack = packId;
    pack.replace( dots, QStringLiteral( "." ) );
    auto name = QStringLiteral( "cilogg/%1/%2-%3" )
                    .arg( user.left( 64 ), pack, date.toString( QStringLiteral( "yyyyMMdd" ) ) );
    if ( attempt > 1 ) {
        name += QStringLiteral( "-%1" ).arg( attempt );
    }
    return name;
}
} // namespace cilogg::plugins
