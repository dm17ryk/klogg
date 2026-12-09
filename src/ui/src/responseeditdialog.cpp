#include "responseeditdialog.h"

#include "jsontexteditor.h"
#include <optional>

#include <QCheckBox>
#include <QButtonGroup>
#include <QAbstractButton>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QToolButton>
#include <QTextCursor>
#include <QVBoxLayout>

#include <algorithm>
#include <limits>

#include "actionsmanager.h"
#include "configuration.h"
#include "previewdecodeutils.h"
#include "processstepsafety.h"

namespace {
// A process step's arguments as the form's one-per-line text holds them: one per line, a
// trailing carriage return dropped, an empty line no argument.
QStringList processArgumentsFromLines( const QString& text )
{
    QStringList arguments;
    for ( auto argument : text.split( QLatin1Char( '\n' ) ) ) {
        if ( argument.endsWith( QLatin1Char( '\r' ) ) ) {
            argument.chop( 1 );
        }
        if ( !argument.isEmpty() ) {
            arguments.append( argument );
        }
    }
    return arguments;
}

QByteArray displayedStringToBytes( const QString& text )
{
    QByteArray bytes;
    bytes.reserve( text.size() );

    for ( int index = 0; index < text.size(); ++index ) {
        const auto ch = text.at( index );
        if ( ch != QLatin1Char( '\\' ) ) {
            bytes.push_back( static_cast<char>( ch.toLatin1() ) );
            continue;
        }

        if ( index + 1 >= text.size() ) {
            bytes.push_back( '\\' );
            continue;
        }

        const auto next = text.at( index + 1 );
        switch ( next.toLatin1() ) {
        case '\\':
            bytes.push_back( '\\' );
            ++index;
            break;
        case 'r':
            bytes.push_back( '\r' );
            ++index;
            break;
        case 'n':
            bytes.push_back( '\n' );
            ++index;
            break;
        case 't':
            bytes.push_back( '\t' );
            ++index;
            break;
        case '0':
            bytes.push_back( '\0' );
            ++index;
            break;
        case 'x':
            if ( index + 3 < text.size() ) {
                bool ok = false;
                const auto hexByte = text.mid( index + 2, 2 ).toUInt( &ok, 16 );
                if ( ok ) {
                    bytes.push_back( static_cast<char>( hexByte ) );
                    index += 3;
                    break;
                }
            }
            bytes.push_back( '\\' );
            break;
        default:
            bytes.push_back( '\\' );
            break;
        }
    }

    return bytes;
}

QString bytesToDisplayedString( const QByteArray& bytes )
{
    QString text;
    text.reserve( bytes.size() );
    for ( const auto rawByte : bytes ) {
        const auto byte = static_cast<quint8>( rawByte );
        switch ( byte ) {
        case '\\':
            text += QStringLiteral( "\\\\" );
            break;
        case '\r':
            text += QStringLiteral( "\\r" );
            break;
        case '\n':
            text += QStringLiteral( "\\n" );
            break;
        case '\t':
            text += QStringLiteral( "\\t" );
            break;
        case '\0':
            text += QStringLiteral( "\\0" );
            break;
        default:
            if ( byte >= 0x20 && byte <= 0x7E ) {
                text += QLatin1Char( static_cast<char>( byte ) );
            }
            else {
                text += QStringLiteral( "\\x%1" )
                            .arg( byte, 2, 16, QLatin1Char( '0' ) )
                            .toUpper();
            }
            break;
        }
    }
    return text;
}

QString bytesToHexString( const QByteArray& bytes )
{
    QStringList parts;
    parts.reserve( bytes.size() );
    for ( const auto byte : bytes ) {
        parts.push_back( QStringLiteral( "%1" )
                             .arg( static_cast<quint8>( byte ), 2, 16, QLatin1Char( '0' ) )
                             .toUpper() );
    }
    return parts.join( QLatin1Char( ' ' ) );
}

QString lineEndingEscapeText( const QString& lineEndingMode )
{
    if ( lineEndingMode == QStringLiteral( "cr" ) ) {
        return QStringLiteral( "\\r" );
    }
    if ( lineEndingMode == QStringLiteral( "lf" ) ) {
        return QStringLiteral( "\\n" );
    }
    return QStringLiteral( "\\r\\n" );
}

QString actionLabel( const QVector<ActionDefinition>& actions, int actionId )
{
    for ( const auto& action : actions ) {
        if ( action.id == actionId ) {
            return QStringLiteral( "%1 (%2)" ).arg( action.name ).arg( action.id );
        }
    }
    return QObject::tr( "Unknown action (%1)" ).arg( actionId );
}

QVariant responseLiteralValue( const QString& text, const ActionParameterDefinition& field,
                               bool* conversionOk = nullptr )
{
    const auto value = text.trimmed();
    if ( conversionOk ) {
        *conversionOk = true;
    }
    bool ok = false;
    switch ( field.type ) {
    case ActionParameterType::Integer: {
        const auto converted = value.toLongLong( &ok );
        if ( conversionOk ) {
            *conversionOk = ok;
        }
        return converted;
    }
    case ActionParameterType::Decimal: {
        const auto converted = value.toDouble( &ok );
        if ( conversionOk ) {
            *conversionOk = ok;
        }
        return converted;
    }
    case ActionParameterType::Boolean:
        if ( value.compare( QStringLiteral( "true" ), Qt::CaseInsensitive ) == 0 || value == "1" ) {
            return true;
        }
        if ( value.compare( QStringLiteral( "false" ), Qt::CaseInsensitive ) == 0 || value == "0" ) {
            return false;
        }
        if ( conversionOk ) {
            *conversionOk = false;
        }
        return {};
    case ActionParameterType::MultiChoice: {
        QVariantList list;
        for ( const auto& item : value.split( QLatin1Char( ',' ), Qt::SkipEmptyParts ) ) {
            list.push_back( item.trimmed() );
        }
        return list;
    }
    default:
        return text;
    }
}

// How a step's inline sequence type is shown: "String" or "Hex".
QString inlineTypeLabel( ActionSequenceType type )
{
    return type == ActionSequenceType::HexString ? QObject::tr( "Hex" ) : QObject::tr( "String" );
}

// One step of a response (#259): a saved action with its parameter bindings, or an inline
// sequence of its own; either with its delay from the previous step.
class ResponseActionStepDialog : public QDialog {
  public:
    explicit ResponseActionStepDialog( const QVector<ActionDefinition>& actions, QWidget* parent = nullptr )
        : QDialog( parent )
        , actions_( actions )
    {
        setWindowTitle( tr( "Response Step" ) );
        setObjectName( QStringLiteral( "responseStepDialog" ) );

        kindCombo_ = new QComboBox( this );
        kindCombo_->setObjectName( QStringLiteral( "responseStepKindCombo" ) );
        kindCombo_->addItem( tr( "Saved action" ),
                             responseStepKindToString( ResponseStepKind::Action ) );
        kindCombo_->addItem( tr( "Inline action" ),
                             responseStepKindToString( ResponseStepKind::Inline ) );
        kindCombo_->addItem( tr( "Run program" ),
                             responseStepKindToString( ResponseStepKind::Process ) );
        createProcessPanel();

        filterEdit_ = new QLineEdit( this );
        filterEdit_->setObjectName( QStringLiteral( "responseStepFilterEdit" ) );
        filterEdit_->setPlaceholderText( tr( "Filter actions" ) );

        actionCombo_ = new QComboBox( this );
        actionCombo_->setObjectName( QStringLiteral( "responseStepActionCombo" ) );

        noActionsLabel_ = new QLabel(
            tr( "There are no saved actions yet: create one to link it, or send an inline action." ),
            this );
        noActionsLabel_->setObjectName( QStringLiteral( "responseStepNoActionsLabel" ) );
        noActionsLabel_->setWordWrap( true );

        inlineTypeCombo_ = new QComboBox( this );
        inlineTypeCombo_->setObjectName( QStringLiteral( "responseStepInlineTypeCombo" ) );
        inlineTypeCombo_->addItem( tr( "String" ),
                                   actionSequenceTypeToString( ActionSequenceType::String ) );
        inlineTypeCombo_->addItem( tr( "Hex String" ),
                                   actionSequenceTypeToString( ActionSequenceType::HexString ) );

        inlineValueEdit_ = new QPlainTextEdit( this );
        inlineValueEdit_->setObjectName( QStringLiteral( "responseStepInlineValueEdit" ) );
        inlineValueEdit_->setAccessibleName( tr( "Inline action value" ) );
        inlineValueEdit_->setToolTip(
            tr( "The sequence this step sends. ${name} and ${1} are replaced with the match's "
                "captures; after a program that is waited for, ${output} and ${exit_code} with "
                "its kept output and exit code." ) );
        inlineValueEdit_->setTabChangesFocus( true );
        inlineValueEdit_->setMinimumHeight( 80 );

        delaySpin_ = new QSpinBox( this );
        delaySpin_->setObjectName( QStringLiteral( "responseStepDelaySpin" ) );
        delaySpin_->setRange( 0, 3600000 );
        delaySpin_->setSuffix( tr( " ms" ) );
        delaySpin_->setToolTip( tr( "Waited after the previous step (or after the match for the "
                                    "first step)." ) );

        parametersEdit_ = new QPlainTextEdit( this );
        parametersEdit_->setObjectName( QStringLiteral( "responseActionStepParametersEdit" ) );
        parametersEdit_->setAccessibleName( tr( "Response capture parameter bindings" ) );
        parametersEdit_->setPlaceholderText( tr( R"({"mode":"${status}","interfaces":[1,4]})" ) );
        parametersEdit_->setToolTip(
            tr( "JSON object mapped to the linked action's named parameters. String values may "
                "reference regex captures with ${name} or ${1}." ) );
        parametersEdit_->setTabChangesFocus( true );
        parametersEdit_->setMinimumHeight( 90 );
        parametersEdit_->setPlainText( QStringLiteral( "{}" ) );

        bindingTable_ = new QTableWidget( this );
        bindingTable_->setObjectName( QStringLiteral( "responseParameterBindingsTable" ) );
        bindingTable_->setColumnCount( 3 );
        bindingTable_->setHorizontalHeaderLabels( { tr( "Parameter" ), tr( "Source" ), tr( "Value" ) } );
        bindingTable_->horizontalHeader()->setSectionResizeMode( 0, QHeaderView::ResizeToContents );
        bindingTable_->horizontalHeader()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );
        bindingTable_->horizontalHeader()->setSectionResizeMode( 2, QHeaderView::Stretch );
        bindingTable_->setMinimumHeight( 130 );
        applyParametersJsonButton_ = new QPushButton( tr( "Apply JSON" ), this );

        choiceParametersPanel_ = new QWidget( this );
        choiceParametersPanel_->setObjectName( QStringLiteral( "responseActionChoiceParameters" ) );
        choiceParametersLayout_ = new QFormLayout( choiceParametersPanel_ );
        choiceParametersLayout_->setContentsMargins( 0, 0, 0, 0 );

        auto* kindLayout = new QFormLayout;
        kindLayout->addRow( tr( "Step" ), kindCombo_ );

        // What a saved-action step uses; hidden for an inline step.
        actionPanel_ = new QWidget( this );
        actionPanel_->setObjectName( QStringLiteral( "responseStepActionPanel" ) );
        auto* formLayout = new QFormLayout( actionPanel_ );
        formLayout->setContentsMargins( 0, 0, 0, 0 );
        formLayout->addRow( QString(), noActionsLabel_ );
        formLayout->addRow( tr( "Filter" ), filterEdit_ );
        formLayout->addRow( tr( "Action" ), actionCombo_ );
        formLayout->addRow( tr( "Parameter bindings" ), bindingTable_ );
        formLayout->addRow( tr( "Choice parameters" ), choiceParametersPanel_ );

        // What an inline step sends; hidden for a saved-action step.
        inlinePanel_ = new QWidget( this );
        inlinePanel_->setObjectName( QStringLiteral( "responseStepInlinePanel" ) );
        auto* inlineLayout = new QFormLayout( inlinePanel_ );
        inlineLayout->setContentsMargins( 0, 0, 0, 0 );
        inlineLayout->addRow( tr( "Inline action type" ), inlineTypeCombo_ );
        inlineLayout->addRow( tr( "Inline action" ), inlineValueEdit_ );

        auto* delayLayout = new QFormLayout;
        delayLayout->addRow( tr( "Delay" ), delaySpin_ );

        auto* advancedToggle = new QToolButton( this );
        advancedToggle->setText( tr( "Advanced parameter JSON" ) );
        advancedToggle->setCheckable( true );
        advancedToggle->setToolButtonStyle( Qt::ToolButtonTextBesideIcon );
        auto* advancedPanel = new QWidget( this );
        auto* advancedLayout = new QVBoxLayout( advancedPanel );
        advancedLayout->setContentsMargins( 0, 0, 0, 0 );
        auto* advancedHint = new QLabel(
            tr( "Compatibility fallback. Structured bindings use source/value objects; legacy scalar values remain supported." ),
            advancedPanel );
        advancedHint->setWordWrap( true );
        advancedLayout->addWidget( advancedHint );
        advancedLayout->addWidget( parametersEdit_ );
        advancedLayout->addWidget( applyParametersJsonButton_, 0, Qt::AlignRight );
        advancedPanel->setVisible( false );
        formLayout->addRow( QString(), advancedToggle );
        formLayout->addRow( QString(), advancedPanel );

        buttons_ = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this );
        // A kind change only shows the other kind's fields: the saved action's parameter editors
        // keep what was typed in them (local Codex review of #277).
        connect( kindCombo_, qOverload<int>( &QComboBox::currentIndexChanged ), this,
                 [ this ]( int ) { updateKindVisibility(); } );
        connect( filterEdit_, &QLineEdit::textChanged, this, [this]() {
            reloadActionCombo( currentActionId() );
        } );
        connect( actionCombo_, qOverload<int>( &QComboBox::currentIndexChanged ), this, [this]( int ) {
            LOG_DEBUG << "Response action selection changed to action_id=" << currentActionId();
            updateState();
        } );
        connect( advancedToggle, &QToolButton::toggled, this,
                 [ this, advancedPanel ]( const bool checked ) {
                     if ( checked ) {
                         const auto current = step();
                         parametersEdit_->setPlainText( QString::fromUtf8(
                             QJsonDocument::fromVariant( current.parameters )
                                 .toJson( QJsonDocument::Indented ) ) );
                         LOG_DEBUG << "Synchronized response binding table to advanced JSON";
                     }
                     bindingTable_->setEnabled( !checked );
                     choiceParametersPanel_->setEnabled( !checked );
                     advancedPanel->setVisible( checked );
                 } );
        connect( applyParametersJsonButton_, &QPushButton::clicked, this, [ this ] {
            QJsonParseError parseError;
            const auto document
                = QJsonDocument::fromJson( parametersEdit_->toPlainText().toUtf8(), &parseError );
            if ( parseError.error != QJsonParseError::NoError || !document.isObject() ) {
                QMessageBox::warning( this, tr( "Response Step" ),
                                      tr( "Parameter bindings must be a valid JSON object: %1" )
                                          .arg( parseError.errorString() ) );
                return;
            }
            updateState();
        } );
        connect( buttons_, &QDialogButtonBox::accepted, this, &QDialog::accept );
        connect( buttons_, &QDialogButtonBox::rejected, this, &QDialog::reject );

        auto* layout = new QVBoxLayout( this );
        layout->addLayout( kindLayout );
        layout->addWidget( actionPanel_ );
        layout->addWidget( inlinePanel_ );
        layout->addWidget( processPanel_ );
        layout->addLayout( delayLayout );
        layout->addStretch( 1 );
        layout->addWidget( buttons_ );

        // With no saved action to link, a new step can only be inline.
        if ( actions_.isEmpty() ) {
            kindCombo_->setCurrentIndex( kindCombo_->findData(
                responseStepKindToString( ResponseStepKind::Inline ) ) );
        }
        reloadActionCombo();
        setSizeGripEnabled( true );
        setMinimumSize( 720, 620 );
        resize( 900, 760 );
    }

    void setStep( const ResponseActionStep& step )
    {
        kindCombo_->setCurrentIndex(
            kindCombo_->findData( responseStepKindToString( step.kind ) ) );
        if ( step.isInline() ) {
            const auto typeIndex = inlineTypeCombo_->findData(
                actionSequenceTypeToString( step.inlineAction.type ) );
            inlineTypeCombo_->setCurrentIndex( typeIndex >= 0 ? typeIndex : 0 );
            inlineValueEdit_->setPlainText( step.inlineAction.value );
        }
        else if ( step.isProcess() ) {
            setProcess( step.process );
        }
        else {
            filterEdit_->clear();
            parametersEdit_->setPlainText( QString::fromUtf8(
                QJsonDocument::fromVariant( step.parameters ).toJson( QJsonDocument::Indented ) ) );
            displayedActionId_ = step.actionId;
            reloadActionCombo( step.actionId );
        }
        delaySpin_->setValue( step.delayMs );
        updateState();
    }

    ResponseActionStep step() const
    {
        if ( isInlineKind() ) {
            ResponseActionStep result;
            result.kind = ResponseStepKind::Inline;
            result.delayMs = delaySpin_->value();
            result.inlineAction = inlineSequence();
            return result;
        }
        if ( isProcessKind() ) {
            ResponseActionStep result;
            result.kind = ResponseStepKind::Process;
            result.delayMs = delaySpin_->value();
            result.process = processStep();
            return result;
        }
        ResponseActionStep result{ actionCombo_->currentData().toInt(), delaySpin_->value() };
        result.parameters = QJsonDocument::fromJson( parametersEdit_->toPlainText().toUtf8() )
                                .object()
                                .toVariantMap();
        for ( const auto& row : bindingRows_ ) {
            const auto field = row.field;
            const auto source = responseParameterBindingSourceFromString(
                row.source->currentData().toString() );
            QVariant value = row.value->text();
            if ( source == ResponseParameterBindingSource::Literal ) {
                bool conversionOk = true;
                value = responseLiteralValue( row.value->text(), field, &conversionOk );
                if ( !conversionOk ) {
                    value = row.value->text();
                }
                for ( const auto& editor : choiceEditors_ ) {
                    if ( editor.name == field.name ) {
                        value = editor.value();
                        break;
                    }
                }
                if ( !value.isValid() && !field.required ) {
                    LOG_DEBUG << "Omitting optional response choice parameter "
                              << field.name.toStdString();
                    continue;
                }
            }
            result.parameters.insert( field.name,
                                      responseParameterBindingToVariant( { source, value } ) );
        }
        return result;
    }

protected:
    void accept() override
    {
        if ( isInlineKind() ) {
            // Checked as a response checks it, capture placeholders included (Codex review of
            // #277).
            QString errorMessage;
            if ( !validateResponseInlineStep( tr( "Inline action" ), inlineSequence(),
                                              &errorMessage ) ) {
                QMessageBox::warning( this, tr( "Response Step" ), errorMessage );
                return;
            }
            QDialog::accept();
            return;
        }
        if ( isProcessKind() ) {
            QString errorMessage;
            if ( processCaptureCheck_->isChecked() && namedOutputTabWithoutName() ) {
                QMessageBox::warning( this, tr( "Response Step" ),
                                      tr( "Enter the name of the tab the kept output goes to." ) );
                return;
            }
            if ( !validateResponseProcessStep( processStep(), &errorMessage ) ) {
                QMessageBox::warning( this, tr( "Response Step" ), errorMessage );
                return;
            }
            QDialog::accept();
            return;
        }
        QJsonParseError parseError;
        const auto document
            = QJsonDocument::fromJson( parametersEdit_->toPlainText().toUtf8(), &parseError );
        if ( parseError.error != QJsonParseError::NoError || !document.isObject() ) {
            QMessageBox::warning( this, tr( "Response Step" ),
                                  tr( "Parameter bindings must be a valid JSON object: %1" )
                                      .arg( parseError.errorString() ) );
            return;
        }
        for ( const auto& row : bindingRows_ ) {
            if ( responseParameterBindingSourceFromString( row.source->currentData().toString() )
                     != ResponseParameterBindingSource::Literal
                 || row.field.type == ActionParameterType::Choice
                 || row.field.type == ActionParameterType::MultiChoice ) {
                continue;
            }
            bool conversionOk = true;
            responseLiteralValue( row.value->text(), row.field, &conversionOk );
            if ( !conversionOk ) {
                QMessageBox::warning(
                    this, tr( "Response Step" ),
                    tr( "Literal value for parameter '%1' is invalid for type %2." )
                        .arg( row.field.name, actionParameterTypeToString( row.field.type ) ) );
                return;
            }
        }
        for ( const auto& row : bindingRows_ ) {
            if ( responseParameterBindingSourceFromString( row.source->currentData().toString() )
                     != ResponseParameterBindingSource::Literal
                 || !row.field.required
                 || ( row.field.type != ActionParameterType::Choice
                      && row.field.type != ActionParameterType::MultiChoice ) ) {
                continue;
            }
            for ( const auto& editor : choiceEditors_ ) {
                if ( editor.name != row.field.name ) {
                    continue;
                }
                const auto selected = editor.value();
                if ( !selected.isValid()
                     || ( row.field.type == ActionParameterType::MultiChoice
                          && selected.toList().isEmpty() ) ) {
                    QMessageBox::warning( this, tr( "Response Step" ),
                                          tr( "Required choice parameter '%1' must be selected." )
                                              .arg( row.field.name ) );
                    return;
                }
            }
        }
        QDialog::accept();
    }

  private:
    void reloadActionCombo( int preferredActionId = -1 )
    {
        const auto filter = filterEdit_->text().trimmed();
        reloadingActionCombo_ = true;
        actionCombo_->clear();

        for ( const auto& action : actions_ ) {
            const auto label = QStringLiteral( "%1 (%2)" ).arg( action.name ).arg( action.id );
            if ( !filter.isEmpty()
                 && !label.contains( filter, Qt::CaseInsensitive )
                 && !action.description.contains( filter, Qt::CaseInsensitive ) ) {
                continue;
            }

            actionCombo_->addItem( label, action.id );
        }

        const auto index = preferredActionId >= 0 ? actionCombo_->findData( preferredActionId ) : 0;
        actionCombo_->setCurrentIndex( index >= 0 ? index : ( actionCombo_->count() > 0 ? 0 : -1 ) );
        reloadingActionCombo_ = false;
        updateState();
    }

    int currentActionId() const
    {
        return actionCombo_->currentData().isValid() ? actionCombo_->currentData().toInt() : -1;
    }

    bool isInlineKind() const
    {
        return responseStepKindFromString( kindCombo_->currentData().toString() )
               == ResponseStepKind::Inline;
    }

    bool isProcessKind() const
    {
        return responseStepKindFromString( kindCombo_->currentData().toString() )
               == ResponseStepKind::Process;
    }

    // What a process step (#259b) starts and how: its program, arguments (one per line),
    // working directory, wait and timeout, output capture and filter, and stop on failure.
    void createProcessPanel()
    {
        processPanel_ = new QWidget( this );
        processPanel_->setObjectName( QStringLiteral( "responseStepProcessPanel" ) );
        const auto named = []( QWidget* widget, const char* name ) {
            widget->setObjectName( QLatin1String( name ) );
            return widget;
        };
        processProgramEdit_ = new QLineEdit( processPanel_ );
        named( processProgramEdit_, "responseStepProcessProgram" );
        processProgramEdit_->setToolTip(
            tr( "The program to start, as written (no ${...} placeholder, no quotes: CILogg "
                "quotes the path itself). It is started directly, not through a shell." ) );
        auto* browse = new QPushButton( tr( "Browse..." ), processPanel_ );
        named( browse, "responseStepProcessBrowse" );
        connect( browse, &QPushButton::clicked, this, [ this ]() {
            const auto path
                = QFileDialog::getOpenFileName( this, tr( "Program" ), processProgramEdit_->text() );
            if ( !path.isEmpty() ) {
                processProgramEdit_->setText( QDir::toNativeSeparators( path ) );
            }
        } );
        auto* programRow = new QHBoxLayout;
        programRow->setContentsMargins( 0, 0, 0, 0 );
        programRow->addWidget( processProgramEdit_, 1 );
        programRow->addWidget( browse );

        processArgumentsEdit_ = new QPlainTextEdit( processPanel_ );
        named( processArgumentsEdit_, "responseStepProcessArguments" );
        processArgumentsEdit_->setAccessibleName( tr( "Program arguments" ) );
        processArgumentsEdit_->setToolTip(
            tr( "One argument per line; each stays one argument, spaces included. ${line}, "
                "${match}, ${1}, ${name}, ${port}, ${tab} and ${timestamp} are replaced, and after "
                "a program that is waited for, its ${output} and ${exit_code}; not for cmd.exe or "
                "a batch file (.bat or .cmd), which parse their own command line." ) );
        processArgumentsEdit_->setTabChangesFocus( true );
        processArgumentsEdit_->setMinimumHeight( 70 );
        // #259b review round 3: arguments one per line cannot show (an empty one, one with a line
        // break, from a file or Commander) are kept as they are, shown quoted and read only.
        processArgumentsNote_ = new QLabel(
            tr( "Some arguments are empty or hold a line break, which one argument per line cannot "
                "show: they are shown quoted and kept as they are. Change them in the response's "
                "JSON text." ),
            processPanel_ );
        named( processArgumentsNote_, "responseStepProcessArgumentsNote" );
        processArgumentsNote_->setWordWrap( true );
        processArgumentsNote_->setVisible( false );
        auto* argumentsColumn = new QVBoxLayout;
        argumentsColumn->setContentsMargins( 0, 0, 0, 0 );
        argumentsColumn->addWidget( processArgumentsEdit_ );
        argumentsColumn->addWidget( processArgumentsNote_ );

        processWorkingDirectoryEdit_ = new QLineEdit( processPanel_ );
        named( processWorkingDirectoryEdit_, "responseStepProcessWorkingDirectory" );
        processWorkingDirectoryEdit_->setPlaceholderText( tr( "CILogg's own" ) );

        processWaitCheck_ = new QCheckBox( tr( "Wait for exit" ), processPanel_ );
        named( processWaitCheck_, "responseStepProcessWait" );
        processWaitCheck_->setToolTip( tr( "The next step starts after the program exits; "
                                           "else at once." ) );
        processTimeoutSpin_ = new QSpinBox( processPanel_ );
        named( processTimeoutSpin_, "responseStepProcessTimeout" );
        // Every timeout the validation takes (a whole number from 0 that fits an int), so a
        // larger one read from a file is kept, not clipped.
        processTimeoutSpin_->setRange( 0, std::numeric_limits<int>::max() );
        processTimeoutSpin_->setSuffix( tr( " ms" ) );
        processTimeoutSpin_->setSpecialValueText( tr( "No limit" ) );
        processTimeoutSpin_->setToolTip(
            tr( "A program still running then is stopped and the step fails." ) );
        auto* waitRow = new QHBoxLayout;
        waitRow->setContentsMargins( 0, 0, 0, 0 );
        waitRow->addWidget( processWaitCheck_ );
        waitRow->addWidget( new QLabel( tr( "Timeout" ), processPanel_ ) );
        waitRow->addWidget( processTimeoutSpin_ );
        waitRow->addStretch( 1 );

        processCaptureCheck_ = new QCheckBox( tr( "Capture output" ), processPanel_ );
        named( processCaptureCheck_, "responseStepProcessCapture" );
        processCaptureStderrCheck_ = new QCheckBox( tr( "Include errors (stderr)" ), processPanel_ );
        named( processCaptureStderrCheck_, "responseStepProcessCaptureStderr" );
        auto* captureRow = new QHBoxLayout;
        captureRow->setContentsMargins( 0, 0, 0, 0 );
        captureRow->addWidget( processCaptureCheck_ );
        captureRow->addWidget( processCaptureStderrCheck_ );
        captureRow->addStretch( 1 );

        processFilterPatternEdit_ = new QLineEdit( processPanel_ );
        named( processFilterPatternEdit_, "responseStepProcessFilterPattern" );
        processFilterPatternEdit_->setPlaceholderText( tr( "Regular expression; empty keeps every line" ) );
        processFilterInvertCheck_ = new QCheckBox( tr( "Invert" ), processPanel_ );
        named( processFilterInvertCheck_, "responseStepProcessFilterInvert" );
        processFilterCaseCheck_ = new QCheckBox( tr( "Case-insensitive" ), processPanel_ );
        named( processFilterCaseCheck_, "responseStepProcessFilterCaseInsensitive" );
        processFilterGroupEdit_ = new QLineEdit( processPanel_ );
        named( processFilterGroupEdit_, "responseStepProcessFilterGroup" );
        processFilterGroupEdit_->setPlaceholderText( tr( "Whole line" ) );
        processFilterGroupEdit_->setToolTip(
            tr( "Keep only this capture group (its number or name) of each matching line." ) );
        auto* filterRow = new QHBoxLayout;
        filterRow->setContentsMargins( 0, 0, 0, 0 );
        filterRow->addWidget( processFilterInvertCheck_ );
        filterRow->addWidget( processFilterCaseCheck_ );
        filterRow->addWidget( new QLabel( tr( "Group" ), processPanel_ ) );
        filterRow->addWidget( processFilterGroupEdit_ );

        processStopOnFailureCheck_ = new QCheckBox( tr( "Stop the response if it fails" ),
                                                    processPanel_ );
        named( processStopOnFailureCheck_, "responseStepProcessStopOnFailure" );
        processStopOnFailureCheck_->setToolTip(
            tr( "A program that fails to start, exits with a code other than 0 or times out "
                "ends the response's run." ) );
        auto* outputRow = createProcessOutputRow();

        auto* processLayout = new QFormLayout( processPanel_ );
        processLayout->setContentsMargins( 0, 0, 0, 0 );
        processLayout->addRow( tr( "Program" ), programRow );
        processLayout->addRow( tr( "Arguments" ), argumentsColumn );
        processLayout->addRow( tr( "Working directory" ), processWorkingDirectoryEdit_ );
        processLayout->addRow( QString(), waitRow );
        processLayout->addRow( QString(), captureRow );
        processLayout->addRow( tr( "Filter" ), processFilterPatternEdit_ );
        processLayout->addRow( QString(), filterRow );
        processLayout->addRow( tr( "Kept output" ), outputRow );
        processLayout->addRow( QString(), processOutputHint_ );
        processLayout->addRow( QString(), processStopOnFailureCheck_ );

        connect( processWaitCheck_, &QCheckBox::toggled, this,
                 [ this ]( bool ) { updateProcessState(); } );
        connect( processCaptureCheck_, &QCheckBox::toggled, this,
                 [ this ]( bool ) { updateProcessState(); } );
        connect( processOutputTabCombo_, qOverload<int>( &QComboBox::currentIndexChanged ), this,
                 [ this ]( int ) { updateProcessState(); } );
        setProcess( ResponseProcessStep{} );
    }

    // #259c: where the kept lines go besides the Responses log: a tab (off, "Process output" or a
    // named one) and a marker in the source tab.
    QHBoxLayout* createProcessOutputRow()
    {
        processOutputTabCombo_ = new QComboBox( processPanel_ );
        processOutputTabCombo_->setObjectName( QStringLiteral( "responseStepProcessOutputTab" ) );
        processOutputTabCombo_->addItem( tr( "No tab" ), QStringLiteral( "off" ) );
        processOutputTabCombo_->addItem( tr( "\"%1\" tab" ).arg( responseProcessDefaultOutputTab() ),
                                         QStringLiteral( "default" ) );
        processOutputTabCombo_->addItem( tr( "Named tab" ), QStringLiteral( "named" ) );
        processOutputTabCombo_->setToolTip(
            tr( "Also write the kept lines to a CILogg tab: one CILogg opens beside the tab whose "
                "line fired, and follows." ) );
        processOutputTabNameEdit_ = new QLineEdit( processPanel_ );
        processOutputTabNameEdit_->setObjectName(
            QStringLiteral( "responseStepProcessOutputTabName" ) );
        processOutputTabNameEdit_->setPlaceholderText( tr( "Tab name" ) );
        // QLineEdit counts UTF-16 units; the rule counts code points (a character outside the
        // Basic Multilingual Plane is two units, one code point), checked when the step is saved.
        // Room for MaxOutputTabNameChars of either, so no valid name is cut when it is shown.
        processOutputTabNameEdit_->setMaxLength(
            2 * cilogg::plugins::processstep::MaxOutputTabNameChars );
        processOutputMarkerCheck_ = new QCheckBox( tr( "Add a marker to the source tab" ),
                                                   processPanel_ );
        processOutputMarkerCheck_->setObjectName(
            QStringLiteral( "responseStepProcessOutputMarker" ) );
        processOutputMarkerCheck_->setToolTip(
            tr( "Add the kept lines (a summary when they are long) to the tab whose line fired, "
                "as a marker." ) );
        processOutputHint_ = new QLabel(
            tr( "Kept lines always go to the Responses log. When the program is waited for, the "
                "next steps can use ${output} (its kept lines) and ${exit_code}." ),
            processPanel_ );
        processOutputHint_->setObjectName( QStringLiteral( "responseStepProcessOutputHint" ) );
        processOutputHint_->setWordWrap( true );
        auto* row = new QHBoxLayout;
        row->setContentsMargins( 0, 0, 0, 0 );
        row->addWidget( processOutputTabCombo_ );
        row->addWidget( processOutputTabNameEdit_, 1 );
        row->addWidget( processOutputMarkerCheck_ );
        return row;
    }

    // The output tab a step names, as the tab choice and the name show it.
    void setProcessOutputTab( const QString& tab )
    {
        const auto choice = tab.isEmpty()                              ? QStringLiteral( "off" )
                            : tab == responseProcessDefaultOutputTab() ? QStringLiteral( "default" )
                                                                       : QStringLiteral( "named" );
        processOutputTabCombo_->setCurrentIndex( processOutputTabCombo_->findData( choice ) );
        processOutputTabNameEdit_->setText( choice == QLatin1String( "named" ) ? tab : QString{} );
    }

    QString processOutputTab() const
    {
        const auto choice = processOutputTabCombo_->currentData().toString();
        if ( choice == QLatin1String( "default" ) ) {
            return responseProcessDefaultOutputTab();
        }
        return choice == QLatin1String( "named" ) ? processOutputTabNameEdit_->text().trimmed()
                                                  : QString{};
    }

    bool namedOutputTabWithoutName() const
    {
        return processOutputTabCombo_->currentData().toString() == QLatin1String( "named" )
               && processOutputTabNameEdit_->text().trimmed().isEmpty();
    }

    void setProcess( const ResponseProcessStep& process )
    {
        shownProcess_ = process;
        processProgramEdit_->setText( process.program );
        // The step's own arguments, kept as they are unless the text is edited (#259b review
        // round 3): one per line, when that reads back the same; else each quoted and escaped, read
        // only, with a note.
        shownArguments_ = process.arguments;
        processArgumentsEdit_->setPlainText( process.arguments.join( QLatin1Char( '\n' ) ) );
        const bool onePerLine
            = processArgumentsFromLines( processArgumentsEdit_->toPlainText() ) == process.arguments;
        if ( !onePerLine ) {
            QStringList quoted;
            for ( const auto& argument : process.arguments ) {
                quoted.append( responseProcessQuotedText( argument ) );
            }
            processArgumentsEdit_->setPlainText( quoted.join( QLatin1Char( '\n' ) ) );
        }
        processArgumentsEdit_->setReadOnly( !onePerLine );
        processArgumentsNote_->setVisible( !onePerLine );
        shownArgumentsText_ = processArgumentsEdit_->toPlainText();
        processWorkingDirectoryEdit_->setText( process.workingDirectory );
        processWaitCheck_->setChecked( process.wait );
        processTimeoutSpin_->setValue( process.timeoutMs );
        processCaptureCheck_->setChecked( process.capture );
        processCaptureStderrCheck_->setChecked( process.captureStderr );
        processFilterPatternEdit_->setText( process.filter.pattern );
        processFilterInvertCheck_->setChecked( process.filter.invert );
        processFilterCaseCheck_->setChecked( process.filter.caseInsensitive );
        processFilterGroupEdit_->setText( process.filter.group );
        processStopOnFailureCheck_->setChecked( process.stopOnFailure );
        setProcessOutputTab( process.outputTab );
        processOutputMarkerCheck_->setChecked( process.outputMarker );
        updateProcessState();
    }

    ResponseProcessStep processStep() const
    {
        ResponseProcessStep process;
        process.program = processProgramEdit_->text().trimmed();
        // One argument per line; an empty line is no argument. Text that was not edited keeps the
        // step's own arguments exactly (#259b review round 3).
        const auto argumentsText = processArgumentsEdit_->toPlainText();
        process.arguments = argumentsText == shownArgumentsText_
                                ? shownArguments_
                                : processArgumentsFromLines( argumentsText );
        process.workingDirectory = processWorkingDirectoryEdit_->text().trimmed();
        process.wait = processWaitCheck_->isChecked();
        process.timeoutMs = processTimeoutSpin_->value();
        process.capture = processCaptureCheck_->isChecked();
        process.captureStderr = processCaptureStderrCheck_->isChecked();
        process.filter.pattern = processFilterPatternEdit_->text();
        process.filter.invert = processFilterInvertCheck_->isChecked();
        process.filter.caseInsensitive = processFilterCaseCheck_->isChecked();
        process.filter.group = processFilterGroupEdit_->text().trimmed();
        process.stopOnFailure = processStopOnFailureCheck_->isChecked();
        process.outputTab = processOutputTab();
        process.outputMarker = processOutputMarkerCheck_->isChecked();
        carryResponseProcessStepSource( &process, shownProcess_ );
        return process;
    }

    // The timeout applies while waiting; stderr, the filter and where the kept lines go while
    // capturing; the tab name to a named tab.
    void updateProcessState()
    {
        processTimeoutSpin_->setEnabled( processWaitCheck_->isChecked() );
        const bool capture = processCaptureCheck_->isChecked();
        processCaptureStderrCheck_->setEnabled( capture );
        processFilterPatternEdit_->setEnabled( capture );
        processFilterInvertCheck_->setEnabled( capture );
        processFilterCaseCheck_->setEnabled( capture );
        processFilterGroupEdit_->setEnabled( capture );
        processOutputTabCombo_->setEnabled( capture );
        processOutputTabNameEdit_->setEnabled(
            capture
            && processOutputTabCombo_->currentData().toString() == QLatin1String( "named" ) );
        processOutputMarkerCheck_->setEnabled( capture );
    }

    ActionSequence inlineSequence() const
    {
        ActionSequence sequence;
        bool typeOk = false;
        sequence.type
            = actionSequenceTypeFromString( inlineTypeCombo_->currentData().toString(), &typeOk );
        if ( !typeOk ) {
            sequence.type = ActionSequenceType::String;
        }
        sequence.value = inlineValueEdit_->toPlainText();
        return sequence;
    }

    void updateState()
    {
        const bool hasActions = actionCombo_->count() > 0 && currentActionId() >= 0;
        actionCombo_->setEnabled( hasActions );
        rebuildChoiceEditors();
        rebuildBindingEditors();
        displayedActionId_ = currentActionId();
        updateKindVisibility();
    }

    // Shows the fields of the chosen kind; an inline step needs no saved action, a saved-action
    // step needs one to link.
    void updateKindVisibility()
    {
        const bool inlineKind = isInlineKind();
        const bool processKind = isProcessKind();
        actionPanel_->setVisible( !inlineKind && !processKind );
        inlinePanel_->setVisible( inlineKind );
        processPanel_->setVisible( processKind );
        noActionsLabel_->setVisible( actions_.isEmpty() );
        const bool hasActions = actionCombo_->count() > 0 && currentActionId() >= 0;
        if ( auto* okButton = buttons_->button( QDialogButtonBox::Ok ) ) {
            okButton->setEnabled( inlineKind || processKind || hasActions );
        }
    }

    struct BindingRow {
        ActionParameterDefinition field;
        QComboBox* source = nullptr;
        QLineEdit* value = nullptr;
    };

    void rebuildBindingEditors()
    {
        bindingRows_.clear();
        bindingTable_->setRowCount( 0 );
        const auto* action = currentAction();
        if ( !action ) {
            return;
        }
        const auto raw = QJsonDocument::fromJson( parametersEdit_->toPlainText().toUtf8() )
                             .object()
                             .toVariantMap();
        for ( const auto& field : action->parameters.fields ) {
            const auto row = bindingTable_->rowCount();
            bindingTable_->insertRow( row );
            bindingTable_->setItem( row, 0,
                                    new QTableWidgetItem( field.label.isEmpty() ? field.name
                                                                                : field.label ) );
            auto* source = new QComboBox( bindingTable_ );
            source->addItem( tr( "Literal" ), responseParameterBindingSourceToString(
                                                   ResponseParameterBindingSource::Literal ) );
            source->addItem( tr( "Capture" ), responseParameterBindingSourceToString(
                                                   ResponseParameterBindingSource::Capture ) );
            source->addItem( tr( "Expression" ), responseParameterBindingSourceToString(
                                                   ResponseParameterBindingSource::Expression ) );
            auto* value = new QLineEdit( bindingTable_ );
            value->setPlaceholderText( field.type == ActionParameterType::Choice
                                           || field.type == ActionParameterType::MultiChoice
                                       ? tr( "Use choice controls below for literal values" )
                                       : tr( "Value, capture name, or expression" ) );
            const auto binding = raw.contains( field.name )
                                     ? responseParameterBindingFromVariant( raw.value( field.name ) )
                                     : ResponseParameterBinding{ ResponseParameterBindingSource::Literal,
                                                                 field.defaultValue };
            auto bindingSource = binding.source;
            if ( bindingSource == ResponseParameterBindingSource::Legacy ) {
                const auto text = binding.value.toString();
                bindingSource = text.startsWith( QLatin1String( "${" ) )
                                    ? ResponseParameterBindingSource::Capture
                                    : ResponseParameterBindingSource::Literal;
            }
            source->setCurrentIndex( source->findData(
                responseParameterBindingSourceToString( bindingSource ) ) );
            auto textValue = binding.value.toString();
            if ( bindingSource == ResponseParameterBindingSource::Capture
                 && textValue.startsWith( QLatin1String( "${" ) )
                 && textValue.endsWith( QLatin1Char( '}' ) ) ) {
                textValue = textValue.mid( 2, textValue.size() - 3 );
            }
            value->setText( textValue );
            bindingTable_->setCellWidget( row, 1, source );
            bindingTable_->setCellWidget( row, 2, value );
            bindingRows_.push_back( { field, source, value } );
        }
    }

    struct ChoiceEditor {
        QString name;
        ActionParameterType type = ActionParameterType::Choice;
        ActionMultiValueMode multiValueMode = ActionMultiValueMode::CommaSeparated;
        QComboBox* combo = nullptr;
        QButtonGroup* buttonGroup = nullptr;
        QVector<QAbstractButton*> buttons;

        QVariant value() const
        {
            if ( combo ) {
                return combo->currentData();
            }
            if ( buttonGroup && type == ActionParameterType::Choice ) {
                const auto* button = buttonGroup->checkedButton();
                return button ? button->property( "choiceValue" ) : QVariant();
            }

            QVariantList values;
            for ( auto* button : buttons ) {
                if ( button->isChecked() ) {
                    values.push_back( button->property( "choiceValue" ) );
                }
            }
            return values;
        }
    };

    const ActionDefinition* currentAction() const
    {
        const auto actionId = currentActionId();
        for ( const auto& action : actions_ ) {
            if ( action.id == actionId ) {
                return &action;
            }
        }
        return nullptr;
    }

    static bool choiceValueMatches( const QVariant& choice, const QVariant& selected )
    {
        if ( choice == selected ) {
            return true;
        }
        return choice.toString().trimmed() == selected.toString().trimmed();
    }

    static bool selectedContains( const QVariant& selected, const QVariant& choice )
    {
        if ( selected.typeId() == QMetaType::QVariantList
             || selected.typeId() == QMetaType::QStringList ) {
            const auto values = selected.toList();
            return std::any_of( values.cbegin(), values.cend(),
                                [&choice]( const QVariant& value ) {
                                    return choiceValueMatches( value, choice );
                                } );
        }
        bool ok = false;
        const auto mask = selected.toLongLong( &ok );
        if ( ok && choice.canConvert<qlonglong>() ) {
            const auto bit = choice.toLongLong( &ok );
            return ok && bit != 0 && ( mask & bit ) == bit;
        }
        return choiceValueMatches( selected, choice );
    }

    void clearChoiceEditors()
    {
        choiceEditors_.clear();
        while ( choiceParametersLayout_->count() > 0 ) {
            auto* item = choiceParametersLayout_->takeAt( 0 );
            if ( item->widget() ) {
                delete item->widget();
            }
            delete item;
        }
    }

    void rebuildChoiceEditors()
    {
        clearChoiceEditors();
        const auto* action = currentAction();
        if ( !action ) {
            choiceParametersPanel_->setVisible( false );
            return;
        }

        const auto parameters = QJsonDocument::fromJson( parametersEdit_->toPlainText().toUtf8() )
                                     .object()
                                     .toVariantMap();
        for ( const auto& field : action->parameters.fields ) {
            if ( ( field.type != ActionParameterType::Choice
                   && field.type != ActionParameterType::MultiChoice )
                 || field.choices.isEmpty() ) {
                continue;
            }

            ChoiceEditor editor;
            editor.name = field.name;
            editor.type = field.type;
            editor.multiValueMode = field.multiValueMode;
            auto selected = parameters.value( field.name );
            if ( selected.isValid() ) {
                const auto binding = responseParameterBindingFromVariant( selected );
                if ( binding.source == ResponseParameterBindingSource::Capture
                     || binding.source == ResponseParameterBindingSource::Expression ) {
                    selected = {};
                }
                else {
                    selected = binding.value;
                }
            }
            if ( !selected.isValid() ) {
                selected = field.defaultValue;
            }
            const bool isRadio = field.type == ActionParameterType::Choice
                                 && field.presentation == ActionParameterPresentation::RadioButtons;
            if ( field.type == ActionParameterType::Choice && !isRadio ) {
                editor.combo = new QComboBox( choiceParametersPanel_ );
                editor.combo->setObjectName( QStringLiteral( "responseActionParameter_%1" ).arg( field.name ) );
                editor.combo->setAccessibleName( field.label.isEmpty() ? field.name : field.label );
                if ( !field.required ) {
                    editor.combo->addItem( tr( "(use default / omit)" ), QVariant() );
                }
                for ( const auto& choice : field.choices ) {
                    editor.combo->addItem( choice.label, choice.value );
                }
                int index = field.required ? -1 : 0;
                if ( selected.isValid() && !selected.toString().contains( QLatin1String( "${" ) ) ) {
                    for ( int choiceIndex = 0; choiceIndex < field.choices.size(); ++choiceIndex ) {
                        if ( choiceValueMatches( field.choices.at( choiceIndex ).value, selected ) ) {
                            index = choiceIndex + ( field.required ? 0 : 1 );
                            break;
                        }
                    }
                }
                editor.combo->setCurrentIndex( index >= 0 && index < editor.combo->count() ? index : -1 );
                choiceParametersLayout_->addRow( field.label.isEmpty() ? field.name : field.label,
                                                  editor.combo );
            }
            else {
                auto* container = new QWidget( choiceParametersPanel_ );
                auto* layout = new QVBoxLayout( container );
                layout->setContentsMargins( 0, 0, 0, 0 );
                editor.buttonGroup = new QButtonGroup( container );
                editor.buttonGroup->setExclusive( field.type == ActionParameterType::Choice );
                for ( const auto& choice : field.choices ) {
                    QAbstractButton* button = nullptr;
                    if ( field.type == ActionParameterType::Choice && isRadio ) {
                        button = new QRadioButton( choice.label, container );
                    }
                    else {
                        button = new QCheckBox( choice.label, container );
                    }
                    button->setProperty( "choiceValue", choice.value );
                    button->setObjectName( QStringLiteral( "responseActionParameter_%1_%2" )
                                               .arg( field.name, choice.label ) );
                    editor.buttonGroup->addButton( button );
                    editor.buttons.push_back( button );
                    layout->addWidget( button );
                    if ( selected.isValid() && !selected.toString().contains( QLatin1String( "${" ) )
                         && selectedContains( selected, choice.value ) ) {
                        button->setChecked( true );
                    }
                }
                choiceParametersLayout_->addRow( field.label.isEmpty() ? field.name : field.label,
                                                  container );
            }
            choiceEditors_.push_back( std::move( editor ) );
        }
        choiceParametersPanel_->setVisible( !choiceEditors_.isEmpty() );
    }

    QVector<ActionDefinition> actions_;
    QComboBox* kindCombo_ = nullptr;
    QWidget* actionPanel_ = nullptr;
    QWidget* inlinePanel_ = nullptr;
    QWidget* processPanel_ = nullptr;
    QLineEdit* processProgramEdit_ = nullptr;
    QPlainTextEdit* processArgumentsEdit_ = nullptr;
    QLabel* processArgumentsNote_ = nullptr;
    // The arguments setProcess showed, and the text it showed them as.
    QStringList shownArguments_;
    QString shownArgumentsText_;
    // The step as it was shown (#259b review round 6): an unedited step keeps what only its
    // source holds (a field this CILogg does not know).
    ResponseProcessStep shownProcess_;
    QLineEdit* processWorkingDirectoryEdit_ = nullptr;
    QCheckBox* processWaitCheck_ = nullptr;
    QSpinBox* processTimeoutSpin_ = nullptr;
    QCheckBox* processCaptureCheck_ = nullptr;
    QCheckBox* processCaptureStderrCheck_ = nullptr;
    QLineEdit* processFilterPatternEdit_ = nullptr;
    QCheckBox* processFilterInvertCheck_ = nullptr;
    QCheckBox* processFilterCaseCheck_ = nullptr;
    QLineEdit* processFilterGroupEdit_ = nullptr;
    QCheckBox* processStopOnFailureCheck_ = nullptr;
    QComboBox* processOutputTabCombo_ = nullptr;
    QLineEdit* processOutputTabNameEdit_ = nullptr;
    QCheckBox* processOutputMarkerCheck_ = nullptr;
    QLabel* processOutputHint_ = nullptr;
    QLabel* noActionsLabel_ = nullptr;
    QComboBox* inlineTypeCombo_ = nullptr;
    QPlainTextEdit* inlineValueEdit_ = nullptr;
    QLineEdit* filterEdit_ = nullptr;
    QComboBox* actionCombo_ = nullptr;
    QSpinBox* delaySpin_ = nullptr;
    QPlainTextEdit* parametersEdit_ = nullptr;
    QTableWidget* bindingTable_ = nullptr;
    QPushButton* applyParametersJsonButton_ = nullptr;
    QWidget* choiceParametersPanel_ = nullptr;
    QFormLayout* choiceParametersLayout_ = nullptr;
    QDialogButtonBox* buttons_ = nullptr;
    QVector<ChoiceEditor> choiceEditors_;
    QVector<BindingRow> bindingRows_;
    int displayedActionId_ = -1;
    bool reloadingActionCombo_ = false;
};
} // namespace

ResponseEditDialog::ResponseEditDialog( QWidget* parent )
    : QDialog( parent )
{
    setObjectName( QStringLiteral( "responseEditDialog" ) );
    setWindowTitle( tr( "Edit Response" ) );

    nameEdit_ = new QLineEdit( this );
    nameEdit_->setObjectName( QStringLiteral( "responseNameEdit" ) );
    descriptionEdit_ = new QPlainTextEdit( this );
    descriptionEdit_->setTabChangesFocus( true );
    descriptionEdit_->setMinimumHeight( 80 );

    matchTypeCombo_ = new QComboBox( this );
    matchTypeCombo_->addItem( tr( "String" ), responseMatchTypeToString( ResponseMatchType::String ) );
    matchTypeCombo_->addItem( tr( "Hex String" ), responseMatchTypeToString( ResponseMatchType::HexString ) );
    matchTypeCombo_->addItem( tr( "Regex" ), responseMatchTypeToString( ResponseMatchType::Regex ) );
    matchTypeCombo_->addItem( tr( "Wildcard" ), responseMatchTypeToString( ResponseMatchType::Wildcard ) );

    lineEndingCombo_ = new QComboBox( this );
    lineEndingCombo_->addItem( tr( "CRLF (\\r\\n)" ), QStringLiteral( "crlf" ) );
    lineEndingCombo_->addItem( tr( "LF (\\n)" ), QStringLiteral( "lf" ) );
    lineEndingCombo_->addItem( tr( "CR (\\r)" ), QStringLiteral( "cr" ) );
    const auto lineEndingIndex
        = lineEndingCombo_->findData( Configuration::get().defaultActionEditorLineEnding() );
    lineEndingCombo_->setCurrentIndex( lineEndingIndex >= 0 ? lineEndingIndex : 0 );

    stringValueEdit_ = new QPlainTextEdit( this );
    stringValueEdit_->setTabChangesFocus( true );
    stringValueEdit_->setMinimumHeight( 70 );
    stringValueEdit_->installEventFilter( this );

    hexValueEdit_ = new QPlainTextEdit( this );
    hexValueEdit_->setTabChangesFocus( true );
    hexValueEdit_->setMinimumHeight( 70 );

    expressionValueEdit_ = new QPlainTextEdit( this );
    expressionValueEdit_->setTabChangesFocus( true );
    expressionValueEdit_->setMinimumHeight( 100 );

    auto* literalPage = new QWidget( this );
    auto* literalLayout = new QFormLayout( literalPage );
    literalLayout->addRow( tr( "String value" ), stringValueEdit_ );
    literalLayout->addRow( tr( "Hex string value" ), hexValueEdit_ );

    auto* expressionPage = new QWidget( this );
    auto* expressionLayout = new QVBoxLayout( expressionPage );
    expressionLayout->setContentsMargins( 0, 0, 0, 0 );
    expressionLayout->addWidget( expressionValueEdit_ );

    matchEditorStack_ = new QStackedWidget( this );
    matchEditorStack_->addWidget( literalPage );
    matchEditorStack_->addWidget( expressionPage );

    // Every step, saved action or inline (#259), each with its delay from the previous step.
    stepsTable_ = new QTableWidget( this );
    stepsTable_->setObjectName( QStringLiteral( "responseStepsTable" ) );
    stepsTable_->setColumnCount( 2 );
    stepsTable_->setHorizontalHeaderLabels( { tr( "Step" ), tr( "Delay (ms)" ) } );
    stepsTable_->horizontalHeader()->setStretchLastSection( false );
    stepsTable_->horizontalHeader()->setSectionResizeMode( 0, QHeaderView::Stretch );
    stepsTable_->horizontalHeader()->setSectionResizeMode( 1, QHeaderView::ResizeToContents );
    stepsTable_->verticalHeader()->setVisible( false );
    stepsTable_->setSelectionBehavior( QAbstractItemView::SelectRows );
    stepsTable_->setSelectionMode( QAbstractItemView::SingleSelection );
    stepsTable_->setEditTriggers( QAbstractItemView::NoEditTriggers );
    stepsTable_->setMinimumHeight( 140 );

    addStepButton_ = new QPushButton( tr( "Add" ), this );
    editStepButton_ = new QPushButton( tr( "Edit" ), this );
    deleteStepButton_ = new QPushButton( tr( "Delete" ), this );
    moveStepUpButton_ = new QPushButton( tr( "Move Up" ), this );
    moveStepDownButton_ = new QPushButton( tr( "Move Down" ), this );
    addStepButton_->setObjectName( QStringLiteral( "responseAddStepButton" ) );
    editStepButton_->setObjectName( QStringLiteral( "responseEditStepButton" ) );
    deleteStepButton_->setObjectName( QStringLiteral( "responseDeleteStepButton" ) );
    moveStepUpButton_->setObjectName( QStringLiteral( "responseMoveStepUpButton" ) );
    moveStepDownButton_->setObjectName( QStringLiteral( "responseMoveStepDownButton" ) );

    auto* stepButtonsLayout = new QVBoxLayout;
    stepButtonsLayout->addWidget( addStepButton_ );
    stepButtonsLayout->addWidget( editStepButton_ );
    stepButtonsLayout->addWidget( deleteStepButton_ );
    stepButtonsLayout->addSpacing( 12 );
    stepButtonsLayout->addWidget( moveStepUpButton_ );
    stepButtonsLayout->addWidget( moveStepDownButton_ );
    stepButtonsLayout->addStretch( 1 );

    auto* stepsLayout = new QHBoxLayout;
    stepsLayout->addWidget( stepsTable_, 1 );
    stepsLayout->addLayout( stepButtonsLayout );

    commentEdit_ = new QPlainTextEdit( this );
    commentEdit_->setTabChangesFocus( true );
    commentEdit_->setMinimumHeight( 70 );

    linebreakCheck_ = new QCheckBox( tr( "Insert line break" ), this );
    timestampCheck_ = new QCheckBox( tr( "Prefix timestamp" ), this );
    snapshotCheck_ = new QCheckBox( tr( "Request snapshot" ), this );
    stopCommunicationCheck_ = new QCheckBox( tr( "Stop communication" ), this );
    skipIfRunningCheck_ = new QCheckBox( tr( "Skip if still running" ), this );
    skipIfRunningCheck_->setObjectName( QStringLiteral( "responseSkipIfRunningCheck" ) );
    skipIfRunningCheck_->setToolTip( tr( "A match while a program this response started on the "
                                         "tab still runs starts no new run." ) );

    auto* formLayout = new QFormLayout;
    formLayout->addRow( tr( "Name" ), nameEdit_ );
    formLayout->addRow( tr( "Description" ), descriptionEdit_ );
    formLayout->addRow( tr( "Match type" ), matchTypeCombo_ );
    formLayout->addRow( tr( "Enter inserts" ), lineEndingCombo_ );
    formLayout->addRow( tr( "Match value" ), matchEditorStack_ );
    formLayout->addRow( tr( "Steps" ), stepsLayout );
    formLayout->addRow( tr( "Comment" ), commentEdit_ );
    formLayout->addRow( QString(), linebreakCheck_ );
    formLayout->addRow( QString(), timestampCheck_ );
    formLayout->addRow( QString(), snapshotCheck_ );
    formLayout->addRow( QString(), stopCommunicationCheck_ );
    formLayout->addRow( QString(), skipIfRunningCheck_ );

    buttons_ = new QDialogButtonBox( QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this );
    connect( buttons_, &QDialogButtonBox::accepted, this, &ResponseEditDialog::accept );
    connect( buttons_, &QDialogButtonBox::rejected, this, &ResponseEditDialog::reject );
    connect( addButton( tr( "Edit as JSON…" ), QStringLiteral( "responseEditJsonButton" ) ),
             &QPushButton::clicked, this, &ResponseEditDialog::editAsJson );

    noteLabel_ = new QLabel( this );
    noteLabel_->setObjectName( QStringLiteral( "responseEditNote" ) );
    noteLabel_->setWordWrap( true );
    noteLabel_->setVisible( false );

    auto* layout = new QVBoxLayout( this );
    layout->addWidget( noteLabel_ );
    layout->addLayout( formLayout );
    layout->addWidget( buttons_ );
    setLayout( layout );

    connect( stringValueEdit_, &QPlainTextEdit::textChanged, this, &ResponseEditDialog::syncHexFromString );
    connect( hexValueEdit_, &QPlainTextEdit::textChanged, this, &ResponseEditDialog::syncStringFromHex );
    connect( matchTypeCombo_, qOverload<int>( &QComboBox::currentIndexChanged ),
             this, [this]( int ) { updateMatchEditorMode(); } );
    connect( addStepButton_, &QPushButton::clicked, this, &ResponseEditDialog::addStep );
    connect( editStepButton_, &QPushButton::clicked, this, &ResponseEditDialog::editSelectedStep );
    connect( deleteStepButton_, &QPushButton::clicked, this, &ResponseEditDialog::deleteSelectedStep );
    connect( moveStepUpButton_, &QPushButton::clicked, this, [this]() { moveSelectedStep( -1 ); } );
    connect( moveStepDownButton_, &QPushButton::clicked, this, [this]() { moveSelectedStep( 1 ); } );
    connect( stepsTable_, &QTableWidget::itemDoubleClicked, this, [this]() { editSelectedStep(); } );
    connect( stepsTable_, &QTableWidget::itemSelectionChanged, this, [this]() {
        const auto row = selectedStepRow();
        const bool hasSelection = row >= 0;
        editStepButton_->setEnabled( hasSelection );
        deleteStepButton_->setEnabled( hasSelection );
        moveStepUpButton_->setEnabled( hasSelection && row > 0 );
        moveStepDownButton_->setEnabled( hasSelection && row >= 0 && row < steps_.size() - 1 );
    } );

    refreshStepTable();
}

void ResponseEditDialog::setResponse( const ResponseDefinition& response,
                                      const QVector<ActionDefinition>& actions )
{
    actions_ = actions;
    response_ = response;
    populateFromResponse( response );
}

ResponseDefinition ResponseEditDialog::response() const
{
    return response_;
}

void ResponseEditDialog::setNote( const QString& text )
{
    noteLabel_->setText( text );
    noteLabel_->setVisible( !text.isEmpty() );
    packResponse_ = true;
}

QPushButton* ResponseEditDialog::addButton( const QString& text, const QString& objectName )
{
    auto* button = buttons_->addButton( text, QDialogButtonBox::ActionRole );
    button->setObjectName( objectName );
    button->setAccessibleName( QString( text ).remove( QChar( 0x2026 ) ).trimmed() );
    return button;
}

void ResponseEditDialog::editAsJson()
{
    // Not validated here (#259b review round 7): a response the validation refuses (a kept step
    // the safety rules refuse, say) must open, to be fixed as text. Apply validates the text, and
    // OK in the form validates the form.
    readForm();
    // The id and the place in the list are not the text's to change.
    const auto id = response_.id;
    const auto order = response_.order;
    auto map = responseDefinitionToVariantMap( response_ );
    map.remove( QStringLiteral( "order" ) );
    std::optional<ResponseDefinition> parsed;
    const auto edited = editJsonText(
        this, tr( "Edit Response as JSON" ), jsonObjectText( map ),
        [ & ]( const QString& text ) -> QString {
            QString error;
            const auto object = parseJsonObjectText( text, &error );
            if ( !error.isEmpty() ) {
                return error;
            }
            if ( object.value( QStringLiteral( "id" ), id ).toInt() != id ) {
                return tr( "The id cannot change: it stays %1." ).arg( id );
            }
            auto definition = responseDefinitionFromVariantMap( object, &error );
            if ( !error.isEmpty() ) {
                return error;
            }
            definition.id = id;
            definition.order = order;
            parsed = definition;
            return {};
        } );
    if ( edited && parsed ) {
        response_ = *parsed;
        populateFromResponse( response_ );
    }
}

bool ResponseEditDialog::eventFilter( QObject* watched, QEvent* event )
{
    if ( watched == stringValueEdit_ && event->type() == QEvent::KeyPress ) {
        const auto* keyEvent = static_cast<QKeyEvent*>( event );
        if ( ( keyEvent->key() == Qt::Key_Return || keyEvent->key() == Qt::Key_Enter )
             && keyEvent->modifiers() == Qt::NoModifier ) {
            auto cursor = stringValueEdit_->textCursor();
            cursor.insertText(
                lineEndingEscapeText( lineEndingCombo_->currentData().toString() ) );
            stringValueEdit_->setTextCursor( cursor );
            return true;
        }
    }

    return QDialog::eventFilter( watched, event );
}

void ResponseEditDialog::accept()
{
    if ( collect() ) {
        // Asked here, stored by the caller once the response is saved (#259b review round 2).
        processesAllowed_
            = !packResponse_ && askResponseProcessApproval( this, response_, tr( "Edit Response" ) );
        QDialog::accept();
    }
}

bool ResponseEditDialog::processesAllowed() const
{
    return processesAllowed_;
}

bool ResponseEditDialog::collect()
{
    readForm();
    QString errorMessage;
    if ( !validateResponseDefinition( response_, &errorMessage ) ) {
        QMessageBox::warning( this, tr( "Edit Response" ), errorMessage );
        return false;
    }
    return true;
}

void ResponseEditDialog::readForm()
{
    response_.name = nameEdit_->text().trimmed();
    response_.description = descriptionEdit_->toPlainText().trimmed();
    bool ok = false;
    response_.match.type = responseMatchTypeFromString(
        matchTypeCombo_->currentData().toString(), &ok );
    if ( !ok ) {
        response_.match.type = ResponseMatchType::String;
    }

    if ( response_.match.type == ResponseMatchType::String ) {
        const auto stringBytes = displayedStringToBytes( stringValueEdit_->toPlainText() );
        response_.match.value = QString::fromLatin1( stringBytes.constData(), stringBytes.size() );
        response_.match.compiled = QRegularExpression();
    }
    else if ( response_.match.type == ResponseMatchType::HexString ) {
        response_.match.value = hexValueEdit_->toPlainText().trimmed();
        response_.match.compiled = QRegularExpression();
    }
    else {
        response_.match.value = expressionValueEdit_->toPlainText().trimmed();
        if ( response_.match.type == ResponseMatchType::Regex ) {
            response_.match.compiled = QRegularExpression( response_.match.value );
        }
        else {
            response_.match.compiled = QRegularExpression(
                QRegularExpression::wildcardToRegularExpression( response_.match.value ),
                QRegularExpression::CaseInsensitiveOption );
        }
    }

    // The steps hold every inline action, a legacy one included (#259).
    response_.response.steps = steps_;
    response_.response.hasInlineAction = false;
    response_.response.inlineAction = {};
    syncResponseActionId( &response_.response );
    response_.response.comment = commentEdit_->toPlainText().trimmed();
    response_.response.linebreak = linebreakCheck_->isChecked();
    response_.response.timestamp = timestampCheck_->isChecked();
    response_.response.snapshot = snapshotCheck_->isChecked();
    response_.response.stopCommunication = stopCommunicationCheck_->isChecked();
    response_.response.skipIfRunning = skipIfRunningCheck_->isChecked();
}

bool askResponseProcessApproval( QWidget* parent, const ResponseDefinition& response,
                                 const QString& title )
{
    // A response that starts programs runs them only once the user allowed exactly these (#259b):
    // asked when they are new or changed. No saves it all the same; it runs none of its steps
    // until they are allowed.
    if ( responseProcessPrograms( response ).isEmpty()
         || ActionsManager::instance().processesApproved( response ) ) {
        return false;
    }
    // Each full command: program, arguments and working directory (independent review of #259b).
    // Plain text, as the pack questions are (#259b review round 5): rich text would fold "a     b"
    // into "a b", so two different arguments could look the same; plain text shows every space
    // and needs no HTML escaping (the commands spell out their line breaks and controls).
    QMessageBox question( QMessageBox::Warning, title,
                          ResponseEditDialog::tr( "This response starts programs:\n\n%1\n\n"
                                                  "They run on this computer, with your "
                                                  "permissions, whenever the response matches. "
                                                  "Allow?" )
                              .arg( responseProcessCommands( response ).join( QLatin1Char( '\n' ) ) ),
                          QMessageBox::Yes | QMessageBox::No, parent );
    question.setObjectName( QStringLiteral( "responseProcessApprovalBox" ) );
    question.setTextFormat( Qt::PlainText );
    question.setDefaultButton( QMessageBox::No );
    return question.exec() == QMessageBox::Yes;
}

void ResponseEditDialog::populateFromResponse( const ResponseDefinition& response )
{
    nameEdit_->setText( response.name );
    descriptionEdit_->setPlainText( response.description );
    const auto matchIndex
        = matchTypeCombo_->findData( responseMatchTypeToString( response.match.type ) );
    matchTypeCombo_->setCurrentIndex( matchIndex >= 0 ? matchIndex : 0 );
    setLiteralEditors( response.match );
    expressionValueEdit_->setPlainText( response.match.value );

    // A legacy inline action shows as the first step (#259).
    steps_ = effectiveResponseSteps( response.response );
    refreshStepTable();

    commentEdit_->setPlainText( response.response.comment );
    linebreakCheck_->setChecked( response.response.linebreak );
    timestampCheck_->setChecked( response.response.timestamp );
    snapshotCheck_->setChecked( response.response.snapshot );
    stopCommunicationCheck_->setChecked( response.response.stopCommunication );
    skipIfRunningCheck_->setChecked( response.response.skipIfRunning );
    updateMatchEditorMode();
}

void ResponseEditDialog::setLiteralEditors( const ResponseMatchDefinition& match )
{
    syncingLiteralEditors_ = true;
    const QSignalBlocker stringBlocker( stringValueEdit_ );
    const QSignalBlocker hexBlocker( hexValueEdit_ );

    if ( match.type == ResponseMatchType::HexString ) {
        const auto decoded = decodeHexStringToBytes( match.value );
        stringValueEdit_->setPlainText( decoded.ok ? bytesToDisplayedString( decoded.bytes )
                                                   : QString() );
        hexValueEdit_->setPlainText( decoded.ok ? bytesToHexString( decoded.bytes ) : match.value );
    }
    else {
        const auto bytes = match.value.toLatin1();
        stringValueEdit_->setPlainText( bytesToDisplayedString( bytes ) );
        hexValueEdit_->setPlainText( bytesToHexString( bytes ) );
    }

    syncingLiteralEditors_ = false;
}

void ResponseEditDialog::syncHexFromString()
{
    if ( syncingLiteralEditors_ ) {
        return;
    }

    syncingLiteralEditors_ = true;
    const QSignalBlocker blocker( hexValueEdit_ );
    hexValueEdit_->setPlainText( bytesToHexString( displayedStringToBytes( stringValueEdit_->toPlainText() ) ) );
    syncingLiteralEditors_ = false;
}

void ResponseEditDialog::syncStringFromHex()
{
    if ( syncingLiteralEditors_ ) {
        return;
    }

    const auto decoded = decodeHexStringToBytes( hexValueEdit_->toPlainText() );
    if ( !decoded.ok ) {
        return;
    }

    syncingLiteralEditors_ = true;
    const QSignalBlocker blocker( stringValueEdit_ );
    stringValueEdit_->setPlainText( bytesToDisplayedString( decoded.bytes ) );
    syncingLiteralEditors_ = false;
}

void ResponseEditDialog::updateMatchEditorMode()
{
    bool ok = false;
    const auto type = responseMatchTypeFromString( matchTypeCombo_->currentData().toString(), &ok );
    if ( !ok ) {
        matchEditorStack_->setCurrentIndex( 0 );
        return;
    }

    const bool literalMode = type == ResponseMatchType::String || type == ResponseMatchType::HexString;
    if ( literalMode ) {
        ResponseMatchDefinition match;
        match.type = type;
        if ( type == ResponseMatchType::HexString ) {
            match.value = hexValueEdit_->toPlainText().trimmed();
        }
        else {
            const auto stringBytes = displayedStringToBytes( stringValueEdit_->toPlainText() );
            match.value = QString::fromLatin1( stringBytes.constData(), stringBytes.size() );
        }
        if ( stringValueEdit_->toPlainText().isEmpty() && hexValueEdit_->toPlainText().isEmpty()
             && !expressionValueEdit_->toPlainText().isEmpty() ) {
            match.value = expressionValueEdit_->toPlainText();
            match.type = ResponseMatchType::String;
        }
        setLiteralEditors( match );
    }
    else {
        if ( expressionValueEdit_->toPlainText().isEmpty() ) {
            expressionValueEdit_->setPlainText( stringValueEdit_->toPlainText() );
        }
    }
    matchEditorStack_->setCurrentIndex( literalMode ? 0 : 1 );
}

void ResponseEditDialog::refreshStepTable()
{
    const auto stepCount = static_cast<int>( steps_.size() );
    stepsTable_->setRowCount( stepCount );
    for ( int row = 0; row < stepCount; ++row ) {
        const auto& step = steps_.at( row );
        QString label;
        if ( step.isInline() ) {
            // An inline step shows what it sends, shortened to one line.
            constexpr int MaxShownInlineChars = 48;
            auto value = step.inlineAction.value.simplified();
            if ( value.size() > MaxShownInlineChars ) {
                value = value.left( MaxShownInlineChars ) + QStringLiteral( "..." );
            }
            label = tr( "Inline (%1): %2" ).arg( inlineTypeLabel( step.inlineAction.type ), value );
        }
        else if ( step.isProcess() ) {
            // A process step shows the command it starts (#259b).
            label = tr( "Run: %1" ).arg( ( QStringList{ step.process.program }
                                           + step.process.arguments )
                                             .join( QLatin1Char( ' ' ) ) );
        }
        else if ( step.isUnknown() ) {
            // #322: kept from the actions file as written; the response runs none of its steps.
            label = tr( "Unknown kind '%1' (cannot run; delete it)" ).arg( step.unknownKindText() );
        }
        else {
            // A pack action no enabled pack has is shown by its name (E16c3).
            const bool listed = std::any_of(
                actions_.cbegin(), actions_.cend(),
                [ &step ]( const ActionDefinition& action ) { return action.id == step.actionId; } );
            label = !listed && !step.packAction.isEmpty()
                        ? tr( "%1 (its pack is not enabled)" ).arg( step.packAction )
                        : actionLabel( actions_, step.actionId );
        }
        auto* actionItem = new QTableWidgetItem( label );
        if ( step.isInline() ) {
            actionItem->setToolTip( step.inlineAction.value );
        }
        else if ( step.isProcess() ) {
            actionItem->setToolTip( label );
        }
        actionItem->setData( Qt::UserRole, step.actionId );
        auto* delayItem = new QTableWidgetItem( QString::number( step.delayMs ) );
        delayItem->setData( Qt::UserRole, step.delayMs );
        stepsTable_->setItem( row, 0, actionItem );
        stepsTable_->setItem( row, 1, delayItem );
    }

    const bool hasSelection = selectedStepRow() >= 0;
    editStepButton_->setEnabled( hasSelection );
    deleteStepButton_->setEnabled( hasSelection );
    moveStepUpButton_->setEnabled( hasSelection && selectedStepRow() > 0 );
    moveStepDownButton_->setEnabled( hasSelection && selectedStepRow() >= 0
                                     && selectedStepRow() < stepCount - 1 );
}

int ResponseEditDialog::selectedStepRow() const
{
    const auto ranges = stepsTable_->selectedRanges();
    if ( ranges.isEmpty() ) {
        return -1;
    }
    return ranges.constFirst().topRow();
}

void ResponseEditDialog::addStep()
{
    // Without saved actions the step dialog offers an inline step only: a saved-action step
    // cannot be accepted until an action exists to link.
    ResponseActionStepDialog dialog( actions_, this );
    if ( dialog.exec() != QDialog::Accepted ) {
        return;
    }

    steps_.push_back( dialog.step() );
    refreshStepTable();
    stepsTable_->selectRow( static_cast<int>( steps_.size() ) - 1 );
}

void ResponseEditDialog::editSelectedStep()
{
    const auto row = selectedStepRow();
    if ( row < 0 || row >= steps_.size() ) {
        return;
    }
    const auto& current = steps_.at( row );
    // #322: a step of a kind this CILogg does not know has nothing the editor can show; it is kept,
    // or deleted, as it is.
    if ( current.isUnknown() ) {
        QMessageBox::information(
            this, tr( "Edit Response" ),
            tr( "This step has the kind '%1', which this CILogg does not know, so it cannot be "
                "edited here and the response runs none of its steps. Delete the step, or edit the "
                "response in a CILogg that knows this kind." )
                .arg( current.unknownKindText() ) );
        return;
    }
    // A step that runs a configuration pack's action no enabled pack has: the editor lists no such
    // action, so it would run another one (E16c3). It is kept, or deleted, as it is.
    const bool listed = std::any_of(
        actions_.cbegin(), actions_.cend(),
        [ &current ]( const ActionDefinition& action ) { return action.id == current.actionId; } );
    if ( current.runsAction() && !current.packAction.isEmpty() && !listed ) {
        QMessageBox::information(
            this, tr( "Edit Response" ),
            tr( "This step runs the pack action %1, which no enabled pack has. Enable that pack to "
                "change the step, or delete it." )
                .arg( current.packAction ) );
        return;
    }

    ResponseActionStepDialog dialog( actions_, this );
    dialog.setStep( steps_.at( row ) );
    if ( dialog.exec() != QDialog::Accepted ) {
        return;
    }

    steps_[ row ] = dialog.step();
    refreshStepTable();
    stepsTable_->selectRow( row );
}

void ResponseEditDialog::deleteSelectedStep()
{
    const auto row = selectedStepRow();
    if ( row < 0 || row >= steps_.size() ) {
        return;
    }

    steps_.removeAt( row );
    refreshStepTable();
    if ( row < static_cast<int>( steps_.size() ) ) {
        stepsTable_->selectRow( row );
    }
    else if ( !steps_.isEmpty() ) {
        stepsTable_->selectRow( static_cast<int>( steps_.size() ) - 1 );
    }
}

void ResponseEditDialog::moveSelectedStep( int offset )
{
    const auto row = selectedStepRow();
    if ( row < 0 || row >= steps_.size() ) {
        return;
    }

    const auto targetRow = qBound( 0, row + offset, static_cast<int>( steps_.size() ) - 1 );
    if ( targetRow == row ) {
        return;
    }

    steps_.move( row, targetRow );
    refreshStepTable();
    stepsTable_->selectRow( targetRow );
}
