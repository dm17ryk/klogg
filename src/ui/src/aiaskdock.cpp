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
    scopeRow->addWidget( new QLabel( tr( "About:" ) ) );
    scopeRow->addWidget( scope_ );
    previewButton_ = new QPushButton( tr( "Preview" ) );
    previewButton_->setObjectName( QStringLiteral( "aiAskPreview" ) );
    scopeRow->addWidget( previewButton_ );
    neverSend_ = new QCheckBox( tr( "Never send this tab" ) );
    neverSend_->setObjectName( QStringLiteral( "aiAskNeverSend" ) );
    scopeRow->addWidget( neverSend_ );
    scopeRow->addStretch();
    layout->addLayout( scopeRow );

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
    connect( neverSend_, &QCheckBox::clicked, this, [ this ]( bool checked ) {
        // The flag is for the tab the preview shows, not whichever tab became current since.
        setNeverSend_( previewTabId_.isEmpty() ? currentTab_() : previewTabId_, checked );
        refreshPreview();
    } );
    connect( sendButton_, &QPushButton::clicked, this, &AiAskDock::send );
    connect( cancelButton_, &QPushButton::clicked, this, &AiAskDock::cancel );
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

void AiAskDock::refreshPreview()
{
    previewSendable_ = false;
    previewDigest_.clear();
    sendButton_->setEnabled( false );
    previewTabId_ = currentTab_();
    CommanderRequest preview = request(
        CommanderAction::AiAsk,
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
    CommanderRequest ask = request( CommanderAction::AiAsk,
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
        auto* item = new QListWidgetItem( QStringLiteral( "[%1] %2 - %3" )
                                              .arg( entry.value( "state" ).toString(),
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
    else if ( state == QLatin1String( "completed" ) ) {
        html += answerHtml( entry.value( "answer" ).toString(),
                            numbers( entry.value( "sentLines" ) ) );
    }
    else {
        html += tr( "No answer (%1): %2" )
                    .arg( state.toHtmlEscaped(), entry.value( "error" ).toString().toHtmlEscaped() );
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

QVariantMap AiAskDock::state() const
{
    return { { "visible", isVisible() },
             { "scope", scope_->currentData() },
             { "question", question_->toPlainText() },
             { "summary", summary_->text() },
             { "sendEnabled", sendButton_->isEnabled() },
             { "previewTabId", previewTabId_ },
             { "shownId", shownId_ } };
}
