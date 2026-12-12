#include "previewmessagetab.h"
#include "previewassembly.h"
#include "previewtree.h"
#include "previewservice.h"
#include "previewdecodersettings.h"
#include <QLineEdit>
#include <QSpinBox>
#include <QPushButton>
#include <QProcess>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <memory>

#include <QComboBox>
#include <QFontMetrics>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QTextOption>
#include <QTreeWidget>
#include <QtGlobal>
#include <QVBoxLayout>
#include <limits>

#include "log.h"
#include "persistentinfo.h"
#include "previewdecodeutils.h"
#include "previewmanager.h"

namespace {
// #291: where the previewer keeps its budgets by route (route key -> {timeoutMs, resultLimitKiB}),
// as JSON; at most RememberedRouteLimit routes, the last used kept.
const char* const RememberedBudgetsKey = "previewer/routeBudgets";
constexpr int RememberedRouteLimit = 256;
constexpr int SnippetLimit = 60;
} // namespace

PreviewMessageTab::PreviewMessageTab( const QString& rawLine,
                                      const QString& initialPreviewNameOrAuto, int tabNumber,
                                      QWidget* parent )
    : PreviewMessageTab( preparePreviewText( rawLine ), initialPreviewNameOrAuto, tabNumber,
                         parent )
{
}

PreviewMessageTab::PreviewMessageTab( const PreparedPreview& prepared,
                                      const QString& initialPreviewNameOrAuto, int tabNumber,
                                      QWidget* parent )
    : QWidget( parent )
    , rawLine_( prepared.text )
    , initialPreviewName_( initialPreviewNameOrAuto )
    , tabNumber_( tabNumber )
    , prepared_( prepared )
{
    buildUi();
    rawLineEdit_->setPlainText( rawLine_ );
    updateRawLineHeight();
    refreshPreviewList();
    connect( &PreviewManager::instance(), &PreviewManager::previewsChanged, this,
             &PreviewMessageTab::refreshPreviewList );
}

PreviewMessageTab::~PreviewMessageTab()
{
    ++revision_;
    if ( process_ )
        PreviewService::cancel( process_ );
}

void PreviewMessageTab::buildUi()
{
    previewTypeCombo_ = new QComboBox( this );
    previewTypeCombo_->setObjectName( "previewDefinition" );
    previewTypeCombo_->setAccessibleName( tr( "Preview definition" ) );
    previewTypeCombo_->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Fixed );

    auto* typeLabel = new QLabel( tr( "Preview type:" ), this );

    auto* headerLayout = new QHBoxLayout();
    headerLayout->addWidget( typeLabel );
    headerLayout->addWidget( previewTypeCombo_, 1 );

    decoderMode_ = new QComboBox( this );
    decoderMode_->setObjectName( "previewDecoderMode" );
    decoderMode_->setAccessibleName( tr( "Decoder mode" ) );
    decoderMode_->addItem( tr( "Automatic (TShark first)" ), "auto" );
    decoderMode_->addItem( tr( "TShark / Lua" ), "tshark" );
    decoderMode_->addItem( tr( "JSON" ), "json" );
    headerLayout->addWidget( decoderMode_ );
    auto* overrides = new QHBoxLayout;
    dissector_ = new QLineEdit( this );
    dissector_->setObjectName( "previewDissector" );
    dissector_->setAccessibleName( tr( "Named dissector override" ) );
    dissector_->setPlaceholderText( tr( "Dissector from route / settings" ) );
    dissector_->setToolTip(
        tr( "Named dissector, for example data, ip or your approved Lua entrypoint" ) );
    inputEncoding_ = new QComboBox( this );
    inputEncoding_->setObjectName( "previewInputEncoding" );
    inputEncoding_->setAccessibleName( tr( "Input encoding override" ) );
    inputEncoding_->addItem( tr( "From carrier / settings" ), "" );
    for ( const auto* encoding : { "utf8", "hex", "base64" } )
        inputEncoding_->addItem( encoding, encoding );
    timeout_ = new QSpinBox( this );
    timeout_->setObjectName( "previewTimeoutMs" );
    timeout_->setAccessibleName( tr( "Preview timeout milliseconds" ) );
    timeout_->setRange( 100, 10000 );
    timeout_->setValue( 3000 );
    timeout_->setSuffix( tr( " ms" ) );
    // The largest TShark/Lua result for a run (#183): raise it to see the rest of a large tree.
    resultLimit_ = new QSpinBox( this );
    resultLimit_->setObjectName( "previewResultLimitKiB" );
    resultLimit_->setAccessibleName( tr( "Largest TShark result in KiB" ) );
    resultLimit_->setToolTip( tr( "The largest TShark / Lua result for a run. A result cut off "
                                  "at it says so; raise it and run again to see the rest." ) );
    resultLimit_->setRange( 128, 4096 );
    resultLimit_->setSingleStep( 128 );
    resultLimit_->setValue( 1024 );
    resultLimit_->setSuffix( tr( " KiB" ) );
    run_ = new QPushButton( tr( "Run / retry" ), this );
    run_->setObjectName( "previewRun" );
    run_->setAccessibleName( tr( "Run preview" ) );
    cancel_ = new QPushButton( tr( "Cancel" ), this );
    cancel_->setObjectName( "previewCancel" );
    cancel_->setAccessibleName( tr( "Cancel preview" ) );
    overrides->addWidget( dissector_, 1 );
    overrides->addWidget( inputEncoding_ );
    overrides->addWidget( timeout_ );
    overrides->addWidget( resultLimit_ );
    overrides->addWidget( run_ );
    overrides->addWidget( cancel_ );
    status_ = new QLabel( this );
    status_->setObjectName( "previewStatus" );
    status_->setAccessibleName( tr( "Preview status" ) );
    status_->setWordWrap( true );
    status_->setTextFormat( Qt::PlainText );

    previewTree_ = new QTreeWidget( this );
    previewTree_->setObjectName( "previewFields" );
    previewTree_->setAccessibleName( tr( "Decoded fields" ) );
    previewTree_->setColumnCount( 5 );
    previewTree_->setHeaderLabels( QStringList() << tr( "Field" ) << tr( "Value" ) << tr( "Raw" )
                                                 << tr( "Offset" ) << tr( "Width" ) );
    previewTree_->setRootIsDecorated( true );
    previewTree_->setHorizontalScrollBarPolicy( Qt::ScrollBarAsNeeded );
    previewTree_->setVerticalScrollBarPolicy( Qt::ScrollBarAsNeeded );
    previewTree_->header()->setSectionResizeMode( QHeaderView::Interactive );
    previewTree_->header()->setStretchLastSection( false );

    rawGroup_ = new QGroupBox( tr( "Raw line" ), this );
    rawGroup_->setCheckable( true );
    rawGroup_->setChecked( false );

    rawLineEdit_ = new QPlainTextEdit( rawGroup_ );
    rawLineEdit_->setReadOnly( true );
    rawLineEdit_->setWordWrapMode( QTextOption::NoWrap );
    rawLineEdit_->setHorizontalScrollBarPolicy( Qt::ScrollBarAsNeeded );
    rawLineEdit_->setVerticalScrollBarPolicy( Qt::ScrollBarAlwaysOff );
    if ( auto* bar = rawLineEdit_->horizontalScrollBar() ) {
        connect( bar, &QScrollBar::rangeChanged, this,
                 [ this ]( int, int ) { updateRawLineHeight(); } );
    }

    auto* rawLayout = new QVBoxLayout();
    rawLayout->addWidget( rawLineEdit_ );
    rawGroup_->setLayout( rawLayout );
    rawGroup_->setFlat( true );
    rawLineEdit_->setVisible( false );

    connect( rawGroup_, &QGroupBox::toggled, rawLineEdit_, &QWidget::setVisible );
    connect( rawGroup_, &QGroupBox::toggled, this, [ this ]( bool ) { updateRawLineHeight(); } );
    connect( previewTypeCombo_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             &PreviewMessageTab::handlePreviewSelectionChanged );
    connect( decoderMode_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             [ this ] { invalidateEvaluation(); } );
    connect( dissector_, &QLineEdit::textChanged, this, [ this ] { invalidateEvaluation(); } );
    connect( inputEncoding_, QOverload<int>::of( &QComboBox::currentIndexChanged ), this,
             [ this ] { invalidateEvaluation(); } );
    // #291: a value the user sets is used as it is, and remembered for the route (a result shows
    // the route's budget with the signals blocked, so only the user's changes come here).
    connect( timeout_, QOverload<int>::of( &QSpinBox::valueChanged ), this, [ this ] {
        timeoutTouched_ = true;
        invalidateEvaluation();
    } );
    connect( resultLimit_, QOverload<int>::of( &QSpinBox::valueChanged ), this, [ this ] {
        resultLimitTouched_ = true;
        invalidateEvaluation();
    } );
    connect( run_, &QPushButton::clicked, this,
             [ this ] { renderPreview( previewTypeCombo_->currentData().toString() ); } );
    connect( cancel_, &QPushButton::clicked, this, &PreviewMessageTab::cancelEvaluation );
    dissector_->setEnabled( false );
    inputEncoding_->setEnabled( false );
    timeout_->setEnabled( true );

    auto* layout = new QVBoxLayout();
    layout->addLayout( headerLayout );
    layout->addLayout( overrides );
    layout->addWidget( status_ );
    layout->addWidget( previewTree_, 1 );
    layout->addWidget( rawGroup_ );
    setLayout( layout );
}

void PreviewMessageTab::updateRawLineHeight()
{
    if ( !rawLineEdit_ ) {
        return;
    }
    const int lineCount = qMax( 1, rawLineEdit_->document()->blockCount() );
    const QFontMetrics metrics( rawLineEdit_->font() );
    const int lineHeight = metrics.lineSpacing();
    const qreal margin = rawLineEdit_->document()->documentMargin();
    const int frame = rawLineEdit_->frameWidth();
    int scrollHeight = 0;
    if ( auto* bar = rawLineEdit_->horizontalScrollBar() ) {
        if ( bar->isVisible() || bar->maximum() > 0 ) {
            scrollHeight = bar->sizeHint().height();
        }
    }
    const int height
        = static_cast<int>( lineCount * lineHeight + margin * 2 ) + frame * 2 + scrollHeight;
    rawLineEdit_->setFixedHeight( height );
}

void PreviewMessageTab::refreshPreviewList()
{
    const bool initial = !initialApplied_;
    const auto currentSelection = previewTypeCombo_->currentData().toString();
    QSignalBlocker blocker( previewTypeCombo_ );

    previewTypeCombo_->clear();
    previewTypeCombo_->addItem( tr( "Auto" ), QString() );

    auto* model = qobject_cast<QStandardItemModel*>( previewTypeCombo_->model() );
    const auto previews = PreviewManager::instance().effective();
    for ( const auto& preview : previews ) {
        previewTypeCombo_->addItem( preview.name, preview.name );
        if ( model ) {
            if ( auto* item = model->item( previewTypeCombo_->count() - 1 ) ) {
                if ( !preview.enabled ) {
                    item->setFlags( item->flags() & ~Qt::ItemIsEnabled );
                }
            }
        }
    }

    QString desiredSelection = currentSelection;
    if ( !initialApplied_ ) {
        if ( !initialPreviewName_.isEmpty()
             && initialPreviewName_.compare( "Auto", Qt::CaseInsensitive ) == 0 ) {
            desiredSelection = QString();
        }
        else {
            desiredSelection = initialPreviewName_;
        }
        initialApplied_ = true;
    }

    const int desiredIndex = previewTypeCombo_->findData( desiredSelection );
    previewTypeCombo_->setCurrentIndex( desiredIndex >= 0 ? desiredIndex : 0 );

    blocker.unblock();
    if ( initial )
        handlePreviewSelectionChanged( previewTypeCombo_->currentIndex() );
    else
        invalidateEvaluation();
}

QString PreviewMessageTab::title() const
{
    return currentTitle_;
}

void PreviewMessageTab::handlePreviewSelectionChanged( int )
{
    renderPreview( previewTypeCombo_->currentData().toString() );
}

void PreviewMessageTab::applyAutoDetection()
{
    renderPreview( {} );
}

void PreviewMessageTab::cancelEvaluation()
{
    ++revision_;
    if ( process_ )
        PreviewService::cancel( process_ );
    process_.clear();
    cancel_->setEnabled( false );
    result_.clear();
    showMessage( tr( "Preview cancelled." ) );
    status_->setText( tr( "Cancelled - run to retry." ) );
    LOG_DEBUG << "Preview pane cancelled revision=" << revision_;
}

void PreviewMessageTab::invalidateEvaluation()
{
    cancelEvaluation();
    const bool manual = decoderMode_->currentData() == "tshark";
    dissector_->setEnabled( manual );
    inputEncoding_->setEnabled( manual );
    timeout_->setEnabled( true );
    status_->setText( tr( "Options changed - run to preview." ) );
    LOG_DEBUG << "Preview pane draft changed revision=" << revision_
              << " decoder=" << decoderMode_->currentData().toString();
}

void PreviewMessageTab::renderPreview( const QString& previewName )
{
    ++revision_;
    if ( process_ )
        PreviewService::cancel( process_ );
    process_.clear();
    result_.clear();
    previewTree_->clear();
    const auto revision = revision_;
    const auto mode = decoderMode_->currentData().toString();
    updateTitle( previewName.isEmpty() ? tr( "Auto" ) : previewName );
    if ( !prepared_.error.isEmpty() || assemblyBlocksDecoding( prepared_.assembly ) ) {
        const auto reason
            = prepared_.error.isEmpty()
                  ? prepared_.assembly.value( "reason", "more_data_required" ).toString()
                  : prepared_.error;
        presentResult( { { "state", "incomplete" },
                         { "available", false },
                         { "complete", false },
                         { "reason", reason },
                         { "assembly", prepared_.assembly } } );
        LOG_DEBUG << "Preview pane assembly unavailable revision=" << revision
                  << " reason=" << reason;
        return;
    }
    status_->setText(
        tr( "Running - %1" ).arg( mode == "auto" ? tr( "automatic decoder" ) : mode ) );
    cancel_->setEnabled( true );
    PreviewEvaluationRequest request;
    request.text = prepared_.text;
    request.previewName = previewName;
    request.decoder = mode;
    request.assemblyProtocol = prepared_.assembly.value( "protocol" ).toString();
    request.sessionOwner = this;
    // #291: the user's values as they are; otherwise the route's budget, remembered or its own, or
    // the request's defaults (not what the boxes show from the last route's run).
    const PreviewEvaluationRequest defaults;
    request.timeoutMs = timeoutTouched_ ? timeout_->value() : defaults.timeoutMs;
    request.resultLimitKiB = resultLimitTouched_ ? resultLimit_->value() : defaults.resultLimitKiB;
    request.timeoutFixed = timeoutTouched_;
    request.resultLimitFixed = resultLimitTouched_;
    request.rememberedBudgets = rememberedBudgets();
    if ( mode == "tshark" ) {
        request.dissector = dissector_->text();
        request.inputEncoding = inputEncoding_->currentData().toString();
    }
    LOG_DEBUG << "Preview pane started revision=" << revision << " decoder=" << mode
              << " assembly=" << request.assemblyProtocol << " named=" << !previewName.isEmpty()
              << " timeout_ms=" << request.timeoutMs;
    const auto digest = PreviewService::definitions();
    request.definitions = digest;
    auto* token = PreviewService::evaluate(
        this, std::move( request ), [ this, revision, digest ]( QVariantMap result ) {
            if ( revision != revision_ || digest != PreviewService::definitions() ) {
                LOG_DEBUG << "Preview pane stale delivery revision=" << revision;
                return;
            }
            process_.clear();
            applyBudget( result.value( "budget" ).toMap() );
            result[ "assembly" ] = prepared_.assembly;
            result[ "source" ] = prepared_.source;
            result[ "requestRevision" ] = QString::number( revision );
            presentResult( result );
        } );
    if ( revision == revision_ && result_.isEmpty() )
        process_ = token;
}

QVariantMap PreviewMessageTab::rememberedBudgets()
{
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    const auto document
        = QJsonDocument::fromJson( settings.value( RememberedBudgetsKey ).toByteArray() );
    return document.isObject() ? document.object().toVariantMap() : QVariantMap{};
}

void PreviewMessageTab::rememberBudget( const QString& route, const QVariantMap& budget )
{
    if ( route.isEmpty() )
        return;
    auto remembered = rememberedBudgets();
    auto entry = remembered.value( route ).toMap();
    for ( auto item = budget.cbegin(); item != budget.cend(); ++item )
        entry[ item.key() ] = item.value();
    entry[ "used" ] = QDateTime::currentMSecsSinceEpoch();
    remembered[ route ] = entry;
    // The least recently used routes go first when there are too many.
    while ( remembered.size() > RememberedRouteLimit ) {
        auto oldest = remembered.begin();
        for ( auto item = remembered.begin(); item != remembered.end(); ++item )
            if ( item.value().toMap().value( "used" ).toLongLong()
                 < oldest.value().toMap().value( "used" ).toLongLong() )
                oldest = item;
        remembered.erase( oldest );
    }
    setRememberedBudgets( remembered );
}

void PreviewMessageTab::setRememberedBudgets( const QVariantMap& budgets )
{
    auto& settings = PersistentInfo::getSettings( app_settings{} );
    if ( budgets.isEmpty() )
        settings.remove( RememberedBudgetsKey );
    else
        settings.setValue( RememberedBudgetsKey,
                           QJsonDocument( QJsonObject::fromVariantMap( budgets ) )
                               .toJson( QJsonDocument::Compact ) );
}

// #291: a result's budget: the values the user set are remembered for its route, and the spin
// boxes show what applied, so the next run of the same route starts from it.
void PreviewMessageTab::applyBudget( const QVariantMap& budget )
{
    if ( budget.isEmpty() )
        return;
    const auto route = budget.value( "route" ).toString();
    if ( !route.isEmpty() && ( timeoutTouched_ || resultLimitTouched_ ) ) {
        QVariantMap values;
        if ( timeoutTouched_ )
            values[ "timeoutMs" ] = timeout_->value();
        if ( resultLimitTouched_ )
            values[ "resultLimitKiB" ] = resultLimit_->value();
        rememberBudget( route, values );
        timeoutTouched_ = false;
        resultLimitTouched_ = false;
    }
    const QSignalBlocker timeoutBlocker( timeout_ );
    const QSignalBlocker limitBlocker( resultLimit_ );
    if ( !timeoutTouched_ && budget.contains( "timeoutMs" ) )
        timeout_->setValue( budget.value( "timeoutMs" ).toInt() );
    if ( !resultLimitTouched_ && budget.contains( "resultLimitKiB" ) )
        resultLimit_->setValue( budget.value( "resultLimitKiB" ).toInt() );
    const auto source = budget.value( "source" ).toString();
    timeout_->setToolTip(
        source == QLatin1String( "route" )        ? tr( "From the route's Timeout (ms) in the decoder settings" )
        : source == QLatin1String( "remembered" ) ? tr( "The value you last set for this route" )
        : source == QLatin1String( "request" )    ? tr( "The value you set" )
                                                   : tr( "The default timeout" ) );
}

void PreviewMessageTab::presentResult( const QVariantMap& result )
{
    result_ = result;
    cancel_->setEnabled( false );
    previewTree_->clear();
    const bool python = result.value( "backend" ) == "python_decoder";
    const bool engine = result.value( "backend" ) == "tshark_lua" || python;
    previewTree_->headerItem()->setText( 3, engine ? tr( "Offset (decoded buffer)" )
                                                   : tr( "Offset" ) );
    previewTree_->setToolTip(
        python ? tr( "Python decoder offsets refer to the bytes the decoder received. Source / log "
                     "mapping is unavailable." )
        : engine
            ? tr( "TShark offsets refer to a decoded buffer. Source / log mapping is unavailable." )
            : QString() );
    QVector<QTreeWidgetItem*> parents;
    for ( const auto& entry : result.value( "fields" ).toList() ) {
        const auto field = entry.toMap();
        const int depth = field.value( "depth" ).toInt();
        const auto columns = field.value( "columns" ).toList();
        auto* item = new QTreeWidgetItem;
        for ( int column = 0; column < 5; ++column )
            item->setText( column, columns.value( column ).toString() );
        // The service validates depth/order/quotas. Retain duplicates and empty strings.
        if ( depth > 0 && depth <= parents.size() )
            parents[ depth - 1 ]->addChild( item );
        else
            previewTree_->addTopLevelItem( item );
        if ( parents.size() > depth )
            parents.resize( depth );
        parents.push_back( item );
        // The Name, Value and Raw tooltips start with the cell's whole text, so a name or value
        // the column cuts off can be read (#181); an engine row adds the item's attributes.
        const auto attributes = field.value( "attributes" ).toMap();
        const auto details
            = attributes.isEmpty()
                  ? QString()
                  : "<pre>"
                        + QString::fromUtf8( QJsonDocument::fromVariant( attributes )
                                                 .toJson( QJsonDocument::Indented ) )
                              .toHtmlEscaped()
                        + "</pre>";
        for ( int column = 0; column < 5; ++column ) {
            const auto text = column < 3 ? item->text( column ) : QString();
            if ( text.isEmpty() && details.isEmpty() )
                continue;
            item->setToolTip( column, text.isEmpty() ? details
                                                     : "<p style='white-space:pre-wrap'>"
                                                           + text.toHtmlEscaped() + "</p>"
                                                           + details );
        }
    }
    const auto backend = result.value( "backend", "unavailable" ).toString();
    auto status = tr( "%1 - %2" ).arg( backend, result.value( "state" ).toString() );
    if ( result.value( "limited" ).toBool() )
        status += tr( " - limited" );
    const auto reason = result.value( "reason" ).toString();
    if ( !reason.isEmpty() )
        status += " - " + reason.left( 256 );
    // Which limit cut the result and by how much (#183).
    const auto limit = PreviewService::limitText( result );
    if ( !limit.isEmpty() )
        status += " (" + limit + ")";
    // A Python decoder names its decoder with its pack (E16b), and the place of a failure.
    if ( python )
        status += " - " + PreviewService::pythonDecoderLabel( result ).left( 256 );
    if ( !result.value( "detail" ).toString().isEmpty() )
        status += " (" + result.value( "detail" ).toString().left( 256 ) + ")";
    const auto fallback = result.value( "fallbackReason" ).toString();
    if ( !fallback.isEmpty() )
        status += tr( " - fallback: %1" ).arg( fallback );
    // Why TShark/Lua failed: the stage, its times and what TShark said, all of it in the tooltip
    // (#268).
    const auto engineLine = PreviewService::engineDetailLine( result );
    if ( !engineLine.isEmpty() )
        status += " - " + engineLine;
    const auto engineDiagnostics = PreviewService::engineDiagnostics( result );
    status_->setToolTip( engineDiagnostics.isEmpty()
                             ? QString{}
                             : QStringLiteral( "<pre>%1</pre>" )
                                   .arg( engineDiagnostics.toHtmlEscaped() ) );
    if ( engine )
        status += tr( " - decoded-buffer offsets; source mapping unavailable" );
    status_->setText( status );
    if ( previewTree_->topLevelItemCount() == 0 )
        showMessage( status );
    previewTree_->expandAll();
    for ( int column = 0; column < 5; ++column )
        previewTree_->resizeColumnToContents( column );
    LOG_DEBUG << "Preview pane completed revision=" << revision_ << " backend=" << backend
              << " state=" << result.value( "state" ).toString() << " reason=" << reason
              << " fields=" << result.value( "fields" ).toList().size();
}

void PreviewMessageTab::showMessage( const QString& message )
{
    previewTree_->clear();
    auto* item = new QTreeWidgetItem( previewTree_ );
    item->setText( 0, message );
}

void PreviewMessageTab::updateTitle( const QString& typeLabel )
{
    const auto snippet = makeSnippet();
    currentTitle_ = tr( "Preview #%1 - %2 - %3" ).arg( tabNumber_ ).arg( typeLabel, snippet );
    Q_EMIT titleChanged( currentTitle_ );
}

QString PreviewMessageTab::makeSnippet() const
{
    auto snippet = rawLine_;
    snippet.replace( '\r', ' ' );
    snippet.replace( '\n', ' ' );
    snippet = snippet.simplified();
    if ( snippet.size() > SnippetLimit ) {
        snippet = snippet.left( SnippetLimit ) + "...";
    }
    if ( snippet.isEmpty() ) {
        return tr( "(empty)" );
    }
    return snippet;
}
