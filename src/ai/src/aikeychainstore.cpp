// AI provider API keys in the operating system credential store through QtKeychain, with this
// session's memory as the fallback when that store cannot be used.
#include "aisettings.h"

#include <QFileInfo>

#include <qtkeychain/keychain.h>

namespace cilogg::ai {
namespace {
const QString KeyName = QStringLiteral( "api-key" );

bool storeUnusable( QKeychain::Error error )
{
    return error == QKeychain::NoBackendAvailable || error == QKeychain::NotImplemented;
}

class KeychainAiKeyStore final : public AiKeyStore {
public:
    void read( const QString& slot, ReadDone done ) override
    {
        auto state = state_;
        if ( state->unusable ) {
            state->session.read( slot, std::move( done ) );
            return;
        }
        auto* job = new QKeychain::ReadPasswordJob( serviceName( slot ) );
        job->setKey( KeyName );
        QObject::connect( job, &QKeychain::Job::finished, [ state, slot, done ]( QKeychain::Job* finished ) {
            const auto error = finished->error();
            if ( error == QKeychain::NoError ) {
                auto key = static_cast<QKeychain::ReadPasswordJob*>( finished )->binaryData();
                done( key, {} );
                key.fill( '\0' );
                return;
            }
            if ( storeUnusable( error ) ) {
                state->unusable = true;
            }
            if ( error == QKeychain::EntryNotFound || storeUnusable( error ) ) {
                state->session.read( slot, done );
                return;
            }
            done( std::nullopt,
                  { QStringLiteral( "The credential store did not return the stored key." ),
                    false } );
        } );
        job->start();
    }

    void write( const QString& slot, const QByteArray& key, Done done ) override
    {
        auto state = state_;
        if ( state->unusable ) {
            state->session.write( slot, key, std::move( done ) );
            return;
        }
        auto* job = new QKeychain::WritePasswordJob( serviceName( slot ) );
        job->setKey( KeyName );
        job->setBinaryData( key );
        QObject::connect( job, &QKeychain::Job::finished,
                          [ state, slot, key, done ]( QKeychain::Job* finished ) {
                              auto copy = key;
                              const auto error = finished->error();
                              if ( error == QKeychain::NoError ) {
                                  state->session.remove( slot, []( Status ) {} );
                                  done( {} );
                              }
                              else if ( storeUnusable( error ) ) {
                                  state->unusable = true;
                                  state->session.write( slot, copy, done );
                              }
                              else {
                                  done( { QStringLiteral( "The credential store did not accept "
                                                          "the key." ),
                                          false } );
                              }
                              copy.fill( '\0' );
                          } );
        job->start();
    }

    void remove( const QString& slot, Done done ) override
    {
        auto state = state_;
        state->session.remove( slot, []( Status ) {} );
        if ( state->unusable ) {
            done( { {}, true } );
            return;
        }
        auto* job = new QKeychain::DeletePasswordJob( serviceName( slot ) );
        job->setKey( KeyName );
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
                done( { QStringLiteral( "The credential store did not delete the key." ), false } );
            }
        } );
        job->start();
    }

private:
    // One state for every store of this process, shared with running jobs: a key kept in memory
    // when no credential store can be used stays readable until CILogg exits, whichever
    // preferences page or feature created the store (Codex review of #275).
    struct State {
        MemoryAiKeyStore session;
        bool unusable = false;
    };
    static std::shared_ptr<State> processState()
    {
        static const auto state = [] {
            auto created = std::make_shared<State>();
#if defined( Q_OS_UNIX ) && !defined( Q_OS_MACOS ) && !defined( Q_OS_ANDROID )
            // QtKeychain counts a loadable libsecret as a store, but the Secret Service and KWallet
            // both need a D-Bus session; without one every read fails as an "other" error and a
            // keyless local endpoint could never be asked (headless Linux, containers).
            created->unusable = !sessionBusReachable(
                qEnvironmentVariable( "DBUS_SESSION_BUS_ADDRESS" ),
                qEnvironmentVariable( "XDG_RUNTIME_DIR" ) );
#endif
            return created;
        }();
        return state;
    }
    std::shared_ptr<State> state_ = processState();
};
} // namespace

bool sessionBusReachable( const QString& busAddress, const QString& runtimeDir )
{
    // An explicit address, or the systemd user bus socket every modern desktop session has.
    return !busAddress.trimmed().isEmpty()
           || ( !runtimeDir.isEmpty() && QFileInfo::exists( runtimeDir + QStringLiteral( "/bus" ) ) );
}

std::unique_ptr<AiKeyStore> createSystemAiKeyStore()
{
    return std::make_unique<KeychainAiKeyStore>();
}
} // namespace cilogg::ai
