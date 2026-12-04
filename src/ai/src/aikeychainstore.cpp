// AI provider API keys in the operating system credential store through QtKeychain, with this
// session's memory as the fallback when that store cannot be used.
#include "aisettings.h"

#ifdef CILOGG_AI_SESSION_BUS_CHECK
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#endif

#include <qtkeychain/keychain.h>

namespace cilogg::ai {
namespace {
const QString KeyName = QStringLiteral( "api-key" );

#ifdef CILOGG_AI_SESSION_BUS_CHECK
// Whether a service QtKeychain can use on Linux (the Secret Service, GNOME Keyring or KWallet)
// runs on the session bus or can be started there. Locked stores still count: their errors are
// real and reported.
bool credentialServiceAvailable()
{
    auto bus = QDBusConnection::sessionBus();
    auto* busInterface = bus.isConnected() ? bus.interface() : nullptr;
    if ( !busInterface ) {
        return false;
    }
    auto names = busInterface->registeredServiceNames().value();
    names += busInterface->activatableServiceNames().value();
    for ( const auto* service : { "org.freedesktop.secrets", "org.gnome.keyring",
                                  "org.kde.kwalletd6", "org.kde.kwalletd5", "org.kde.kwalletd" } ) {
        if ( names.contains( QLatin1String( service ) ) ) {
            return true;
        }
    }
    return false;
}
#endif

// Removing only the session copy cannot touch a key the credential store kept earlier.
AiKeyStore::Status unreachableRemoval()
{
    AiKeyStore::Status status;
    status.error = QStringLiteral( "The credential store cannot be reached: only the copy kept for "
                                   "this session was removed, a key stored there earlier stays." );
    status.sessionOnly = true;
    return status;
}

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
            if ( error == QKeychain::NoError || error == QKeychain::EntryNotFound ) {
                markWorked( state );
            }
            if ( error == QKeychain::NoError ) {
                auto key = static_cast<QKeychain::ReadPasswordJob*>( finished )->binaryData();
                done( key, {} );
                key.fill( '\0' );
                return;
            }
            if ( storeUnusable( error ) ) {
                markLost( state );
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
            writeToSession( state, slot, key, done );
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
                                  markWorked( state );
                                  state->session.remove( slot, []( Status ) {} );
                                  done( {} );
                              }
                              else if ( storeUnusable( error ) ) {
                                  markLost( state );
                                  writeToSession( state, slot, copy, done );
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
            done( unreachableRemoval() );
            return;
        }
        auto* job = new QKeychain::DeletePasswordJob( serviceName( slot ) );
        job->setKey( KeyName );
        QObject::connect( job, &QKeychain::Job::finished, [ state, done ]( QKeychain::Job* finished ) {
            const auto error = finished->error();
            if ( error == QKeychain::NoError || error == QKeychain::EntryNotFound ) {
                markWorked( state );
                done( {} );
            }
            else if ( storeUnusable( error ) ) {
                markLost( state );
                done( unreachableRemoval() );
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
        // The store answered at least once in this session (a read, write or removal went through).
        bool worked = false;
        // The store worked earlier in this session and then stopped: it may still hold an older
        // key that a key kept in memory now cannot replace. A store that never worked holds none.
        bool lostDuringSession = false;
    };

    // A key written to memory because the store stopped: the older stored key stays there and
    // comes back on the next start, so the write is reported, not passed off as stored.
    static void writeToSession( const std::shared_ptr<State>& state, const QString& slot,
                                const QByteArray& key, const Done& done )
    {
        state->session.write( slot, key, [ state, done ]( Status status ) {
            if ( state->lostDuringSession ) {
                status.error = QStringLiteral(
                    "The credential store stopped responding: the new key is kept only until "
                    "CILogg exits, and a key stored there earlier may come back on the next "
                    "start." );
            }
            done( status );
        } );
    }

    // Both are sticky: a failure on one slot and a success on another can arrive in any order.
    static void markLost( const std::shared_ptr<State>& state )
    {
        state->unusable = true;
        state->lostDuringSession = state->lostDuringSession || state->worked;
    }

    static void markWorked( const std::shared_ptr<State>& state )
    {
        state->worked = true;
        if ( state->unusable ) {
            state->lostDuringSession = true; // it worked, and has stopped since
        }
    }
    static std::shared_ptr<State> processState()
    {
        static const auto state = [] {
            auto created = std::make_shared<State>();
#ifdef CILOGG_AI_SESSION_BUS_CHECK
            // QtKeychain counts a loadable libsecret as a store, but the Secret Service and KWallet
            // both need a D-Bus session; without one every read fails as an "other" error and a
            // keyless local endpoint could never be asked (headless Linux, containers). The
            // connection itself is checked: a stale bus address or socket does not count, nor
            // does a bus on which no credential service runs or can be started.
            created->unusable = !credentialServiceAvailable();
#endif
            return created;
        }();
        return state;
    }
    std::shared_ptr<State> state_ = processState();
};
} // namespace

std::shared_ptr<AiKeyStore> detail::createPlatformAiKeyStore()
{
    return std::make_shared<KeychainAiKeyStore>();
}

bool detail::platformHasCredentialStore()
{
    return true;
}
} // namespace cilogg::ai
