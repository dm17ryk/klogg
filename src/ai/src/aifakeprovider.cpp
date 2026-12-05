#include "aifakeprovider.h"

#include <QCoreApplication>
#include <QTimer>

namespace cilogg::ai {

FakeAiProvider::FakeAiProvider( Capabilities capabilities, bool local )
    : capabilities_( capabilities )
    , local_( local )
{
}

template <typename Result, typename Done>
Cancel FakeAiProvider::answer( Result result, Done done )
{
    if ( synchronous_ ) {
        done( result );
        return [] {};
    }
    struct State {
        bool finished = false;
    };
    auto state = std::make_shared<State>();
    // The context dies with the provider, which drops answers that are still queued.
    QTimer::singleShot( 0, context_.get(), [ state, result, done ] {
        if ( !state->finished ) {
            state->finished = true;
            done( result );
        }
    } );
    // A Cancel kept past the provider's life does nothing: the provider is gone.
    std::weak_ptr<bool> alive = alive_;
    return [ state, done, alive ] {
        if ( !state->finished && !alive.expired() ) {
            state->finished = true;
            Result cancelled;
            cancelled.error = QStringLiteral( "Cancelled." );
            done( cancelled );
        }
    };
}

Cancel FakeAiProvider::chat( const ChatRequest& request, ChatDone done )
{
    chatRequests_.push_back( request );
    ChatResult result;
    if ( !chatScript_.empty() ) {
        result = chatScript_.front();
        chatScript_.pop_front();
    }
    else {
        result.ok = true;
        result.text = QStringLiteral( "OK" );
        result.model = QStringLiteral( "fake" );
    }
    return answer( result, std::move( done ) );
}

Cancel FakeAiProvider::decide( const DecideRequest& request, DecideDone done )
{
    if ( !capabilities_.decide ) {
        return decideByPrompt( request, std::move( done ) );
    }
    decideRequests_.push_back( request );
    DecideResult result;
    if ( !decideScript_.empty() ) {
        result = decideScript_.front();
        decideScript_.pop_front();
    }
    else {
        result.ok = true;
        result.native = true;
        for ( const auto& question : request.questions ) {
            DecideAnswer decided;
            decided.id = question.id;
            if ( question.type == DecideQuestion::Type::YesNo ) {
                decided.yes = 1.0;
            }
            else if ( !question.options.isEmpty() ) {
                decided.choice = question.options.first();
                decided.confidence = 1.0;
            }
            result.answers.push_back( decided );
        }
    }
    return answer( result, std::move( done ) );
}

void FakeAiProvider::queueChat( ChatResult result )
{
    chatScript_.push_back( std::move( result ) );
}

void FakeAiProvider::queueDecide( DecideResult result )
{
    decideScript_.push_back( std::move( result ) );
}

} // namespace cilogg::ai
