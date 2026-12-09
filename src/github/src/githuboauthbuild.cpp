// The only file that includes the generated header with the build's OAuth client secret.
#include "githuboauth.h"

#include "githuboauthbuild.h"

namespace cilogg::github {
OAuthApp OAuthApp::fromBuild()
{
    return { QStringLiteral( CILOGG_GITHUB_OAUTH_CLIENT_ID_VALUE ),
             QByteArray( CILOGG_GITHUB_OAUTH_CLIENT_SECRET_VALUE ) };
}
} // namespace cilogg::github
