#pragma once

#include "aiprovider.h"

#include <QByteArray>
#include <QJsonObject>
#include <QPointer>

class QNetworkAccessManager;
class QNetworkReply;
class QNetworkProxy;

namespace cilogg::ai {

// Wire formats, kept free of networking so tests can check them byte for byte.
namespace wire {
constexpr auto CloudAnthropicVersion = "2026-10-21";
// Local Anthropic-compatible servers implement the long-standing version.
constexpr auto LocalAnthropicVersion = "2023-06-01";

QJsonObject anthropicBody( const ChatRequest& request, const QString& model, int maxTokens,
                           bool cloud );
QJsonObject openAiBody( const ChatRequest& request, const QString& model, int maxTokens );
QJsonObject systemOneBody( const DecideRequest& request, const QString& model );

ChatResult parseAnthropicReply( const QByteArray& body );
ChatResult parseOpenAiReply( const QByteArray& body );
DecideResult parseSystemOneReply( const DecideRequest& request, const QByteArray& body );

// POST /v1/embeddings (#351): {model, input:[...], encoding_format:"float"}.
QJsonObject embeddingsBody( const EmbedRequest& request, const QString& model );
// One vector per input, ordered by "index"; every vector has the same, non-zero length.
EmbedResult parseEmbeddingsReply( const EmbedRequest& request, const QByteArray& body );

// The "error.message" of an API error body, or empty.
QString errorMessage( const QByteArray& body );
} // namespace wire

// A provider over HTTP: the cloud Anthropic API or a local endpoint speaking the Anthropic or
// OpenAI protocol.
class HttpAiProvider final : public AiProvider {
public:
    HttpAiProvider( ResolvedEndpoint endpoint, QByteArray apiKey, int timeoutSeconds,
                    int maxOutputTokens );
    ~HttpAiProvider() override;

    QString displayName() const override;
    Capabilities capabilities() const override
    {
        return endpoint_.capabilities;
    }
    bool isLocal() const override
    {
        return endpoint_.loopback;
    }

    Cancel chat( const ChatRequest& request, ChatDone done ) override;
    Cancel decide( const DecideRequest& request, DecideDone done ) override;
    Cancel embed( const EmbedRequest& request, EmbedDone done ) override;

    // The proxy requests use: NoProxy for a loopback endpoint.
    QNetworkProxy proxy() const;

    // A reply longer than this is aborted: a faulty endpoint must not fill the memory.
    static constexpr qint64 DefaultMaxReplyBytes = 16 * 1024 * 1024;
    void setMaxReplyBytes( qint64 bytes )
    {
        maxReplyBytes_ = bytes;
    }

    const ResolvedEndpoint& endpoint() const
    {
        return endpoint_;
    }

private:
    using ReplyDone = std::function<void( int status, const QByteArray& body, const QString& error )>;
    Cancel post( const QString& path, const QJsonObject& body, ReplyDone done );

    ResolvedEndpoint endpoint_;
    QByteArray apiKey_;
    int timeoutMs_;
    int maxOutputTokens_;
    qint64 maxReplyBytes_ = DefaultMaxReplyBytes;
    // False once the provider is destroyed: its replies never call back after that.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>( true );
    std::unique_ptr<QNetworkAccessManager> network_;
};

} // namespace cilogg::ai
