#include "aiaskdock.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>
#include <QTextBrowser>
#include <QUrl>
#include <QVBoxLayout>

#include "aiask.h"
#include "aiembedservice.h"
#include "aisearch.h"
#include "aiservice.h"

using namespace cilogg::ai;

namespace {
constexpr int EntryIdRole = Qt::UserRole + 1;
const QString LineScheme = QStringLiteral( "cilogg-line" );

std::vector<quint64> numbers( const QVariant& value )
{
    std::vector<quint64> result;
    for ( const auto& item : value.toList() ) {
        result.push_back( item.toULongLong() );
    }
    return result;
}

QString redactionText( const QVariantMap& redactions )
{
    QStringList parts;
    for ( auto it = redactions.begin(); it != redactions.end(); ++it ) {
        parts.append( QStringLiteral( "%1 %2" ).arg( it.value().toInt() ).arg( it.key() ) );
    }
    return parts.isEmpty() ? AiAskDock::tr( "nothing redacted" )
                           : AiAskDock::tr( "redacted: %1" ).arg( parts.join( ", " ) );
}

// A search proposal for review: the pattern and its options, what the model says it finds, and
// whether it compiles and what it matched among the lines that were sent.
QString proposalHtml( const QVariantMap& proposal )
{
    QStringList options;
    options << ( proposal.value( "regex" ).toBool() ? AiAskDock::tr( "regular expression" )
                                                    : AiAskDock::tr( "plain text" ) );
    if ( proposal.value( "boolean" ).toBool() ) {
        options << AiAskDock::tr( "boolean combination" );
    }
    options << ( proposal.value( "caseSensitive" ).toBool() ? AiAskDock::tr( "case sensitive" )
                                                            : AiAskDock::tr( "ignore case" ) );
    if ( proposal.value( "exclude" ).toBool() ) {
        options << AiAskDock::tr( "lines that do not match" );
    }
    options << proposal.value( "matchMode" ).toString();
    QString html = AiAskDock::tr( "<p>Proposed search:</p><pre>%1</pre><p><i>%2</i></p>" )
                       .arg( proposal.value( "pattern" ).toString().toHtmlEscaped(),
                             options.join( ", " ).toHtmlEscaped() );
    const auto explanation = proposal.value( "explanation" ).toString();
    if ( !explanation.isEmpty() ) {
        html += QStringLiteral( "<p>%1</p>" ).arg( explanation.toHtmlEscaped() );
    }
    if ( !proposal.value( "valid" ).toBool() ) {
        html += AiAskDock::tr( "<p><b>Not a valid search:</b> %1</p>" )
                    .arg( proposal.value( "validationError" ).toString().toHtmlEscaped() );
        return html;
    }
    QStringList lines;
    for ( const auto& line : proposal.value( "matchedLines" ).toList() ) {
        lines << QStringLiteral( "L%1" ).arg( line.toULongLong() );
    }
    html += AiAskDock::tr( "<p>Matches %1 of the %2 lines sent%3.</p>" )
                .arg( proposal.value( "sampleMatches" ).toInt() )
                .arg( proposal.value( "sampleLines" ).toInt() )
                .arg( lines.isEmpty() ? QString{}
                                      : QStringLiteral( ": " ) + lines.join( ", " ).toHtmlEscaped() );
    return html;
}

// Similar lines (#351): each hit is a distinct line text with its score and the lines that hold
// it, linked; the stored list of lines is cut, the count is not.
QString similarHtml( const QVariantMap& similar )
{
    const auto hits = similar.value( "hits" ).toList();
    QString html = AiAskDock::tr( "<p>%1 similar texts among %2 distinct texts of %3 lines.</p>" )
                       .arg( hits.size() )
                       .arg( similar.value( "indexTexts" ).toULongLong() )
                       .arg( similar.value( "indexedLines" ).toULongLong() );
    if ( similar.value( "partial" ).toBool() ) {
        html += QStringLiteral( "<p><i>%1</i></p>" )
                    .arg( similar.value( "partialNote" ).toString().toHtmlEscaped() );
    }
    html += QStringLiteral( "<ol>" );
    for ( const auto& value : hits ) {
        const auto hit = value.toMap();
        QStringList links;
        for ( const auto& line : hit.value( "lines" ).toList() ) {
            links << QStringLiteral( "<a href=\"%1:%2\">L%2</a>" )
                         .arg( LineScheme )
                         .arg( line.toULongLong() );
        }
        const auto total = hit.value( "lineCount" ).toULongLong();
        if ( total > static_cast<quint64>( links.size() ) ) {
            links << AiAskDock::tr( "%1 more" ).arg( total - static_cast<quint64>( links.size() ) );
        }
        // One multi-argument arg(): a "%2" inside a log line is not substituted again.
        html += QStringLiteral( "<li><code>%1</code> <i>(%2)</i><br>%3</li>" )
                    .arg( hit.value( "text" ).toString().toHtmlEscaped(),
                          QString::number( hit.value( "score" ).toDouble(), 'f', 3 ),
                          links.join( QStringLiteral( ", " ) ) );
    }
    html += QStringLiteral( "</ol>" );
    return html;
}

QString indexSummary( const QVariantMap& status )
{
    const auto state = status.value( "state" ).toString();
    if ( state == QLatin1String( "building" ) ) {
        const auto phase = status.value( "phase" ).toString();
        if ( phase == QLatin1String( "embedding" ) ) {
            return AiAskDock::tr( "Index: embedding %1 of %2 distinct texts..." )
                .arg( status.value( "embeddedTexts" ).toULongLong() )
                .arg( status.value( "texts" ).toULongLong() );
        }
        return AiAskDock::tr( "Index: %1 (%2 of %3 lines)..." )
            .arg( phase )
            .arg( status.value( "scannedLines" ).toULongLong() )
            .arg( status.value( "totalLines" ).toULongLong() );
    }
    if ( state == QLatin1String( "ready" ) || state == QLatin1String( "stale" ) ) {
        auto text = AiAskDock::tr( "Index: %1 distinct texts of %2 lines, %3, built %4." )
                        .arg( status.value( "texts" ).toULongLong() )
                        .arg( status.value( "totalLines" ).toULongLong() )
                        .arg( status.value( "indexModel" ).toString(),
                              status.value( "builtUtc" ).toString() );
        if ( status.value( "partial" ).toBool() ) {
            text += QLatin1Char( ' ' ) + status.value( "partialNote" ).toString();
        }
        if ( state == QLatin1String( "stale" ) ) {
            text += QLatin1Char( ' ' )
                    + AiAskDock::tr( "Out of date (%1): build it again." )
                          .arg( status.value( "staleReason" ).toString() );
        }
        if ( status.contains( "lastBuild" ) ) {
            text += QLatin1Char( ' ' )
                    + AiAskDock::tr( "The last rebuild %1: %2" )
                          .arg( status.value( "lastBuild" ).toString(),
                                status.value( "lastBuildError" ).toString() );
        }
        return text;
    }
    if ( state == QLatin1String( "failed" ) || state == QLatin1String( "cancelled" ) ) {
        return AiAskDock::tr( "Index %1: %2" ).arg( state, status.value( "error" ).toString() );
    }
    return AiAskDock::tr( "This file has no index yet. Build it to find similar lines; the lines "
                          "go only to the embedding model set in Preferences > AI (model %1)." )
        .arg( status.value( "model" ).toString() );
}
} // namespace

AiAskDock::AiAskDock( QWidget* parent, Executor execute, LineOpener openLine, CurrentTab currentTab,
                      NeverSend setNeverSend )
    : QDockWidget( tr( "Ask AI" ), parent )
    , execute_( std::move( execute ) )
    , openLine_( std::move( openLine ) )
    , currentTab_( std::move( currentTab ) )
    , setNeverSend_( std::move( setNeverSend ) )
{
    setObjectName( QStringLiteral( "aiAskDock" ) );
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout( content );

    auto* modeRow = new QHBoxLayout;
    mode_ = new QComboBox;
    mode_->setObjectName( QStringLiteral( "aiAskMode" ) );
    mode_->addItem( tr( "Answer a question" ), kind::Ask );
    mode_->addItem( tr( "Find lines (proposes a search)" ), kind::Search );
    mode_->addItem( tr( "Similar lines (local index)" ), kind::Similar );
    modeRow->addWidget( new QLabel( tr( "Mode:" ) ) );
    modeRow->addWidget( mode_ );
    modeRow->addStretch();
    layout->addLayout( modeRow );

    question_ = new QPlainTextEdit;
    question_->setObjectName( QStringLiteral( "aiAskQuestion" ) );
    question_->setPlaceholderText( tr( "Ask about the log, e.g. \"Why did the modem reset?\"" ) );
    question_->setMaximumHeight( 70 );
    layout->addWidget( question_ );

    auto* scopeRow = new QHBoxLayout;
    scope_ = new QComboBox;
    scope_->setObjectName( QStringLiteral( "aiAskScope" ) );
    scope_->addItem( tr( "Selected lines" ), scope::Selection );
    scope_->addItem( tr( "Visible lines" ), scope::Visible );
    scope_->addItem( tr( "Whole tab" ), scope::Tab );
    scope_->addItem( tr( "Search results" ), scope::Search );
    scopeLabel_ = new QLabel( tr( "About:" ) );
    scopeRow->addWidget( scopeLabel_ );
    scopeRow->addWidget( scope_ );
    previewButton_ = new QPushButton( tr( "Preview" ) );
    previewButton_->setObjectName( QStringLiteral( "aiAskPreview" ) );
    scopeRow->addWidget( previewButton_ );
    neverSend_ = new QCheckBox( tr( "Never send this tab" ) );
    neverSend_->setObjectName( QStringLiteral( "aiAskNeverSend" ) );
    scopeRow->addWidget( neverSend_ );
    scopeRow->addStretch();
    layout->addLayout( scopeRow );

    indexRow_ = new QWidget;
    auto* indexLayout = new QHBoxLayout( indexRow_ );
    indexLayout->setContentsMargins( 0, 0, 0, 0 );
    buildIndexButton_ = new QPushButton( tr( "Build index" ) );
    buildIndexButton_->setObjectName( QStringLiteral( "aiAskBuildIndex" ) );
    buildIndexButton_->setToolTip( tr( "Embed the distinct line texts of this file with the "
                                       "embedding model, redacted, and keep the index on disk." ) );
    cancelIndexButton_ = new QPushButton( tr( "Stop" ) );
    cancelIndexButton_->setObjectName( QStringLiteral( "aiAskCancelIndex" ) );
    deleteIndexButton_ = new QPushButton( tr( "Delete index" ) );
    deleteIndexButton_->setObjectName( QStringLiteral( "aiAskDeleteIndex" ) );
    indexLayout->addWidget( buildIndexButton_ );
    indexLayout->addWidget( cancelIndexButton_ );
    indexLayout->addWidget( deleteIndexButton_ );
    indexLayout->addStretch();
    indexRow_->setVisible( false );
    layout->addWidget( indexRow_ );

    summary_ = new QLabel;
    summary_->setObjectName( QStringLiteral( "aiAskSummary" ) );
    summary_->setWordWrap( true );
    layout->addWidget( summary_ );

    auto* splitter = new QSplitter( Qt::Vertical );
    sentText_ = new QPlainTextEdit;
    sentText_->setObjectName( QStringLiteral( "aiAskSentText" ) );
    sentText_->setReadOnly( true );
    sentText_->setLineWrapMode( QPlainTextEdit::NoWrap );
    sentText_->setToolTip( tr( "Exactly the log text Send would send, after redaction." ) );
    splitter->addWidget( sentText_ );
    answer_ = new QTextBrowser;
    answer_->setObjectName( QStringLiteral( "aiAskAnswer" ) );
    answer_->setOpenLinks( false );
    splitter->addWidget( answer_ );
    history_ = new QListWidget;
    history_->setObjectName( QStringLiteral( "aiAskHistory" ) );
    splitter->addWidget( history_ );
    layout->addWidget( splitter, 1 );

    auto* buttons = new QHBoxLayout;
    sendButton_ = new QPushButton( tr( "Send" ) );
    sendButton_->setObjectName( QStringLiteral( "aiAskSend" ) );
    sendButton_->setEnabled( false );
    cancelButton_ = new QPushButton( tr( "Cancel" ) );
    cancelButton_->setObjectName( QStringLiteral( "aiAskCancel" ) );
    cancelButton_->setEnabled( false );
    openLabButton_ = new QPushButton( tr( "Open in Regex Lab" ) );
    openLabButton_->setObjectName( QStringLiteral( "aiAskOpenLab" ) );
    openLabButton_->setToolTip(
        tr( "Put the proposed search into Regex Lab, to run, check and apply it there." ) );
    runSearchButton_ = new QPushButton( tr( "Search" ) );
    runSearchButton_->setObjectName( QStringLiteral( "aiAskRunSearch" ) );
    runSearchButton_->setToolTip( tr( "Run the proposed search in its tab." ) );
    for ( auto* button : { openLabButton_, runSearchButton_ } ) {
        button->setEnabled( false );
        button->setVisible( false );
    }
    buttons->addWidget( openLabButton_ );
    buttons->addWidget( runSearchButton_ );
    buttons->addStretch();
    buttons->addWidget( sendButton_ );
    buttons->addWidget( cancelButton_ );
    layout->addLayout( buttons );
    setWidget( content );

    connect( previewButton_, &QPushButton::clicked, this, &AiAskDock::refreshPreview );
    connect( scope_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             [ this ] { refreshPreview(); } );
    connect( question_, &QPlainTextEdit::textChanged, this, [ this ] {
        sendButton_->setEnabled( previewSendable_ && !question_->toPlainText().trimmed().isEmpty() );
    } );
    connect( buildIndexButton_, &QPushButton::clicked, this,
             [ this ] { indexCommand( QStringLiteral( "build" ) ); } );
    connect( cancelIndexButton_, &QPushButton::clicked, this,
             [ this ] { indexCommand( QStringLiteral( "cancel" ) ); } );
    connect( deleteIndexButton_, &QPushButton::clicked, this,
             [ this ] { indexCommand( QStringLiteral( "delete" ) ); } );
    // Build progress, a finished or failed build: the state of the previewed tab's file.
    connect( &AiEmbeddings::instance(), &AiEmbeddings::indexChanged, this, [ this ]( const QString& ) {
        if ( isVisible() && similarMode() ) {
            refreshIndex();
        }
    } );
    connect( neverSend_, &QCheckBox::clicked, this, [ this ]( bool checked ) {
        // The flag is for the tab the preview shows, not whichever tab became current since.
        setNeverSend_( previewTabId_.isEmpty() ? currentTab_() : previewTabId_, checked );
        refreshPreview();
    } );
    connect( sendButton_, &QPushButton::clicked, this, &AiAskDock::send );
    connect( cancelButton_, &QPushButton::clicked, this, &AiAskDock::cancel );
    connect( mode_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             [ this ] { modeChanged(); } );
    connect( openLabButton_, &QPushButton::clicked, this, [ this ] {
        const auto result = openProposalInLab();
        if ( !result.ok() ) {
            summary_->setText( result.message );
        }
    } );
    connect( runSearchButton_, &QPushButton::clicked, this, [ this ] {
        const auto result = runProposalSearch();
        if ( !result.ok() ) {
            summary_->setText( result.message );
        }
    } );
    connect( answer_, &QTextBrowser::anchorClicked, this, [ this ]( const QUrl& url ) {
        if ( url.scheme() != LineScheme ) {
            return;
        }
        // The opener checks that the cited line still belongs to the log as it was sent.
        const auto note = openLine_( shownId_, url.path().toULongLong() );
        if ( !note.isEmpty() ) {
            summary_->setText( note );
        }
    } );
    connect( history_, &QListWidget::currentItemChanged, this, [ this ]( QListWidgetItem* item ) {
        if ( item ) {
            showEntry( item->data( EntryIdRole ).toString() );
        }
    } );
    connect( &AiService::instance(), &AiService::historyChanged, this, &AiAskDock::entryChanged );
    // While hidden the panel follows no tab: shown again (Tools > Ask AI, a context menu, a
    // restored layout), it previews the tab that is current now, so Send never targets the tab
    // it showed before, and lists the stored answers, including those of earlier sessions.
    connect( this, &QDockWidget::visibilityChanged, this, [ this ]( bool visible ) {
        if ( visible ) {
            refreshPreview();
            refreshHistory();
        }
    } );
}

CommanderAction AiAskDock::askAction() const
{
    const auto mode = mode_->currentData();
    return mode == kind::Search    ? CommanderAction::AiSearch
           : mode == kind::Similar ? CommanderAction::AiSimilar
                                   : CommanderAction::AiAsk;
}

bool AiAskDock::similarMode() const
{
    return mode_->currentData() == kind::Similar;
}

void AiAskDock::modeChanged()
{
    const bool similar = similarMode();
    // Similar lines need no scope and no preview: only the query text goes out, redacted.
    for ( QWidget* widget : std::initializer_list<QWidget*>{ scopeLabel_, scope_, previewButton_,
                                                             neverSend_, sentText_ } ) {
        widget->setVisible( !similar );
    }
    indexRow_->setVisible( similar );
    if ( similar ) {
        question_->setPlaceholderText(
            tr( "A log line or a description, e.g. \"connection lost to the server\"" ) );
        refreshPreview();
        return;
    }
    const bool search = askAction() == CommanderAction::AiSearch;
    question_->setPlaceholderText(
        search ? tr( "Describe the lines to find, e.g. \"the socket closes right after a failed "
                     "send\"" )
               : tr( "Ask about the log, e.g. \"Why did the modem reset?\"" ) );
    // The sample lines show the model the log's format: the visible lines by default.
    const auto visible = scope_->findData( scope::Visible );
    if ( search && scope_->currentData() == scope::Selection && visible >= 0 ) {
        scope_->setCurrentIndex( visible ); // previews
        return;
    }
    refreshPreview();
}

CommanderRequest AiAskDock::request( CommanderAction action, const QVariantMap& arguments ) const
{
    CommanderRequest result;
    result.action = action;
    result.analysisArguments = arguments;
    result.origin = CommanderOriginGui;
    return result;
}

void AiAskDock::prepare( const QString& kind )
{
    const auto index = scope_->findData( kind );
    show();
    raise();
    if ( index >= 0 && index != scope_->currentIndex() ) {
        scope_->setCurrentIndex( index ); // previews
    }
    else {
        refreshPreview();
    }
    refreshHistory();
    question_->setFocus();
}

void AiAskDock::prepareSimilar( quint64 line )
{
    show();
    raise();
    const auto index = mode_->findData( kind::Similar );
    if ( index >= 0 && index != mode_->currentIndex() ) {
        mode_->setCurrentIndex( index ); // refreshes the index state
    }
    else {
        refreshIndex();
    }
    refreshHistory();
    question_->setFocus();
    if ( line == 0 ) {
        return;
    }
    if ( indexState_ != QLatin1String( "ready" ) ) {
        summary_->setText( tr( "Build the index of this file first, then look for lines similar "
                               "to line %1." )
                               .arg( line )
                           + QLatin1Char( ' ' ) + summary_->text() );
        return;
    }
    findSimilar( { { "line", QVariant::fromValue( line ) } } );
}

void AiAskDock::refreshIndex()
{
    previewSendable_ = false;
    sendButton_->setEnabled( false );
    previewTabId_ = currentTab_();
    CommanderRequest status = request( CommanderAction::AiIndex, {} );
    status.tabId = previewTabId_;
    const auto result = execute_( status );
    const auto& payload = result.payload;
    indexState_ = result.ok() ? payload.value( "state" ).toString() : QString{};
    const bool building = indexState_ == QLatin1String( "building" );
    const bool stored
        = indexState_ == QLatin1String( "ready" ) || indexState_ == QLatin1String( "stale" );
    buildIndexButton_->setText( stored ? tr( "Rebuild index" ) : tr( "Build index" ) );
    buildIndexButton_->setEnabled( result.ok() && !building && payload.value( "enabled" ).toBool() );
    cancelIndexButton_->setEnabled( building );
    deleteIndexButton_->setEnabled( stored );
    if ( !result.ok() ) {
        summary_->setText( result.message );
        return;
    }
    summary_->setText( payload.value( "enabled" ).toBool()
                           ? indexSummary( payload )
                           : tr( "No embedding model is set (Preferences > AI)." ) );
    previewSendable_ = indexState_ == QLatin1String( "ready" );
    sendButton_->setEnabled( previewSendable_ && !question_->toPlainText().trimmed().isEmpty() );
}

void AiAskDock::indexCommand( const QString& action )
{
    CommanderRequest command = request( CommanderAction::AiIndex, { { "action", action } } );
    command.tabId = previewTabId_.isEmpty() ? currentTab_() : previewTabId_;
    const auto result = execute_( command );
    refreshIndex();
    if ( !result.ok() ) {
        summary_->setText( result.message + QLatin1Char( ' ' ) + summary_->text() );
    }
}

void AiAskDock::findSimilar( const QVariantMap& arguments )
{
    CommanderRequest similar = request( CommanderAction::AiSimilar, arguments );
    similar.tabId = previewTabId_;
    const auto result = execute_( similar );
    if ( !result.ok() ) {
        summary_->setText( result.message + QLatin1Char( ' ' ) + summary_->text() );
        return;
    }
    refreshHistory();
    showEntry( result.payload.value( "id" ).toString() );
}

void AiAskDock::refreshPreview()
{
    if ( similarMode() ) {
        refreshIndex();
        return;
    }
    previewSendable_ = false;
    previewDigest_.clear();
    sendButton_->setEnabled( false );
    previewTabId_ = currentTab_();
    CommanderRequest preview = request(
        askAction(),
        { { "question", question_->toPlainText() }, { "scope", scope_->currentData() } } );
    preview.tabId = previewTabId_;
    const auto result = execute_( preview );
    const auto reason = result.payload.value( "reason" ).toString();
    neverSend_->setChecked( reason == QLatin1String( "never_send" ) );
    neverSend_->setEnabled( !previewTabId_.isEmpty() );
    if ( !result.ok() ) {
        summary_->setText( result.message.isEmpty() ? reason : result.message );
        sentText_->clear();
        return;
    }
    const auto& payload = result.payload;
    const auto sent = payload.value( "sentLines" ).toULongLong();
    auto text = tr( "%1: %2 of %3 lines, %4 bytes, %5. Provider: %6." )
                    .arg( payload.value( "tabName" ).toString() )
                    .arg( sent )
                    .arg( payload.value( "totalLines" ).toULongLong() )
                    .arg( payload.value( "bytes" ).toLongLong() )
                    .arg( redactionText( payload.value( "redactions" ).toMap() ),
                          payload.value( "provider" ).toString() );
    if ( payload.value( "partial" ).toBool() ) {
        text += QLatin1Char( ' ' ) + payload.value( "partialNote" ).toString();
    }
    summary_->setText( text );
    sentText_->setPlainText( payload.value( "text" ).toString() );
    previewDigest_ = payload.value( "digest" ).toString();
    previewSendable_ = sent > 0;
    sendButton_->setEnabled( previewSendable_ && !question_->toPlainText().trimmed().isEmpty() );
}

void AiAskDock::send()
{
    if ( similarMode() ) {
        findSimilar( { { "text", question_->toPlainText() } } );
        return;
    }
    CommanderRequest ask = request( askAction(),
                                    { { "question", question_->toPlainText() },
                                      { "scope", scope_->currentData() },
                                      { "send", true },
                                      { "digest", previewDigest_ } } );
    ask.tabId = previewTabId_;
    const auto result = execute_( ask );
    if ( !result.ok() ) {
        if ( result.payload.value( "reason" ) == QLatin1String( "preview_changed" ) ) {
            refreshPreview(); // show what would be sent now; the user presses Send again
        }
        summary_->setText( result.message + QLatin1Char( ' ' ) + summary_->text() );
        return;
    }
    refreshHistory();
    showEntry( result.payload.value( "id" ).toString() );
}

void AiAskDock::cancel()
{
    if ( !shownId_.isEmpty() ) {
        execute_( request( CommanderAction::AiCancel, { { "id", shownId_ } } ) );
    }
}

void AiAskDock::refreshHistory()
{
    const auto entries
        = execute_( request( CommanderAction::AiHistory, { { "limit", AiHistory::MaxEntries } } ) )
              .payload.value( "entries" )
              .toList();
    const QSignalBlocker blocker( history_ );
    history_->clear();
    for ( const auto& value : entries ) {
        const auto entry = value.toMap();
        const auto entryKind = entry.value( "kind" );
        const auto label = entryKind == kind::Search    ? tr( "[%1, find] %2 - %3" )
                           : entryKind == kind::Similar ? tr( "[%1, similar] %2 - %3" )
                                                        : QStringLiteral( "[%1] %2 - %3" );
        auto* item = new QListWidgetItem( label.arg( entry.value( "state" ).toString(),
                                                     entry.value( "tabName" ).toString(),
                                                     entry.value( "question" ).toString() ) );
        item->setData( EntryIdRole, entry.value( "id" ) );
        history_->addItem( item );
        if ( entry.value( "id" ).toString() == shownId_ ) {
            history_->setCurrentItem( item );
        }
    }
}

void AiAskDock::showEntry( const QString& id )
{
    shownId_ = id;
    const auto entry = execute_( request( CommanderAction::AiHistory, { { "id", id } } ) )
                           .payload.value( "entry" )
                           .toMap();
    const auto state = entry.value( "state" ).toString();
    cancelButton_->setEnabled( state == QLatin1String( "running" ) );
    const bool isSearch = entry.value( "kind" ) == kind::Search;
    const auto proposal = entry.value( "proposal" ).toMap();
    shownTabId_ = entry.value( "tabId" ).toString();
    // Without its tab a proposal would run on whichever tab is current: it is not offered.
    shownProposal_ = state == QLatin1String( "completed" ) && proposal.value( "valid" ).toBool()
                             && !shownTabId_.isEmpty()
                         ? proposal
                         : QVariantMap{};
    for ( auto* button : { openLabButton_, runSearchButton_ } ) {
        button->setVisible( isSearch );
        button->setEnabled( !shownProposal_.isEmpty() );
    }
    if ( entry.value( "kind" ) == kind::Similar ) {
        const auto similar = entry.value( "similar" ).toMap();
        const auto origin = similar.value( "origin" ).toString();
        const auto queryText = entry.value( "question" ).toString();
        const auto title = origin == QLatin1String( "text" )
                               ? tr( "Similar to: %1" ).arg( queryText )
                               : tr( "Similar to %1: %2" ).arg( origin, queryText );
        QString html = QStringLiteral( "<p><b>%1</b><br><i>%2, %3</i></p>" )
                           .arg( title.toHtmlEscaped(),
                                 entry.value( "tabName" ).toString().toHtmlEscaped(),
                                 entry.value( "provider" ).toString().toHtmlEscaped() );
        if ( state == QLatin1String( "running" ) ) {
            html += tr( "Waiting for the embedding model..." );
        }
        else if ( state == QLatin1String( "completed" ) ) {
            html += similarHtml( similar );
        }
        else {
            html += tr( "No result (%1): %2" )
                        .arg( state.toHtmlEscaped(),
                              entry.value( "error" ).toString().toHtmlEscaped() );
        }
        answer_->setHtml( html );
        return;
    }
    QString html = QStringLiteral( "<p><b>%1</b><br><i>%2, %3 of %4 lines, %5</i></p>" )
                       .arg( entry.value( "question" ).toString().toHtmlEscaped(),
                             entry.value( "tabName" ).toString().toHtmlEscaped(),
                             QString::number( entry.value( "sentLineCount" ).toULongLong() ),
                             QString::number( entry.value( "totalLines" ).toULongLong() ),
                             entry.value( "provider" ).toString().toHtmlEscaped() );
    // What this answer was based on, not what the panel previews now: an answer about a cut
    // scope (size cap, a search stopped at its match limit) says so.
    if ( entry.value( "partial" ).toBool() ) {
        const auto note = entry.value( "partialNote" ).toString();
        html += QStringLiteral( "<p><i>%1</i></p>" )
                    .arg( ( note.isEmpty() ? tr( "Partial: not every line of the scope was sent." )
                                           : note )
                              .toHtmlEscaped() );
    }
    if ( state == QLatin1String( "running" ) ) {
        html += tr( "Waiting for the answer..." );
    }
    else if ( state == QLatin1String( "completed" ) && isSearch ) {
        html += proposalHtml( proposal );
    }
    else if ( state == QLatin1String( "completed" ) ) {
        html += answerHtml( entry.value( "answer" ).toString(),
                            numbers( entry.value( "sentLines" ) ) );
    }
    else {
        html += tr( "No answer (%1): %2" )
                    .arg( state.toHtmlEscaped(), entry.value( "error" ).toString().toHtmlEscaped() );
        // A search answer that is no proposal: what the model wrote instead.
        const auto written = entry.value( "answer" ).toString();
        if ( isSearch && !written.isEmpty() ) {
            html += tr( "<p>The model wrote:</p><pre>%1</pre>" ).arg( written.toHtmlEscaped() );
        }
    }
    answer_->setHtml( html );
}

void AiAskDock::entryChanged( const QString& id )
{
    refreshHistory();
    if ( id == shownId_ ) {
        showEntry( id );
    }
}

CommanderResult AiAskDock::openProposalInLab()
{
    if ( shownProposal_.isEmpty() ) {
        return { CommanderResultCode::InvalidRequest,
                 tr( "No valid search proposal is shown." ),
                 { { "reason", QStringLiteral( "no_proposal" ) } } };
    }
    // Only the draft changes: the Lab runs it on the proposal's tab when the user presses Run,
    // and nothing reaches the tab's search before Apply.
    CommanderRequest lab;
    lab.action = CommanderAction::SetRegexLab;
    lab.origin = CommanderOriginGui;
    lab.definitionPayload = {
        { "pattern", shownProposal_.value( "pattern" ).toString() },
        { "source", QStringLiteral( "tab:%1" ).arg( shownTabId_ ) },
        { "scope", QStringLiteral( "whole_file" ) },
        { "options",
          QVariantMap{ { "caseSensitive", shownProposal_.value( "caseSensitive" ).toBool() },
                       { "boolean", shownProposal_.value( "boolean" ).toBool() },
                       { "plainText", !shownProposal_.value( "regex" ).toBool() },
                       { "exclude", shownProposal_.value( "exclude" ).toBool() },
                       { "matchMode", shownProposal_.value( "matchMode" ).toString() } } },
        { "visible", true } };
    return execute_( lab );
}

CommanderResult AiAskDock::runProposalSearch()
{
    if ( shownProposal_.isEmpty() ) {
        return { CommanderResultCode::InvalidRequest,
                 tr( "No valid search proposal is shown." ),
                 { { "reason", QStringLiteral( "no_proposal" ) } } };
    }
    CommanderRequest search;
    search.action = CommanderAction::Search;
    search.origin = CommanderOriginGui;
    search.tabId = shownTabId_;
    search.searchText = shownProposal_.value( "pattern" ).toString();
    search.searchUseRegex = shownProposal_.value( "regex" ).toBool();
    search.searchUseBoolean = shownProposal_.value( "boolean" ).toBool();
    search.searchCaseSensitive = shownProposal_.value( "caseSensitive" ).toBool();
    search.searchInverseMatch = shownProposal_.value( "exclude" ).toBool();
    search.matchMode = shownProposal_.value( "matchMode" ).toString();
    return execute_( search );
}

QVariantMap AiAskDock::state() const
{
    return { { "visible", isVisible() },
             { "mode", mode_->currentData() },
             { "proposal", shownProposal_ },
             { "scope", scope_->currentData() },
             { "question", question_->toPlainText() },
             { "summary", summary_->text() },
             { "sendEnabled", sendButton_->isEnabled() },
             { "previewTabId", previewTabId_ },
             { "indexState", indexState_ },
             { "shownId", shownId_ } };
}
