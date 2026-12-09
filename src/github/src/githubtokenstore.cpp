#include "githubtokenstore.h"

namespace cilogg::github {
void wipeBytes( QByteArray& bytes )
{
    if ( bytes.isEmpty() ) {
        return;
    }
    if ( bytes.isDetached() ) {
        volatile char* data = bytes.data();
        for ( qsizetype index = 0; index < bytes.size(); ++index ) {
            data[ index ] = 0;
        }
    }
    bytes.clear();
}

QString TokenStore::serviceName()
{
    return QStringLiteral( "CILogg GitHub sign-in" );
}

MemoryTokenStore::~MemoryTokenStore()
{
    if ( secret_ ) {
        wipeBytes( *secret_ );
    }
}

void MemoryTokenStore::read( ReadDone done )
{
    if ( done ) {
        done( secret_, Status{ {}, true } );
    }
}

void MemoryTokenStore::write( const QByteArray& secret, Done done )
{
    if ( secret_ ) {
        wipeBytes( *secret_ );
    }
    secret_ = secret;
    if ( done ) {
        done( Status{ {}, true } );
    }
}

void MemoryTokenStore::remove( Done done )
{
    if ( secret_ ) {
        wipeBytes( *secret_ );
        secret_.reset();
    }
    if ( done ) {
        done( Status{ {}, true } );
    }
}

#ifndef CILOGG_HAVE_QTKEYCHAIN
std::unique_ptr<TokenStore> createSystemTokenStore()
{
    return std::make_unique<MemoryTokenStore>();
}
#endif
} // namespace cilogg::github
