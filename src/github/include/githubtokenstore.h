#pragma once

#include <QByteArray>
#include <QString>
#include <functional>
#include <memory>
#include <optional>

// Where the GitHub sign-in is kept (issue #339): the operating system credential store, or this
// session's memory when there is none. Never QSettings, never the log.
namespace cilogg::github {
// Zeroes a buffer this object owns alone, then empties it. A shared buffer is only released:
// writing to it would detach and wipe a copy.
void wipeBytes( QByteArray& bytes );

class TokenStore {
public:
    struct Status {
        QString error;
        bool sessionOnly = false; // kept in memory only, gone when CILogg exits
    };
    using ReadDone = std::function<void( std::optional<QByteArray> secret, Status status )>;
    using Done = std::function<void( Status status )>;

    virtual ~TokenStore() = default;
    virtual void read( ReadDone done ) = 0;
    virtual void write( const QByteArray& secret, Done done ) = 0;
    virtual void remove( Done done ) = 0;

    // The entry's name in the operating system store.
    static QString serviceName();
};

// The sign-in in memory for this session. Also the store the tests use.
class MemoryTokenStore final : public TokenStore {
public:
    ~MemoryTokenStore() override;
    void read( ReadDone done ) override;
    void write( const QByteArray& secret, Done done ) override;
    void remove( Done done ) override;
    bool holds() const
    {
        return secret_.has_value();
    }

private:
    std::optional<QByteArray> secret_;
};

// The operating system store when CILogg was built with one (QtKeychain), falling back to memory
// when that store is not usable at run time.
std::unique_ptr<TokenStore> createSystemTokenStore();
} // namespace cilogg::github
