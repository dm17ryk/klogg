#pragma once

#include "aiprovider.h"

#include <QObject>

#include <deque>
#include <memory>

namespace cilogg::ai {

// A provider for tests: records every request and answers from a script, asynchronously (on the
// next event loop turn) like a real provider unless set to answer synchronously.
class FakeAiProvider final : public AiProvider {
public:
    explicit FakeAiProvider( Capabilities capabilities = { true, false, false },
                             bool local = true );

    QString displayName() const override
    {
        return QStringLiteral( "Fake provider" );
    }
    Capabilities capabilities() const override
    {
        return capabilities_;
    }
    bool isLocal() const override
    {
        return local_;
    }

    Cancel chat( const ChatRequest& request, ChatDone done ) override;
    Cancel decide( const DecideRequest& request, DecideDone done ) override;
    // Without a scripted answer: one bag-of-words vector per input (bagOfWords()).
    Cancel embed( const EmbedRequest& request, EmbedDone done ) override;

    static constexpr int FakeEmbeddingDimension = 64;
    // The default fake embedding: texts sharing words get similar vectors.
    static std::vector<float> bagOfWords( const QString& text );

    // Answers in order; when empty, chat answers "OK" and decide picks the first label.
    void queueChat( ChatResult result );
    void queueDecide( DecideResult result );
    void queueEmbed( EmbedResult result );
    const std::vector<EmbedRequest>& embedRequests() const
    {
        return embedRequests_;
    }
    void setSynchronous( bool synchronous )
    {
        synchronous_ = synchronous;
    }

    const std::vector<ChatRequest>& chatRequests() const
    {
        return chatRequests_;
    }
    const std::vector<DecideRequest>& decideRequests() const
    {
        return decideRequests_;
    }

private:
    template <typename Result, typename Done>
    Cancel answer( Result result, Done done );

    Capabilities capabilities_;
    bool local_;
    bool synchronous_ = false;
    std::unique_ptr<QObject> context_ = std::make_unique<QObject>();
    // Expires with the provider; a retained Cancel checks it.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>( true );
    std::deque<ChatResult> chatScript_;
    std::deque<DecideResult> decideScript_;
    std::deque<EmbedResult> embedScript_;
    std::vector<ChatRequest> chatRequests_;
    std::vector<DecideRequest> decideRequests_;
    std::vector<EmbedRequest> embedRequests_;
};

} // namespace cilogg::ai
