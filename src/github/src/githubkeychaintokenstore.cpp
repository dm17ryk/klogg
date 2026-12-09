// The GitHub sign-in in the operating system credential store through QtKeychain (Windows
// Credential Manager, macOS Keychain, Secret Service or KWallet on Linux), with this session's
// memory as the fallback when that store cannot be used, as for plugin repository tokens
// (src/plugins/src/keychainpatstore.cpp).
#include "githubtokenstore.h"

#include <qtkeychain/keychain.h>

namespace cilogg::github {
namespace {
const QString EntryKey = QStringLiteral( "oauth-token" );

bool storeUnusable( QKeychain::Error error )
{
    return error == QKeychain::NoBackendAvailable || error == QKeychain::NotImplemented;
}

class KeychainTokenStore final : public TokenStore {
public:
    void read( ReadDone done ) override
    {
        auto state = state_;
        if ( state->unusable ) {
            state->session.read( std::move( done ) );
            return;
        }
        auto* job = new QKeychain::ReadPasswordJob( serviceName() );
        job->setKey( EntryKey );
        QObject::connect( job, &QKeychain::Job::finished, [ state, done ]( QKeychain::Job* finished ) {
            const auto error = finished->error();
            if ( error == QKeychain::NoError ) {
                auto secret = static_cast<QKeychain::ReadPasswordJob*>( finished )->binaryData();
                done( secret, {} );
                wipeBytes( secret );
                return;
            }
            if ( storeUnusable( error ) ) {
                state->unusable = true;
            }
            if ( error == QKeychain::EntryNotFound || storeUnusable( error ) ) {
                // A sign-in kept for the session only is still offered.
                state->session.read( done );
                return;
            }
            done( std::nullopt,
                  { QStringLiteral( "The credential store did not return the GitHub sign-in." ),
                    false } );
        } );
        job->start();
    }

    void write( const QByteArray& secret, Done done ) override
    {
        auto state = state_;
        if ( state->unusable ) {
            state->session.write( secret, std::move( done ) );
            return;
        }
        auto* job = new QKeychain::WritePasswordJob( serviceName() );
        job->setKey( EntryKey );
        job->setBinaryData( secret );
        QObject::connect( job, &QKeychain::Job::finished,
                          [ state, secret, done ]( QKeychain::Job* finished ) {
                              auto copy = secret;
                              const auto error = finished->error();
                              if ( error == QKeychain::NoError ) {
                                  state->session.remove( []( Status ) {} );
                                  done( {} );
                              }
                              else if ( storeUnusable( error ) ) {
                                  state->unusable = true;
                                  state->session.write( copy, done );
                              }
                              else {
                                  done( { QStringLiteral( "The credential store did not accept "
                                                          "the GitHub sign-in." ),
                                          false } );
                              }
                              wipeBytes( copy );
                          } );
        job->start();
    }

    void remove( Done done ) override
    {
        auto state = state_;
        state->session.remove( []( Status ) {} );
        if ( state->unusable ) {
            done( { {}, true } );
            return;
        }
        auto* job = new QKeychain::DeletePasswordJob( serviceName() );
        job->setKey( EntryKey );
        QObject::connect( job, &QKeychain::Job::finished, [ state, done ]( QKeychain::Job* finished ) {
            const auto error = finished->error();
            if ( error == QKeychain::NoError || error == QKeychain::EntryNotFound ) {
                done( {} );
            }
            else if ( storeUnusable( error ) ) {
                state->unusable = true;
                done( { {}, true } );
            }
            else {
                done( { QStringLiteral( "The credential store did not delete the GitHub sign-in." ),
                        false } );
            }
        } );
        job->start();
    }

private:
    // Shared with running jobs, which can finish after the store is gone.
    struct State {
        MemoryTokenStore session;
        bool unusable = false;
    };
    std::shared_ptr<State> state_ = std::make_shared<State>();
};
} // namespace

std::unique_ptr<TokenStore> createSystemTokenStore()
{
    return std::make_unique<KeychainTokenStore>();
}
} // namespace cilogg::github
