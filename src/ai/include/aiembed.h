#pragma once

// Semantic search with local embeddings (#351, #266 item 4): the parts without networking or GUI.
// Lines are grouped by their shape (numbers, hex and times masked) so each distinct message is
// embedded once; the vectors are kept as int8 in a per-file index on this PC and ranked by cosine
// similarity against a query vector.

#include <QDateTime>
#include <QHash>
#include <QString>
#include <QVariantMap>

#include <optional>
#include <vector>

namespace cilogg::ai {

// The shape of a line: hex runs, numbers, times and dates masked, whitespace collapsed, lower case.
// Two lines with the same shape are the same message for the index.
QString normalizeForEmbedding( const QString& line );

// The texts a model expects before a query and before a document (e.g. nomic-embed-text wants
// "search_query: " and "search_document: "). Empty for models that need none.
struct EmbeddingPrefixes {
    QString query;
    QString document;
};
EmbeddingPrefixes embeddingPrefixes( const QString& model );

// One distinct message: the first line with that shape (as it is sent and shown), the first
// MaxStoredLines lines that have the shape and how many lines have it.
struct LineGroup {
    QString text;
    std::vector<quint64> lines; // 1-based, ascending
    quint64 lineCount = 0;
};

// Groups lines by shape, up to `maxGroups` distinct shapes; lines of a new shape after that are
// counted as skipped.
class LineGrouper {
public:
    static constexpr int DefaultMaxGroups = 100000;
    // A longer line is cut before it is sent: embedding models take a few hundred tokens (e5
    // models 512), and one input over the model's context fails its whole batch.
    static constexpr int MaxTextChars = 500;
    // Line numbers kept per distinct text; the count goes on. A message repeated millions of
    // times must not cost gigabytes.
    static constexpr size_t MaxStoredLines = 1000;
    // Line numbers kept in all: past it, only the counts go on (the index, its file and its load
    // stay a few tens of megabytes).
    static constexpr quint64 MaxStoredLinesTotal = 5000000;

    explicit LineGrouper( int maxGroups = DefaultMaxGroups,
                          quint64 maxStoredTotal = MaxStoredLinesTotal );
    void add( quint64 lineNumber, const QString& text );

    bool capped() const
    {
        return skippedLines_ > 0;
    }
    quint64 skippedLines() const
    {
        return skippedLines_;
    }
    quint64 groupedLines() const
    {
        return groupedLines_;
    }
    std::vector<LineGroup> take();

private:
    int maxGroups_;
    quint64 maxStoredTotal_;
    quint64 storedLines_ = 0;
    QHash<QByteArray, int> byShape_; // SHA-1 of the shape -> group
    std::vector<LineGroup> groups_;
    quint64 skippedLines_ = 0;
    quint64 groupedLines_ = 0;
};

// A unit vector as int8: values[i] * scale is component i. Empty when the vector is zero or empty.
struct QuantizedVector {
    std::vector<qint8> values;
    float scale = 0.0f;
};
QuantizedVector quantize( const std::vector<float>& vector );

struct VectorEntry {
    QString text;
    QuantizedVector vector;
    std::vector<quint64> lines; // the first LineGrouper::MaxStoredLines
    quint64 lineCount = 0;      // all lines with this text
};

// The vector index of one file, as stored on disk.
struct VectorIndex {
    QString model;
    // Where the vectors came from (address and model): the same model name on another server
    // may give vectors of another space.
    QString destination;
    int dimension = 0;
    QString sourcePath;
    // Identifies the file's content when the index was built: another key makes the index stale.
    QString fileKey;
    quint64 totalLines = 0;   // lines in the file
    quint64 groupedLines = 0; // lines that belong to an entry
    bool partial = false;     // the distinct-text cap was reached
    QString partialNote;
    QDateTime builtUtc;
    qint64 buildMs = -1;
    quint32 entryCount = 0; // as the file says; also set when only the header was read
    std::vector<VectorEntry> entries;
};

// Stored under `directory`, one file per source path.
QString vectorIndexFileName( const QString& sourcePath );
bool writeVectorIndex( const QString& path, const VectorIndex& index, QString* error );
// Reads a whole index, or only its header (no entries; entryCount set); nullopt with the reason
// when the file is missing, damaged or of another format version.
std::optional<VectorIndex> readVectorIndex( const QString& path, QString* error,
                                            bool headerOnly = false );

struct SimilarHit {
    int entry = -1;
    float score = 0.0f; // cosine similarity, -1..1
};
// The `limit` entries closest to `query` (any length; normalized here), best first, with a score
// of at least `minScore`. Empty when the query's dimension differs from the index's.
std::vector<SimilarHit> rankSimilar( const VectorIndex& index, const std::vector<float>& query,
                                     int limit, float minScore = -1.0f );

// A hit as the history and the commands report it: text, score, line count and the first
// `maxLines` line numbers.
QVariantMap hitToVariantMap( const VectorIndex& index, const SimilarHit& hit, int maxLines );

} // namespace cilogg::ai
