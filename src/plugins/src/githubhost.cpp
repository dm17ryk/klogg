#include "githubhost.h"

#include <QRegularExpression>
#include <QUrl>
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
