#include <catch2/catch.hpp>

#include <QJsonArray>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <limits>

#include "actionexpression.h"
#include "actionsconfig.h"
#include "actionsconfigparser.h"
#include "actionsrepository.h"
#include "processstepcases.h"
#include "processstepsafety.h"

namespace {
ResponseActionStep inlineStep( const QString& value, int delayMs,
                               ActionSequenceType type = ActionSequenceType::String )
{
    ResponseActionStep step;
    step.kind = ResponseStepKind::Inline;
    step.delayMs = delayMs;
    step.inlineAction.type = type;
    step.inlineAction.value = value;
    return step;
}

// A response whose steps are a saved action, an inline sequence, another saved action and another
// inline sequence (#259): it needs step kinds.
ResponseDefinition mixedStepsResponse()
{
    ResponseDefinition response;
    response.id = 21;
    response.name = QStringLiteral( "mixed" );
    response.match.value = QStringLiteral( "READY" );
    ResponseActionStep first{ 1, 0 };
    first.parameters = QVariantMap{ { "mode", QStringLiteral( "${1}" ) } };
    response.response.steps = { first, inlineStep( QStringLiteral( "AA 01" ), 50,
                                                   ActionSequenceType::HexString ),
                                { 2, 75 }, inlineStep( QStringLiteral( "BYE ${1}" ), 125 ) };
    response.response.hasActionId = true;
    response.response.actionId = 1;
    return response;
}

void checkMixedSteps( const ResponseActionDefinition& response )
{
    REQUIRE( response.steps.size() == 4 );
    CHECK_FALSE( response.hasInlineAction );
    CHECK( response.hasActionId );
    CHECK( response.actionId == 1 );
    CHECK_FALSE( response.steps.at( 0 ).isInline() );
    CHECK( response.steps.at( 0 ).actionId == 1 );
    CHECK( response.steps.at( 0 ).delayMs == 0 );
    CHECK( response.steps.at( 0 ).parameters.value( "mode" ) == QStringLiteral( "${1}" ) );
    CHECK( response.steps.at( 1 ).isInline() );
    CHECK( response.steps.at( 1 ).inlineAction.type == ActionSequenceType::HexString );
    CHECK( response.steps.at( 1 ).inlineAction.value == QStringLiteral( "AA 01" ) );
    CHECK( response.steps.at( 1 ).delayMs == 50 );
    CHECK_FALSE( response.steps.at( 2 ).isInline() );
    CHECK( response.steps.at( 2 ).actionId == 2 );
    CHECK( response.steps.at( 2 ).delayMs == 75 );
    CHECK( response.steps.at( 3 ).isInline() );
    CHECK( response.steps.at( 3 ).inlineAction.type == ActionSequenceType::String );
    CHECK( response.steps.at( 3 ).inlineAction.value == QStringLiteral( "BYE ${1}" ) );
    CHECK( response.steps.at( 3 ).delayMs == 125 );
}

QVector<ActionDefinition> twoActions()
{
    ActionDefinition first;
    first.id = 1;
    first.name = QStringLiteral( "first" );
    first.sequence.value = QStringLiteral( "ONE" );
    ActionDefinition second = first;
    second.id = 2;
    second.name = QStringLiteral( "second" );
    return { first, second };
}
} // namespace

TEST_CASE( "Response definition roundtrips linked action steps", "[actionsconfig]" )
{
    ResponseDefinition response;
    response.id = 11;
    response.name = QStringLiteral( "ready" );
    response.match.type = ResponseMatchType::String;
    response.match.value = QStringLiteral( "OK" );
    ResponseActionStep firstStep{ 101, 0 };
    firstStep.parameters
        = QVariantMap{ { "mode", QStringLiteral( "${status}" ) }, { "reset", true } };
    response.response.steps = { firstStep, { 202, 125 } };
    response.response.hasActionId = true;
    response.response.actionId = 101;
    response.response.comment = QStringLiteral( "done" );

    const auto map = responseDefinitionToVariantMap( response );
    QString errorMessage;
    const auto roundTripped = responseDefinitionFromVariantMap( map, &errorMessage );

    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( roundTripped.response.steps.size() == 2 );
    REQUIRE( roundTripped.response.steps.at( 0 ).actionId == 101 );
    REQUIRE( roundTripped.response.steps.at( 0 ).delayMs == 0 );
    REQUIRE( roundTripped.response.steps.at( 0 ).parameters == firstStep.parameters );
    REQUIRE( roundTripped.response.steps.at( 1 ).actionId == 202 );
    REQUIRE( roundTripped.response.steps.at( 1 ).delayMs == 125 );
}

TEST_CASE( "Response definition migrates legacy single action id to first step", "[actionsconfig]" )
{
    QVariantMap responseAction;
    responseAction.insert( QStringLiteral( "action_id" ), 77 );
    responseAction.insert( QStringLiteral( "comment" ), QStringLiteral( "legacy" ) );

    QVariantMap match;
    match.insert( QStringLiteral( "type" ), responseMatchTypeToString( ResponseMatchType::String ) );
    match.insert( QStringLiteral( "value" ), QStringLiteral( "READY" ) );

    QVariantMap map;
    map.insert( QStringLiteral( "id" ), 5 );
    map.insert( QStringLiteral( "name" ), QStringLiteral( "legacy response" ) );
    map.insert( QStringLiteral( "description" ), QStringLiteral( "compat" ) );
    map.insert( QStringLiteral( "match" ), match );
    map.insert( QStringLiteral( "response" ), responseAction );

    QString errorMessage;
    const auto response = responseDefinitionFromVariantMap( map, &errorMessage );

    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( response.response.steps.size() == 1 );
    REQUIRE( response.response.steps.front().actionId == 77 );
    REQUIRE( response.response.steps.front().delayMs == 0 );
    REQUIRE( response.response.hasActionId );
    REQUIRE( response.response.actionId == 77 );
}

TEST_CASE( "Response definition rejects negative step delay", "[actionsconfig]" )
{
    ResponseDefinition response;
    response.name = QStringLiteral( "invalid" );
    response.match.type = ResponseMatchType::String;
    response.match.value = QStringLiteral( "BAD" );
    response.response.steps = { { 42, -1 } };
    response.response.hasActionId = true;
    response.response.actionId = 42;

    QString errorMessage;
    REQUIRE_FALSE( validateResponseDefinition( response, &errorMessage ) );
    REQUIRE( errorMessage.contains( "delay" ) );
}

TEST_CASE( "Typed optional choice renders SCHED STATS with and without mode",
           "[actionsconfig][expression]" )
{
    ActionDefinition action;
    action.name = QStringLiteral( "SCHED STATS" );
    action.sequence.type = ActionSequenceType::String;
    action.sequence.value = QStringLiteral( "SCHED STATS:;\r\n" );
    action.expression
        = QStringLiteral( R"(concat("SCHED STATS:", mode == null ? "" : str(mode), ";\r\n"))" );

    ActionParameterDefinition mode;
    mode.name = QStringLiteral( "mode" );
    mode.label = QStringLiteral( "Mode" );
    mode.type = ActionParameterType::Choice;
    mode.presentation = ActionParameterPresentation::ComboBox;
    mode.required = false;
    mode.choices = {
        { QStringLiteral( "Queued" ), 0 },
        { QStringLiteral( "Active" ), 1 },
        { QStringLiteral( "Active + reset" ), 2 },
        { QStringLiteral( "Full" ), 3 },
    };
    action.parameters.fields.push_back( mode );

    const auto withoutMode = actionDefinitionToBytesWithParameters( action, {} );
    REQUIRE( withoutMode.ok );
    REQUIRE( withoutMode.bytes == QByteArray( "SCHED STATS:;\r\n" ) );

    const auto fullMode
        = actionDefinitionToBytesWithParameters( action, { { QStringLiteral( "mode" ), 3 } } );
    REQUIRE( fullMode.ok );
    REQUIRE( fullMode.bytes == QByteArray( "SCHED STATS:3;\r\n" ) );
}

TEST_CASE( "Multi choice bitmask renders EEPROM WRITE", "[actionsconfig][expression]" )
{
    ActionDefinition action;
    action.name = QStringLiteral( "EEPROM WRITE communications" );
    action.sequence.type = ActionSequenceType::String;
    action.sequence.value = QStringLiteral( "EEPROM WRITE:FF0B,00;\r\n" );
    action.expression = QStringLiteral( R"(concat("EEPROM WRITE:FF0B,", hex(comm, 2), ";\r\n"))" );

    ActionParameterDefinition comm;
    comm.name = QStringLiteral( "comm" );
    comm.label = QStringLiteral( "Communication interfaces" );
    comm.type = ActionParameterType::MultiChoice;
    comm.presentation = ActionParameterPresentation::CheckBoxes;
    comm.multiValueMode = ActionMultiValueMode::BitwiseOr;
    comm.choices = {
        { QStringLiteral( "GSM" ), 0x01 },
        { QStringLiteral( "PSTN" ), 0x02 },
        { QStringLiteral( "Ethernet" ), 0x04 },
        { QStringLiteral( "BLE" ), 0x08 },
    };
    action.parameters.fields.push_back( comm );

    QVariantList selected;
    selected << 0x01 << 0x04;
    const auto result = actionDefinitionToBytesWithParameters(
        action, { { QStringLiteral( "comm" ), selected } } );

    REQUIRE( result.ok );
    REQUIRE( result.bytes == QByteArray( "EEPROM WRITE:FF0B,05;\r\n" ) );
}

TEST_CASE( "Typed action fields roundtrip through variant maps", "[actionsconfig]" )
{
    ActionDefinition action;
    action.id = 1001;
    action.name = QStringLiteral( "typed" );
    action.sequence.value = QStringLiteral( "noop" );
    action.expression = QStringLiteral( "utf8(value)" );

    ActionParameterDefinition field;
    field.name = QStringLiteral( "value" );
    field.label = QStringLiteral( "Secret value" );
    field.description = QStringLiteral( "A constrained value" );
    field.type = ActionParameterType::HexBytes;
    field.presentation = ActionParameterPresentation::TextBox;
    field.required = true;
    field.sensitive = true;
    field.remember = false;
    field.defaultValue = QStringLiteral( "AA" );
    field.validationPattern = QStringLiteral( "^[0-9A-Fa-f ]+$" );
    field.expression = QStringLiteral( "hex_bytes(value)" );
    action.parameters.fields.push_back( field );

    const auto map = actionDefinitionToVariantMap( action );
    QString errorMessage;
    const auto roundTripped = actionDefinitionFromVariantMap( map, &errorMessage );

    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( roundTripped.expression == action.expression );
    REQUIRE( roundTripped.parameters.fields.size() == 1 );
    const auto& restored = roundTripped.parameters.fields.front();
    REQUIRE( restored.name == field.name );
    REQUIRE( restored.type == ActionParameterType::HexBytes );
    REQUIRE( restored.presentation == ActionParameterPresentation::TextBox );
    REQUIRE( restored.required );
    REQUIRE( restored.sensitive );
    REQUIRE_FALSE( restored.remember );
    REQUIRE( restored.defaultValue == field.defaultValue );
    REQUIRE( restored.validationPattern == field.validationPattern );
    REQUIRE( restored.expression == field.expression );
}

TEST_CASE( "Action expression supports deterministic protocol transforms",
           "[actionsconfig][expression]" )
{
    const auto arithmetic = evaluateActionExpression(
        QStringLiteral( "hex(((a | b) << 1) + 1, 4)" ),
        { { QStringLiteral( "a" ), 1 }, { QStringLiteral( "b" ), 4 } } );
    REQUIRE( arithmetic.ok );
    REQUIRE( arithmetic.value.toString() == QStringLiteral( "000B" ) );

    const auto packed = evaluateActionExpression(
        QStringLiteral( "bytes(u16be(0x1234), u16le(0x5678), bcd(\"123\"))" ), {} );
    REQUIRE( packed.ok );
    REQUIRE( packed.value.toByteArray() == QByteArray::fromHex( "123478560123" ) );

    const auto checksum = evaluateActionExpression(
        QStringLiteral( "crc16_modbus(hex_bytes(\"010300000001\"))" ), {} );
    REQUIRE( checksum.ok );
    REQUIRE( checksum.value.toLongLong() == 0x0A84 );
}

TEST_CASE( "Action expression supports numeric list and network helpers",
           "[actionsconfig][expression]" )
{
    const auto expression = evaluateActionExpression(
        QStringLiteral(
            R"(bytes(u8(clamp(-3, 0, 10)), ipv4_bytes("192.168.1.7"), mac_bytes("B0:01:02:03:04:05"), utf8(join(unique(["b", "a", "b"]), ","))))" ),
        {} );

    REQUIRE( expression.ok );
    REQUIRE( expression.value.toByteArray()
             == QByteArray::fromHex( "00c0a80107b00102030405" ) + QByteArray( "b,a" ) );

    const auto sliced = evaluateActionExpression(
        QStringLiteral(
            R"(concat(str(abs(-4)), ":", str(round(2.6)), ":", slice("abcdef", 2, 3), ":", str(contains([1,2,3], 2))))" ),
        {} );
    REQUIRE( sliced.ok );
    REQUIRE( sliced.value.toString() == QStringLiteral( "4:3:cde:true" ) );
}

TEST_CASE( "Action expression limits and frozen registry reject unsafe expansion",
           "[actionsconfig][expression]" )
{
    ActionExpressionLimits limits;
    limits.maximumExpressionLength = 8;
    const auto tooLong
        = evaluateActionExpression( QStringLiteral( "concat(\"too long\")" ), {}, limits );
    REQUIRE_FALSE( tooLong.ok );
    REQUIRE( tooLong.error.contains( QStringLiteral( "length" ) ) );

    ActionExpressionLimits nestingLimits;
    nestingLimits.maximumNestingDepth = 2;
    const auto tooDeep = evaluateActionExpression( QStringLiteral( "(((1)))" ), {}, nestingLimits );
    REQUIRE_FALSE( tooDeep.ok );
    REQUIRE( tooDeep.error.contains( QStringLiteral( "nesting" ) ) );

    REQUIRE( ActionExpressionRegistry::instance().isFrozen() );
    QString registrationError;
    const auto registered = ActionExpressionRegistry::instance().registerFunction(
        QStringLiteral( "test.late" ),
        []( const QVector<QVariant>& ) { return ActionExpressionResult{ true, 1, {} }; },
        &registrationError );
    REQUIRE_FALSE( registered );
    REQUIRE( registrationError.contains( QStringLiteral( "frozen" ) ) );
}

TEST_CASE( "Actions parser accepts versions 1 3 4 and 5 and rejects unknown versions",
           "[actionsconfig]" )
{
    const auto jsonForVersion = []( int version ) {
        return QStringLiteral(
                   R"JSON({"version":%1,"actions":[{"id":1,"name":"typed","sequence":{"type":"string","value":"X"},"expression":"concat(\"X\", value)","parameters":{"fields":[{"name":"value","type":"choice","presentation":"radio","choices":[{"label":"One","value":1}]}]}}],"responses":[]})JSON" )
            .arg( version )
            .toUtf8();
    };

    ActionsConfigParser parser;
    for ( const auto version : { 1, 3, 4, 5 } ) {
        const auto parsed = parser.parseJson( jsonForVersion( version ) );
        INFO( "version=" << version << " errors=" << parsed.errors.join( "; " ).toStdString() );
        REQUIRE( parsed.errors.isEmpty() );
        REQUIRE( parsed.actions.size() == 1 );
        REQUIRE( parsed.actions.front().parameters.fields.size() == 1 );
        REQUIRE( parsed.actions.front().parameters.fields.front().presentation
                 == ActionParameterPresentation::RadioButtons );
    }

    for ( const auto version : { 2, 6 } ) {
        const auto unsupported = parser.parseJson( jsonForVersion( version ) );
        INFO( "version=" << version );
        REQUIRE_FALSE( unsupported.errors.isEmpty() );
        REQUIRE( unsupported.errors.front().contains( QStringLiteral( "Unsupported" ) ) );
    }
}

TEST_CASE( "Actions parser accepts expression-only actions", "[actionsconfig]" )
{
    const QByteArray payload
        = R"JSON({"version":4,"actions":[{"id":1,"name":"raw","expression":"bytes(u8(value))","parameters":{"fields":[{"name":"value","type":"integer","required":true}]}}],"responses":[]})JSON";

    ActionsConfigParser parser;
    const auto parsed = parser.parseJson( payload );

    REQUIRE( parsed.errors.isEmpty() );
    REQUIRE( parsed.actions.size() == 1 );
    REQUIRE( parsed.actions.front().sequence.value.isEmpty() );
    REQUIRE( parsed.actions.front().expression == QStringLiteral( "bytes(u8(value))" ) );
}

TEST_CASE( "Response parameter bindings roundtrip explicit and legacy forms", "[actionsconfig]" )
{
    const ResponseParameterBinding capture{ ResponseParameterBindingSource::Capture,
                                            QStringLiteral( "status" ) };
    const auto encoded = responseParameterBindingToVariant( capture );
    QString errorMessage;
    const auto decoded = responseParameterBindingFromVariant( encoded, &errorMessage );
    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( decoded.source == ResponseParameterBindingSource::Capture );
    REQUIRE( decoded.value.toString() == QStringLiteral( "status" ) );

    const auto legacy = responseParameterBindingFromVariant( QStringLiteral( "${status}" ),
                                                              &errorMessage );
    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( legacy.source == ResponseParameterBindingSource::Legacy );
    REQUIRE( legacy.value.toString() == QStringLiteral( "${status}" ) );
}

TEST_CASE( "Response parameter bindings reject unknown explicit sources", "[actionsconfig]" )
{
    QString errorMessage;
    const auto binding = responseParameterBindingFromVariant(
        QVariantMap{ { QStringLiteral( "source" ), QStringLiteral( "unknown" ) },
                     { QStringLiteral( "value" ), QStringLiteral( "x" ) } },
        &errorMessage );
    REQUIRE( binding.source == ResponseParameterBindingSource::Legacy );
    REQUIRE_FALSE( errorMessage.isEmpty() );
}

TEST_CASE( "Inline response serialization matches the public schema", "[actionsconfig]" )
{
    ResponseDefinition response;
    response.id = 17;
    response.name = QStringLiteral( "inline" );
    response.match.value = QStringLiteral( "READY" );
    response.response.hasInlineAction = true;
    response.response.inlineAction.type = ActionSequenceType::String;
    response.response.inlineAction.value = QStringLiteral( "PING;\r\n" );

    const auto map = responseDefinitionToVariantMap( response );
    const auto responseMap = map.value( QStringLiteral( "response" ) ).toMap();
    REQUIRE_FALSE( responseMap.contains( QStringLiteral( "action_id" ) ) );
    REQUIRE_FALSE( responseMap.contains( QStringLiteral( "has_action_id" ) ) );
    REQUIRE_FALSE( responseMap.contains( QStringLiteral( "has_inline_action" ) ) );
    REQUIRE( responseMap.contains( QStringLiteral( "action" ) ) );
}

TEST_CASE( "Expression-only actions roundtrip without an empty sequence", "[actionsconfig]" )
{
    ActionDefinition action;
    action.id = 9;
    action.name = QStringLiteral( "expression-only" );
    action.expression = QStringLiteral( "utf8(value)" );

    const auto map = actionDefinitionToVariantMap( action );
    REQUIRE_FALSE( map.contains( QStringLiteral( "sequence" ) ) );

    QString errorMessage;
    const auto restored = actionDefinitionFromVariantMap( map, &errorMessage );
    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( restored.sequence.value.isEmpty() );
    REQUIRE( restored.expression == action.expression );
}

TEST_CASE( "Mixed saved-action and inline response steps roundtrip through variant maps (#259)",
           "[actionsconfig][actions]" )
{
    const auto response = mixedStepsResponse();
    CHECK( responseNeedsStepKinds( response ) );
    const auto map = responseDefinitionToVariantMap( response );
    const auto responseMap = map.value( QStringLiteral( "response" ) ).toMap();
    // Written with step kinds: no legacy inline action or action id.
    CHECK_FALSE( responseMap.contains( QStringLiteral( "action" ) ) );
    CHECK_FALSE( responseMap.contains( QStringLiteral( "action_id" ) ) );
    const auto steps = responseMap.value( QStringLiteral( "steps" ) ).toList();
    REQUIRE( steps.size() == 4 );
    CHECK( steps.at( 0 ).toMap().value( "kind" ) == QStringLiteral( "action" ) );
    CHECK( steps.at( 1 ).toMap().value( "kind" ) == QStringLiteral( "inline" ) );
    CHECK_FALSE( steps.at( 1 ).toMap().contains( QStringLiteral( "action_id" ) ) );
    CHECK( steps.at( 1 ).toMap().value( "action" ).toMap().value( "type" )
           == QStringLiteral( "hexString" ) );

    QString errorMessage;
    const auto restored = responseDefinitionFromVariantMap( map, &errorMessage );
    INFO( errorMessage.toStdString() );
    REQUIRE( errorMessage.isEmpty() );
    checkMixedSteps( restored.response );
}

TEST_CASE( "Actions files are version 5 only when a response needs step kinds (#259)",
           "[actionsconfig][actions]" )
{
    ActionsConfigParser parser;
    const auto actions = twoActions();

    // Mixed steps: version 5, and the parser reads every step back in order.
    const auto mixed = ActionsRepository::serialize( actions, { mixedStepsResponse() } );
    CHECK( QJsonDocument::fromJson( mixed ).object().value( "version" ).toInt() == 5 );
    const auto parsedMixed = parser.parseJson( mixed );
    INFO( "errors=" << parsedMixed.errors.join( "; " ).toStdString()
                    << " warnings=" << parsedMixed.warnings.join( "; " ).toStdString() );
    REQUIRE( parsedMixed.errors.isEmpty() );
    REQUIRE( parsedMixed.warnings.isEmpty() );
    REQUIRE( parsedMixed.responses.size() == 1 );
    checkMixedSteps( parsedMixed.responses.front().response );

    // One inline step, first and without a delay: the legacy form older CILogg reads, version 4.
    ResponseDefinition legacy;
    legacy.id = 22;
    legacy.name = QStringLiteral( "legacy" );
    legacy.match.value = QStringLiteral( "READY" );
    legacy.response.steps = { inlineStep( QStringLiteral( "PING" ), 0 ), { 2, 40 } };
    CHECK_FALSE( responseNeedsStepKinds( legacy ) );
    const auto legacyBytes = ActionsRepository::serialize( actions, { legacy } );
    const auto legacyRoot = QJsonDocument::fromJson( legacyBytes ).object();
    CHECK( legacyRoot.value( "version" ).toInt() == 4 );
    const auto legacyRun
        = legacyRoot.value( "responses" ).toArray().at( 0 ).toObject().value( "response" ).toObject();
    CHECK( legacyRun.value( "action" ).toObject().value( "value" ).toString()
           == QStringLiteral( "PING" ) );
    const auto legacySteps = legacyRun.value( "steps" ).toArray();
    REQUIRE( legacySteps.size() == 1 );
    CHECK_FALSE( legacySteps.at( 0 ).toObject().contains( "kind" ) );
    CHECK( legacySteps.at( 0 ).toObject().value( "action_id" ).toInt() == 2 );
    const auto parsedLegacy = parser.parseJson( legacyBytes );
    REQUIRE( parsedLegacy.errors.isEmpty() );
    REQUIRE( parsedLegacy.warnings.isEmpty() );
    REQUIRE( parsedLegacy.responses.size() == 1 );
    const auto& legacyBack = parsedLegacy.responses.front().response;
    REQUIRE( legacyBack.steps.size() == 2 );
    CHECK( legacyBack.steps.at( 0 ).isInline() );
    CHECK( legacyBack.steps.at( 0 ).inlineAction.value == QStringLiteral( "PING" ) );
    CHECK( legacyBack.steps.at( 1 ).actionId == 2 );
    CHECK( legacyBack.steps.at( 1 ).delayMs == 40 );

    // A first inline step with a delay, or a second one, needs step kinds.
    auto delayed = legacy;
    delayed.response.steps.front().delayMs = 10;
    CHECK( responseNeedsStepKinds( delayed ) );
    auto twoInline = legacy;
    twoInline.response.steps.push_back( inlineStep( QStringLiteral( "PONG" ), 0 ) );
    CHECK( responseNeedsStepKinds( twoInline ) );
    CHECK( actionsFileVersionFor( { legacy } ) == 4 );
    CHECK( actionsFileVersionFor( { legacy, delayed } ) == 5 );
}

TEST_CASE( "A legacy response inline action loads as the first inline step (#259)",
           "[actionsconfig][actions]" )
{
    const QByteArray payload = R"JSON({"version":4,
        "actions":[{"id":2,"enabled":true,"hidden":false,"name":"second","sequence":{"type":"string","value":"TWO"}}],
        "responses":[{"id":5,"enabled":true,"hidden":false,"name":"legacy",
                      "match":{"type":"string","value":"READY"},
                      "response":{"action":{"type":"string","value":"FIRST"},
                                  "steps":[{"action_id":2,"delay_ms":30}]}}]})JSON";

    ActionsConfigParser parser;
    const auto parsed = parser.parseJson( payload );
    REQUIRE( parsed.errors.isEmpty() );
    REQUIRE( parsed.warnings.isEmpty() );
    REQUIRE( parsed.responses.size() == 1 );
    const auto& run = parsed.responses.front().response;
    CHECK_FALSE( run.hasInlineAction );
    CHECK( run.inlineAction.value.isEmpty() );
    REQUIRE( run.steps.size() == 2 );
    CHECK( run.steps.at( 0 ).isInline() );
    CHECK( run.steps.at( 0 ).delayMs == 0 );
    CHECK( run.steps.at( 0 ).inlineAction.value == QStringLiteral( "FIRST" ) );
    CHECK_FALSE( run.steps.at( 1 ).isInline() );
    CHECK( run.steps.at( 1 ).actionId == 2 );
    CHECK( run.steps.at( 1 ).delayMs == 30 );
    // The action id mirrors the first saved-action step.
    CHECK( run.hasActionId );
    CHECK( run.actionId == 2 );

    // The Commander path reads the same legacy form.
    const QVariantMap legacyRun{
        { "action", QVariantMap{ { "type", "string" }, { "value", "FIRST" } } },
        { "steps", QVariantList{ QVariantMap{ { "action_id", 2 }, { "delay_ms", 30 } } } } };
    const QVariantMap map{ { "id", 5 },
                           { "name", "legacy" },
                           { "match", QVariantMap{ { "type", "string" }, { "value", "READY" } } },
                           { "response", legacyRun } };
    QString errorMessage;
    const auto fromMap = responseDefinitionFromVariantMap( map, &errorMessage );
    REQUIRE( errorMessage.isEmpty() );
    REQUIRE( fromMap.response.steps.size() == 2 );
    CHECK( fromMap.response.steps.at( 0 ).isInline() );
    CHECK( fromMap.response.steps.at( 1 ).actionId == 2 );
}

TEST_CASE( "Inline response steps are validated like the inline action (#259)",
           "[actionsconfig][actions]" )
{
    ResponseDefinition response;
    response.name = QStringLiteral( "inline only" );
    response.match.value = QStringLiteral( "READY" );
    response.response.steps = { inlineStep( QStringLiteral( "OK" ), 0 ) };
    QString errorMessage;
    CHECK( validateResponseDefinition( response, &errorMessage ) );

    response.response.steps = { inlineStep( QStringLiteral( "  " ), 0 ) };
    CHECK_FALSE( validateResponseDefinition( response, &errorMessage ) );
    CHECK( errorMessage.contains( "sequence" ) );

    response.response.steps = { inlineStep( QStringLiteral( "OK" ), -5 ) };
    CHECK_FALSE( validateResponseDefinition( response, &errorMessage ) );
    CHECK( errorMessage.contains( "delay" ) );

    // A step kind the Commander path does not know is refused.
    const QVariantMap badStep{ { "kind", "script" }, { "action_id", 1 } };
    const QVariantMap map{ { "id", 5 },
                           { "name", "bad kind" },
                           { "match", QVariantMap{ { "type", "string" }, { "value", "READY" } } },
                           { "response", QVariantMap{ { "steps", QVariantList{ badStep } } } } };
    errorMessage.clear();
    responseDefinitionFromVariantMap( map, &errorMessage );
    CHECK_FALSE( errorMessage.isEmpty() );
}

TEST_CASE( "A hex inline step may hold capture placeholders", "[actionsconfig][responses]" )
{
    // Codex review of #277: the captures are substituted when it is sent, so validation does not
    // take ${1}, ${name} or {name} for bad hex; real bad hex is still refused.
    ResponseDefinition response;
    response.id = 1;
    response.name = QStringLiteral( "Hex with captures" );
    response.match.value = QStringLiteral( "boot" );
    ResponseActionStep step;
    step.kind = ResponseStepKind::Inline;
    step.inlineAction.type = ActionSequenceType::HexString;
    step.inlineAction.value = QStringLiteral( "AA ${1} {name} ${len} BB" );
    response.response.steps = { step };
    QString error;
    CHECK( validateResponseDefinition( response, &error ) );
    CHECK( error.isEmpty() );
    response.response.steps[ 0 ].inlineAction.value = QStringLiteral( "AA ZZ ${1}" );
    CHECK_FALSE( validateResponseDefinition( response, &error ) );
    // The step editor checks a step the same way.
    ActionSequence sequence;
    sequence.type = ActionSequenceType::HexString;
    sequence.value = QStringLiteral( "01 ${1} {len}" );
    CHECK( validateResponseInlineStep( QStringLiteral( "Step" ), sequence, &error ) );
    sequence.value = QStringLiteral( "0G" );
    CHECK_FALSE( validateResponseInlineStep( QStringLiteral( "Step" ), sequence, &error ) );
}

TEST_CASE( "The public schema accepts capture placeholders in a response's hex payload",
           "[actionsconfig][responses]" )
{
    // Local Codex review of #277: an inline step's hex may hold ${1}, ${name} or {name}, which
    // CILogg accepts, so the schema accepts them too (only for responses: a saved action's hex
    // is plain).
    QFile file( QStringLiteral( CILOGG_ACTIONS_SCHEMA_PATH ) );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    const auto defs = QJsonDocument::fromJson( file.readAll() ).object().value( "$defs" ).toObject();
    const QRegularExpression responseHex(
        defs.value( "responseHexString" ).toObject().value( "pattern" ).toString() );
    REQUIRE( responseHex.isValid() );
    CHECK( responseHex.match( "AA ${1} {name} BB" ).hasMatch() );
    CHECK( responseHex.match( "AA BB" ).hasMatch() );
    CHECK_FALSE( responseHex.match( "AA ZZ" ).hasMatch() );
    // Every form the decoder reads (Codex review of #277): an odd digit count, 0x, _ between
    // bytes; nothing but 0x, or no digit at all, is not hex.
    for ( const auto* accepted : { "ABC", "0x0102", "01_02", "A${1}", "  01 02  " } ) {
        INFO( accepted );
        CHECK( responseHex.match( QString::fromLatin1( accepted ) ).hasMatch() );
    }
    for ( const auto* refused : { "0x", "", "  ", "__", "0xZZ" } ) {
        INFO( refused );
        CHECK_FALSE( responseHex.match( QString::fromLatin1( refused ) ).hasMatch() );
    }
    const QRegularExpression plainHex(
        defs.value( "hexString" ).toObject().value( "pattern" ).toString() );
    CHECK_FALSE( plainHex.match( "AA ${1}" ).hasMatch() );
    // Both a step's inline payload and the legacy inline action use the response form.
    CHECK( defs.value( "responseStep" ).toObject().value( "properties" ).toObject().value( "action" )
               .toObject().value( "$ref" ).toString()
           == "#/$defs/responseSequence" );
    CHECK( defs.value( "responseInstruction" ).toObject().value( "properties" ).toObject()
               .value( "action" ).toObject().value( "$ref" ).toString()
           == "#/$defs/responseSequence" );
}

TEST_CASE( "An actions file that says it is older than version 5 may not hold inline steps",
           "[actionsconfig][responses]" )
{
    // Codex review of #277: version 5 is what keeps an older CILogg from reading an inline step
    // as nothing, so a file declaring 1, 3 or 4 with one is refused; without a version it is read
    // as current.
    const auto file = []( const QString& version ) {
        return QStringLiteral( R"({ %1 "actions": [],
            "responses": [ { "id": 1, "name": "r", "match": { "type": "string", "value": "boot" },
                             "response": { "steps": [ { "kind": "inline", "delay_ms": 0,
                                 "action": { "type": "string", "value": "ping" } } ] } } ] })" )
            .arg( version )
            .toUtf8();
    };
    for ( const auto* older : { "\"version\": 1,", "\"version\": 3,", "\"version\": 4," } ) {
        INFO( older );
        const auto parsed = ActionsConfigParser().parseJson( file( QString::fromLatin1( older ) ) );
        REQUIRE( !parsed.errors.isEmpty() );
        CHECK( parsed.errors.first().contains( "version 5" ) );
    }
    CHECK( ActionsConfigParser().parseJson( file( "\"version\": 5," ) ).errors.isEmpty() );
    CHECK( ActionsConfigParser().parseJson( file( QString() ) ).errors.isEmpty() );
}

namespace {
ResponseActionStep processStep( const QString& program, const QStringList& arguments )
{
    ResponseActionStep step;
    step.kind = ResponseStepKind::Process;
    step.process.program = program;
    step.process.arguments = arguments;
    return step;
}

ResponseDefinition processResponse()
{
    ResponseDefinition response;
    response.id = 31;
    response.name = QStringLiteral( "runs" );
    response.match.value = QStringLiteral( "READY" );
    auto step = processStep( QStringLiteral( "tool.exe" ),
                             { QStringLiteral( "${port}" ), QStringLiteral( "two words" ) } );
    step.delayMs = 20;
    step.process.workingDirectory = QStringLiteral( "C:/work" );
    step.process.wait = false;
    step.process.timeoutMs = 1500;
    step.process.capture = true;
    step.process.captureStderr = true;
    step.process.filter.pattern = QStringLiteral( "^OK (\\d+)" );
    step.process.filter.invert = false;
    step.process.filter.caseInsensitive = true;
    step.process.filter.group = QStringLiteral( "1" );
    step.process.stopOnFailure = true;
    response.response.steps = { inlineStep( QStringLiteral( "PING" ), 0 ), step };
    response.response.skipIfRunning = true;
    return response;
}

void checkProcessResponse( const ResponseDefinition& response )
{
    CHECK( response.response.skipIfRunning );
    REQUIRE( response.response.steps.size() == 2 );
    CHECK( response.response.steps.at( 0 ).isInline() );
    const auto& step = response.response.steps.at( 1 );
    REQUIRE( step.isProcess() );
    CHECK_FALSE( step.runsAction() );
    CHECK( step.actionId == -1 );
    CHECK( step.delayMs == 20 );
    CHECK( step.process.program == QStringLiteral( "tool.exe" ) );
    CHECK( step.process.arguments
           == QStringList{ QStringLiteral( "${port}" ), QStringLiteral( "two words" ) } );
    CHECK( step.process.workingDirectory == QStringLiteral( "C:/work" ) );
    CHECK_FALSE( step.process.wait );
    CHECK( step.process.timeoutMs == 1500 );
    CHECK( step.process.capture );
    CHECK( step.process.captureStderr );
    CHECK( step.process.filter.pattern == QStringLiteral( "^OK (\\d+)" ) );
    CHECK_FALSE( step.process.filter.invert );
    CHECK( step.process.filter.caseInsensitive );
    CHECK( step.process.filter.group == QStringLiteral( "1" ) );
    CHECK( step.process.stopOnFailure );
}
} // namespace

TEST_CASE( "Process response steps roundtrip through variant maps and actions files (#259b)",
           "[actionsconfig][actions][responses]" )
{
    const auto response = processResponse();
    CHECK( responseNeedsStepKinds( response ) );
    QString errorMessage;
    CHECK( validateResponseDefinition( response, &errorMessage ) );

    const auto map = responseDefinitionToVariantMap( response );
    const auto run = map.value( QStringLiteral( "response" ) ).toMap();
    CHECK( run.value( QStringLiteral( "skip_if_running" ) ).toBool() );
    const auto steps = run.value( QStringLiteral( "steps" ) ).toList();
    REQUIRE( steps.size() == 2 );
    const auto stepMap = steps.at( 1 ).toMap();
    CHECK( stepMap.value( "kind" ) == QStringLiteral( "process" ) );
    CHECK_FALSE( stepMap.contains( QStringLiteral( "action_id" ) ) );
    CHECK_FALSE( stepMap.contains( QStringLiteral( "action" ) ) );
    CHECK( stepMap.value( "program" ) == QStringLiteral( "tool.exe" ) );
    const auto restored = responseDefinitionFromVariantMap( map, &errorMessage );
    INFO( errorMessage.toStdString() );
    REQUIRE( errorMessage.isEmpty() );
    checkProcessResponse( restored );

    // An actions file with one is version 5, and the parser reads it back without a warning.
    const auto bytes = ActionsRepository::serialize( {}, { response } );
    CHECK( QJsonDocument::fromJson( bytes ).object().value( "version" ).toInt() == 5 );
    CHECK( actionsFileVersionFor( { response } ) == 5 );
    const auto parsed = ActionsConfigParser().parseJson( bytes );
    INFO( "errors=" << parsed.errors.join( "; " ).toStdString()
                    << " warnings=" << parsed.warnings.join( "; " ).toStdString() );
    REQUIRE( parsed.errors.isEmpty() );
    REQUIRE( parsed.warnings.isEmpty() );
    REQUIRE( parsed.responses.size() == 1 );
    checkProcessResponse( parsed.responses.front() );

    // skip_if_running alone needs version 5 too; without it and process steps a response is 4.
    auto plain = response;
    plain.response.steps = { inlineStep( QStringLiteral( "PING" ), 0 ) };
    CHECK( responseNeedsStepKinds( plain ) );
    plain.response.skipIfRunning = false;
    CHECK_FALSE( responseNeedsStepKinds( plain ) );
    CHECK_FALSE( responseDefinitionToVariantMap( plain )
                     .value( "response" )
                     .toMap()
                     .contains( QStringLiteral( "skip_if_running" ) ) );
}

TEST_CASE( "A process step's fields default as documented (#259b)", "[actionsconfig][responses]" )
{
    const QByteArray payload = R"JSON({"version":5,"actions":[],
        "responses":[{"id":5,"enabled":true,"hidden":false,"name":"minimal",
                      "match":{"type":"string","value":"READY"},
                      "response":{"steps":[{"kind":"process","program":"tool"}]}}]})JSON";
    const auto parsed = ActionsConfigParser().parseJson( payload );
    REQUIRE( parsed.errors.isEmpty() );
    REQUIRE( parsed.warnings.isEmpty() );
    REQUIRE( parsed.responses.size() == 1 );
    const auto& response = parsed.responses.front();
    CHECK_FALSE( response.response.skipIfRunning );
    REQUIRE( response.response.steps.size() == 1 );
    const auto& process = response.response.steps.front().process;
    CHECK( process.program == QStringLiteral( "tool" ) );
    CHECK( process.arguments.isEmpty() );
    CHECK( process.workingDirectory.isEmpty() );
    CHECK( process.wait );
    CHECK( process.timeoutMs == 30000 );
    CHECK_FALSE( process.capture );
    CHECK_FALSE( process.captureStderr );
    CHECK( process.filter.pattern.isEmpty() );
    CHECK_FALSE( process.filter.invert );
    CHECK_FALSE( process.filter.caseInsensitive );
    CHECK( process.filter.group.isEmpty() );
    CHECK_FALSE( process.stopOnFailure );
    // #259c: no output tab, no marker.
    CHECK( process.outputTab.isEmpty() );
    CHECK_FALSE( process.outputMarker );
    QString error;
    CHECK( validateResponseDefinition( response, &error ) );
    // A numeric group is read as its number.
    const auto numbered = ActionsConfigParser().parseJson( QByteArray( payload ).replace(
        R"("program":"tool")", R"x("program":"tool","filter":{"pattern":"(a)","group":1})x" ) );
    REQUIRE( numbered.warnings.isEmpty() );
    REQUIRE( numbered.responses.size() == 1 );
    CHECK( numbered.responses.front().response.steps.front().process.filter.group
           == QStringLiteral( "1" ) );
}

TEST_CASE( "Process steps are validated and the parser warns about bad fields (#259b)",
           "[actionsconfig][responses]" )
{
    auto response = processResponse();
    QString error;
    REQUIRE( validateResponseDefinition( response, &error ) );
    auto& process = response.response.steps[ 1 ].process;
    process.program = QStringLiteral( "  " );
    CHECK_FALSE( validateResponseDefinition( response, &error ) );
    CHECK( error.contains( "program" ) );
    process.program = QStringLiteral( "tool" );
    process.timeoutMs = -1;
    CHECK_FALSE( validateResponseDefinition( response, &error ) );
    CHECK( error.contains( "timeout" ) );
    process.timeoutMs = 0;
    process.filter.pattern = QStringLiteral( "(unclosed" );
    CHECK_FALSE( validateResponseDefinition( response, &error ) );
    CHECK( error.contains( "filter" ) );
    CHECK_FALSE( validateResponseProcessStep( process, &error ) );

    // The parser: a step without a program is kept as it was read, with a warning, and its
    // response refuses to run (review round 6); a field of the wrong type or an unknown one is a
    // warning (a pack takes it as an error).
    const auto parse = []( const char* step ) {
        return ActionsConfigParser().parseJson(
            QByteArray( R"({"version":5,"actions":[],"responses":[{"id":1,"name":"r",)"
                        R"("match":{"type":"string","value":"X"},"response":{"steps":[)" )
            + step + "]}}]}" );
    };
    const auto noProgram = parse( R"({"kind":"process","arguments":["a"]})" );
    CHECK_FALSE( noProgram.warnings.isEmpty() );
    REQUIRE( noProgram.responses.size() == 1 );
    REQUIRE( noProgram.responses.front().response.steps.size() == 1 );
    CHECK( noProgram.responses.front().response.steps.front().process.program.isEmpty() );
    CHECK( noProgram.responses.front().response.steps.front().process.source.value( "arguments" )
           == QVariantList{ QStringLiteral( "a" ) } );
    CHECK( responseProcessRefusal( noProgram.responses.front() ).contains( "needs a program" ) );
    CHECK_FALSE( parse( R"({"kind":"process","program":"t","arguments":"a b"})" ).warnings.isEmpty() );
    CHECK_FALSE( parse( R"({"kind":"process","program":"t","timeout_ms":-5})" ).warnings.isEmpty() );
    CHECK_FALSE( parse( R"({"kind":"process","program":"t","wait":"yes"})" ).warnings.isEmpty() );
    CHECK_FALSE( parse( R"({"kind":"process","program":"t","shell":true})" ).warnings.isEmpty() );
    CHECK_FALSE(
        parse( R"({"kind":"process","program":"t","filter":{"regex":"x"}})" ).warnings.isEmpty() );
    CHECK( parse( R"({"kind":"process","program":"t","arguments":["a b","c"]})" ).warnings.isEmpty() );
}

TEST_CASE( "A process step's program and working directory take no placeholder, nor a batch "
           "file's arguments (#259b review)",
           "[actionsconfig][responses][process]" )
{
    // Independent review of #259b: the approval covers the step as written, so the log may not
    // choose the program or its folder; a batch file runs through cmd.exe, which QProcess does
    // not quote for, so its arguments may not come from the log either.
    auto response = processResponse();
    QString error;
    REQUIRE( validateResponseDefinition( response, &error ) );
    auto& process = response.response.steps[ 1 ].process;
    const auto original = process;

    process.program = QStringLiteral( "${1}" );
    CHECK_FALSE( validateResponseDefinition( response, &error ) );
    CHECK( error.contains( "program" ) );
    CHECK_FALSE( validateResponseProcessStep( process, &error ) );
    process.program = QStringLiteral( "C:/tools/${name}.exe" );
    CHECK_FALSE( validateResponseProcessStep( process, &error ) );

    process = original;
    process.workingDirectory = QStringLiteral( "C:/logs/${port}" );
    CHECK_FALSE( validateResponseProcessStep( process, &error ) );
    CHECK( error.contains( "working directory" ) );

    // A command interpreter (a batch file in any case, with spaces around it, or cmd.exe itself,
    // review round 2) with a placeholder argument. (Trailing dots are refused by the shape rule
    // now, review round 5: see Shapes below.)
    for ( const auto* interpreter : processstepcases::Interpreters ) {
        CAPTURE( interpreter );
        process = original;
        process.program = QString::fromLatin1( interpreter );
        process.arguments = { QStringLiteral( "/c" ), QStringLiteral( "got ${line}" ) };
        CHECK_FALSE( validateResponseProcessStep( process, &error ) );
        CHECK( error.contains( "batch file" ) );
        CHECK( error.contains( "cmd.exe" ) );
        CHECK( responseProcessProgramParsesOwnArguments( process.program ) );
        // Without a placeholder it is allowed (cmd.exe with fixed arguments included).
        process.arguments = { QStringLiteral( "--fixed" ), QStringLiteral( "two words" ) };
        CHECK( validateResponseProcessStep( process, &error ) );
    }
    // Not an interpreter: placeholders stay allowed in its arguments (python.exe ${line}).
    for ( const auto* other : processstepcases::Plain ) {
        CAPTURE( other );
        process = original;
        process.program = QString::fromLatin1( other );
        process.arguments = { QStringLiteral( "${line}" ) };
        CHECK_FALSE( responseProcessProgramParsesOwnArguments( process.program ) );
        CHECK( validateResponseProcessStep( process, &error ) );
    }
    // A quoted program is refused whatever its arguments, with a message that says what to do.
    for ( const auto* quoted : processstepcases::Quoted ) {
        CAPTURE( quoted );
        process = original;
        process.program = QString::fromLatin1( quoted );
        process.arguments = { QStringLiteral( "--fixed" ) };
        CHECK_FALSE( validateResponseProcessStep( process, &error ) );
        CHECK( error.contains( "remove the quotes" ) );
    }
    // Review round 3: a colon other than the drive's names an NTFS stream ("notes.txt:run.bat"
    // runs the batch stream, not notes.txt): refused whatever its arguments, with a clear message.
    for ( const auto* stream : processstepcases::Streams ) {
        CAPTURE( stream );
        process = original;
        process.program = QString::fromLatin1( stream );
        process.arguments = { QStringLiteral( "--fixed" ) };
        CHECK_FALSE( validateResponseProcessStep( process, &error ) );
        CHECK( error.contains( "colon only after its drive letter" ) );
        CHECK_FALSE( responseProcessStepRefusal( process ).isEmpty() );
    }
    // Review round 5: a program whose shape Windows rewrites (a trailing "\.", a "..", an empty
    // or dotted component) could run another file than the one checked ("run.bat\." runs
    // run.bat, its text's file name is empty): refused whatever its arguments, with or without a
    // placeholder among them, with a message of its own.
    for ( const auto* shape : processstepcases::Shapes ) {
        CAPTURE( shape );
        for ( const auto& argument : { QStringLiteral( "--fixed" ), QStringLiteral( "${line}" ) } ) {
            process = original;
            process.program = QString::fromLatin1( shape );
            process.arguments = { argument };
            CHECK_FALSE( validateResponseProcessStep( process, &error ) );
            CHECK( error.contains( "must be a plain path" ) );
            CHECK( cilogg::plugins::processstep::refusal( process.program, {}, process.arguments )
                   == cilogg::plugins::processstep::Refusal::ProgramShape );
        }
    }
    // Review round 4: a control or format character, or whitespace other than a plain space, in
    // the program or the working directory (Windows ends the program at a tab: run.bat<TAB>x runs
    // run.bat), refused whatever the arguments; a NUL (which ends the command line) too.
    auto controlCharacters = QStringList{ QStringLiteral( "run.bat" ) + QChar( 0 ) + "foo",
                                          QStringLiteral( "tool.exe" ) + QChar( 0 ) };
    for ( const auto* text : processstepcases::ControlCharacters ) {
        controlCharacters.append( QString::fromUtf16( text ) );
    }
    for ( const auto& text : controlCharacters ) {
        CAPTURE( text );
        process = original;
        process.program = text;
        process.arguments = { QStringLiteral( "--fixed" ) };
        CHECK_FALSE( validateResponseProcessStep( process, &error ) );
        CHECK( error.contains( "program may not hold a control character" ) );
        process = original;
        process.workingDirectory = QStringLiteral( "C:/work/" ) + text;
        CHECK_FALSE( validateResponseProcessStep( process, &error ) );
        CHECK( error.contains( "working directory may not hold a control character" ) );
    }
    // Plain spaces and other letters stay allowed.
    process = original;
    process.program = QStringLiteral( "C:/Program Files/Donn\u00E9es/tool.exe" );
    process.workingDirectory = QStringLiteral( "C:/my work" );
    CHECK( validateResponseProcessStep( process, &error ) );
    CHECK( responseProcessStepRefusal( original ).isEmpty() );

    // The parser keeps each such step as it was read, with a warning, as one without a program,
    // and its response refuses to run (review round 6: left out, the response's other steps would
    // run without it).
    const auto parse = []( const char* step ) {
        return ActionsConfigParser().parseJson(
            QByteArray( R"({"version":5,"actions":[],"responses":[{"id":1,"name":"r",)"
                        R"("match":{"type":"string","value":"X"},"response":{"steps":[)" )
            + step + R"(],"comment":"kept"}}]})" );
    };
    for ( const auto* refused :
          { R"({"kind":"process","program":"${1}"})",
            R"({"kind":"process","program":"t","working_directory":"${tab}"})",
            R"({"kind":"process","program":"x.CMD","arguments":["${line}"]})",
            R"({"kind":"process","program":"x.bat","arguments":["a"],"filter":"bad"})" } ) {
        CAPTURE( refused );
        const auto parsed = parse( refused );
        CHECK_FALSE( parsed.warnings.isEmpty() );
        REQUIRE( parsed.responses.size() == 1 );
        const auto& steps = parsed.responses.front().response.steps;
        const bool batchWithoutPlaceholder
            = QByteArray( refused ).contains( R"("arguments":["a"])" );
        REQUIRE( steps.size() == 1 );
        // Kept as read either way; a batch file without placeholders may run (the warning is its
        // filter's).
        CHECK_FALSE( steps.front().process.source.isEmpty() );
        CHECK( responseProcessRefusal( parsed.responses.front() ).isEmpty()
               == batchWithoutPlaceholder );
    }
    const auto plainBatch = parse( R"({"kind":"process","program":"x.bat","arguments":["a"]})" );
    CHECK( plainBatch.warnings.isEmpty() );
    REQUIRE( plainBatch.responses.size() == 1 );
    CHECK( plainBatch.responses.front().response.steps.size() == 1 );

    // Review round 2, the same table through the parser: an interpreter with a placeholder
    // argument and a quoted program are kept as read with a warning, and their response refuses
    // to run (review round 6); the others run.
    const auto parseProgram = [ &parse ]( const char* program, const QString& argument ) {
        const QJsonObject step{ { "kind", "process" },
                                { "program", QString::fromLatin1( program ) },
                                { "arguments", QJsonArray{ argument } } };
        return parse( QJsonDocument( step ).toJson( QJsonDocument::Compact ).constData() );
    };
    // The one step kept, as read, and its response refused; or kept and runnable.
    const auto refusedAndKept = []( const ActionsParseResult& parsed ) {
        return parsed.responses.size() == 1 && parsed.responses.front().response.steps.size() == 1
               && !parsed.responses.front().response.steps.front().process.source.isEmpty()
               && !responseProcessRefusal( parsed.responses.front() ).isEmpty();
    };
    const auto runnable = []( const ActionsParseResult& parsed ) {
        return parsed.responses.size() == 1 && parsed.responses.front().response.steps.size() == 1
               && parsed.responses.front().response.steps.front().process.source.isEmpty()
               && responseProcessRefusal( parsed.responses.front() ).isEmpty();
    };
    for ( const auto* interpreter : processstepcases::Interpreters ) {
        CAPTURE( interpreter );
        const auto refused = parseProgram( interpreter, QStringLiteral( "${line}" ) );
        CHECK_FALSE( refused.warnings.isEmpty() );
        CHECK( refusedAndKept( refused ) );
        const auto fixed = parseProgram( interpreter, QStringLiteral( "/c" ) );
        CHECK( fixed.warnings.isEmpty() );
        CHECK( runnable( fixed ) );
    }
    for ( const auto* other : processstepcases::Plain ) {
        CAPTURE( other );
        const auto parsed = parseProgram( other, QStringLiteral( "${line}" ) );
        CHECK( parsed.warnings.isEmpty() );
        CHECK( runnable( parsed ) );
    }
    for ( const auto* quoted : processstepcases::Quoted ) {
        CAPTURE( quoted );
        const auto parsed = parseProgram( quoted, QStringLiteral( "--fixed" ) );
        CHECK_FALSE( parsed.warnings.isEmpty() );
        CHECK( refusedAndKept( parsed ) );
    }
    for ( const auto* stream : processstepcases::Streams ) {
        CAPTURE( stream );
        const auto parsed = parseProgram( stream, QStringLiteral( "--fixed" ) );
        CHECK_FALSE( parsed.warnings.isEmpty() );
        CHECK( refusedAndKept( parsed ) );
    }
    for ( const auto* shape : processstepcases::Shapes ) {
        CAPTURE( shape );
        const auto parsed = parseProgram( shape, QStringLiteral( "--fixed" ) );
        CHECK( parsed.warnings.join( "\n" ).contains( "must be a plain path" ) );
        CHECK( refusedAndKept( parsed ) );
    }
    // Review round 4: through the parser, from the file's JSON text (a NUL as "\u0000" included),
    // as the program and as the working directory.
    const auto parseText = [ &parse ]( const QString& program, const QString& folder ) {
        const QJsonObject step{ { "kind", "process" },
                                { "program", program },
                                { "arguments", QJsonArray{ "--fixed" } },
                                { "working_directory", folder } };
        return parse( QJsonDocument( step ).toJson( QJsonDocument::Compact ).constData() );
    };
    for ( const auto& text : controlCharacters ) {
        CAPTURE( text );
        for ( const bool inFolder : { false, true } ) {
            CAPTURE( inFolder );
            const auto parsed = inFolder ? parseText( QStringLiteral( "tool.exe" ), "C:/w" + text )
                                         : parseText( text, QString{} );
            CHECK_FALSE( parsed.warnings.isEmpty() );
            CHECK( parsed.warnings.join( "\n" ).contains( "control character" ) );
            CHECK( refusedAndKept( parsed ) );
        }
    }
    const auto nul = parse( R"({"kind":"process","program":"run.bat\u0000foo"})" );
    CHECK_FALSE( nul.warnings.isEmpty() );
    CHECK( refusedAndKept( nul ) );
}

TEST_CASE( "A process step's filter group must fit an int, as the pack check takes it",
           "[actionsconfig][responses][process]" )
{
    const auto parse = []( const char* group ) {
        return ActionsConfigParser().parseJson(
            QByteArray( R"({"version":5,"actions":[],"responses":[{"id":1,"name":"r",)"
                        R"("match":{"type":"string","value":"X"},"response":{"steps":[)"
                        R"x({"kind":"process","program":"t","filter":{"pattern":"(a)","group":)x" )
            + group + "}}]}}]}" );
    };
    const auto largest = parse( "2147483647" );
    CHECK( largest.warnings.isEmpty() );
    REQUIRE( largest.responses.size() == 1 );
    CHECK( largest.responses.front().response.steps.front().process.filter.group
           == QStringLiteral( "2147483647" ) );
    // One past it is refused with a warning, not read as 0.
    for ( const auto* tooLarge : { "2147483648", "1e12" } ) {
        CAPTURE( tooLarge );
        const auto parsed = parse( tooLarge );
        CHECK_FALSE( parsed.warnings.isEmpty() );
        REQUIRE( parsed.responses.size() == 1 );
        CHECK( parsed.responses.front().response.steps.front().process.filter.group.isEmpty() );
    }
}

TEST_CASE( "The approval questions show each process step's full command (#259b review)",
           "[actionsconfig][responses][process]" )
{
    const auto commands = responseProcessCommands( processResponse() );
    REQUIRE( commands.size() == 1 );
    CHECK( commands.front().startsWith( QStringLiteral( "tool.exe" ) ) );
    CHECK( commands.front().contains( QStringLiteral( "\"${port}\" \"two words\"" ) ) );
    CHECK( commands.front().contains( QStringLiteral( "C:/work" ) ) );
}

TEST_CASE( "The approval questions show each argument escaped (#259b review round 3)",
           "[actionsconfig][responses][process]" )
{
    // A quote or a line break in an argument may not pass for the end of it, another argument or
    // another line of the question; nor may a hidden character (a right-to-left override) hide.
    auto response = processResponse();
    auto& process = response.response.steps[ 1 ].process;
    process.arguments = { QStringLiteral( "say \"hi\"\nrm -rf\tx" ), QStringLiteral( "C:\\dir\\" ),
                          QString(), QStringLiteral( "a\r\nb" ),
                          QString( QChar( 0x01 ) ) + QChar( 0x202E ) + QChar( 0x7F ) };
    process.workingDirectory = QStringLiteral( "C:\\work\nnext" );
    const auto commands = responseProcessCommands( response );
    REQUIRE( commands.size() == 1 );
    const auto& command = commands.front();
    CHECK( command
           == QStringLiteral( "tool.exe \"say \\\"hi\\\"\\nrm -rf\\tx\" \"C:\\\\dir\\\\\" \"\" "
                              "\"a\\r\\nb\" \"\\x01\\u202E\\x7F\" (in \"C:\\\\work\\nnext\")" ) );
    CHECK_FALSE( command.contains( QLatin1Char( '\n' ) ) );
    CHECK_FALSE( command.contains( QLatin1Char( '\t' ) ) );
    // A plain program and working directory are shown as written.
    CHECK( responseProcessShownPath( QStringLiteral( "C:\\Tools\\x.exe" ) )
           == QStringLiteral( "C:\\Tools\\x.exe" ) );
    CHECK( responseProcessQuotedText( QStringLiteral( "plain" ) ) == QStringLiteral( "\"plain\"" ) );

    // Review round 5: by code point, so a format character outside the BMP (a tag character,
    // U+E0041, a surrogate pair) is spelled out too, as \U000E0041; a letter outside the BMP is
    // shown as it is, and a lone surrogate is spelled out.
    const auto tag = QStringLiteral( "run" ) + QString::fromUcs4( U"\U000E0041", 1 )
                     + QStringLiteral( ".exe" );
    CHECK( responseProcessQuotedText( tag ) == QStringLiteral( "\"run\\U000E0041.exe\"" ) );
    CHECK( responseProcessShownPath( tag ) == QStringLiteral( "\"run\\U000E0041.exe\"" ) );
    const auto musical = QString::fromUcs4( U"a\U0001D173b", 3 ); // U+1D173, Cf
    CHECK( responseProcessQuotedText( musical ) == QStringLiteral( "\"a\\U0001D173b\"" ) );
    const auto letter = QString::fromUcs4( U"x\U0001D400y", 3 ); // a mathematical bold A, Lu
    CHECK( responseProcessShownPath( letter ) == letter );
    CHECK( responseProcessQuotedText( letter ) == QStringLiteral( "\"" ) + letter + "\"" );
    const auto lone = QStringLiteral( "a" ) + QChar( 0xD800 ) + QStringLiteral( "b" );
    CHECK( responseProcessQuotedText( lone ) == QStringLiteral( "\"a\\uD800b\"" ) );
    // Every argument of a command, too.
    auto tagged = processResponse();
    tagged.response.steps[ 1 ].process.arguments = { tag };
    CHECK( responseProcessCommands( tagged ).front().contains(
        QStringLiteral( "\"run\\U000E0041.exe\"" ) ) );
}

TEST_CASE( "A process step's filter keeps lines plainly, inverted, case-insensitively or by group",
           "[actionsconfig][responses]" )
{
    ResponseProcessFilter filter;
    QString kept;
    // An empty pattern keeps every line whole.
    CHECK( responseProcessFilterKeeps( filter, QStringLiteral( "anything" ), &kept ) );
    CHECK( kept == QStringLiteral( "anything" ) );

    filter.pattern = QStringLiteral( "ERROR (\\d+)" );
    CHECK( responseProcessFilterKeeps( filter, QStringLiteral( "x ERROR 42 y" ), &kept ) );
    CHECK( kept == QStringLiteral( "x ERROR 42 y" ) );
    CHECK_FALSE( responseProcessFilterKeeps( filter, QStringLiteral( "error 42" ), &kept ) );

    filter.caseInsensitive = true;
    CHECK( responseProcessFilterKeeps( filter, QStringLiteral( "error 42" ), &kept ) );

    filter.group = QStringLiteral( "1" );
    CHECK( responseProcessFilterKeeps( filter, QStringLiteral( "x ERROR 42 y" ), &kept ) );
    CHECK( kept == QStringLiteral( "42" ) );

    filter.pattern = QStringLiteral( "code=(?<code>\\w+)" );
    filter.group = QStringLiteral( "code" );
    CHECK( responseProcessFilterKeeps( filter, QStringLiteral( "a code=E7 b" ), &kept ) );
    CHECK( kept == QStringLiteral( "E7" ) );
    // Compiled once (as the runtime does for every line of a program), the same.
    const auto compiled = responseProcessFilterRegex( filter );
    CHECK( compiled.isValid() );
    CHECK( responseProcessFilterKeeps( filter, compiled, QStringLiteral( "x CODE=Z9" ), &kept ) );
    CHECK( kept == QStringLiteral( "Z9" ) );
    CHECK_FALSE( responseProcessFilterKeeps( filter, compiled, QStringLiteral( "none" ), &kept ) );

    // Inverted: the lines it does not match, whole (a group means nothing there).
    filter.invert = true;
    CHECK_FALSE( responseProcessFilterKeeps( filter, QStringLiteral( "a code=E7 b" ), &kept ) );
    CHECK( responseProcessFilterKeeps( filter, QStringLiteral( "plain" ), &kept ) );
    CHECK( kept == QStringLiteral( "plain" ) );
}

TEST_CASE( "Process step placeholders are replaced per argument (#259b)",
           "[actionsconfig][responses]" )
{
    const QMap<QString, QString> values{ { QStringLiteral( "1" ), QStringLiteral( "first value" ) },
                                         { QStringLiteral( "name" ), QStringLiteral( "N" ) } };
    QStringList missing;
    CHECK( resolveResponseProcessText( QStringLiteral( "--x=${1}" ), values, &missing )
           == QStringLiteral( "--x=first value" ) );
    CHECK( resolveResponseProcessText( QStringLiteral( "${name}-${ name }" ), values, &missing )
           == QStringLiteral( "N-N" ) );
    // Only the ${name} form: other braces stay as they are.
    CHECK( resolveResponseProcessText( QStringLiteral( "{name} {\"a\":1}" ), values, &missing )
           == QStringLiteral( "{name} {\"a\":1}" ) );
    CHECK( missing.isEmpty() );
    CHECK( resolveResponseProcessText( QStringLiteral( "${nope}" ), values, &missing )
           == QStringLiteral( "${nope}" ) );
    CHECK( missing == QStringList{ QStringLiteral( "nope" ) } );
}

TEST_CASE( "A process approval fingerprint follows the programs, arguments and directories",
           "[actionsconfig][responses]" )
{
    auto response = processResponse();
    const auto fingerprint = responseProcessFingerprint( response );
    CHECK_FALSE( fingerprint.isEmpty() );
    CHECK( responseProcessPrograms( response ) == QStringList{ QStringLiteral( "tool.exe" ) } );
    // What it does with the output, or its delay, does not change what it starts.
    auto other = response;
    other.response.steps[ 1 ].process.capture = false;
    other.response.steps[ 1 ].delayMs = 999;
    other.name = QStringLiteral( "renamed" );
    CHECK( responseProcessFingerprint( other ) == fingerprint );
    other.response.steps[ 1 ].process.arguments.append( QStringLiteral( "more" ) );
    CHECK( responseProcessFingerprint( other ) != fingerprint );
    other = response;
    other.response.steps[ 1 ].process.workingDirectory = QStringLiteral( "C:/elsewhere" );
    CHECK( responseProcessFingerprint( other ) != fingerprint );
    // Two arguments are not one with a space.
    other = response;
    other.response.steps[ 1 ].process.arguments
        = QStringList{ QStringLiteral( "${port} two" ), QStringLiteral( "words" ) };
    CHECK( responseProcessFingerprint( other ) != fingerprint );
    // None for a response that starts nothing.
    other.response.steps = { inlineStep( QStringLiteral( "PING" ), 0 ) };
    CHECK( responseProcessFingerprint( other ).isEmpty() );
    CHECK( responseProcessPrograms( other ).isEmpty() );
}

TEST_CASE( "The public schema documents process steps (#259b)", "[actionsconfig][responses]" )
{
    QFile file( QStringLiteral( CILOGG_ACTIONS_SCHEMA_PATH ) );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    const auto defs = QJsonDocument::fromJson( file.readAll() ).object().value( "$defs" ).toObject();
    const auto step = defs.value( "responseStep" ).toObject();
    const auto properties = step.value( "properties" ).toObject();
    CHECK( properties.value( "kind" ).toObject().value( "enum" ).toArray().contains( "process" ) );
    for ( const auto* key : { "program", "arguments", "working_directory", "wait", "timeout_ms",
                              "capture", "capture_stderr", "filter", "stop_on_failure" } ) {
        CAPTURE( key );
        CHECK( properties.contains( QLatin1String( key ) ) );
    }
    CHECK( properties.value( "timeout_ms" ).toObject().value( "default" ).toInt() == 30000 );
    CHECK( step.value( "oneOf" ).toArray().size() == 3 );

    // #259b review: the schema refuses what CILogg refuses. A blank program, a placeholder in
    // the program or the working directory.
    const auto program = properties.value( "program" ).toObject();
    const QRegularExpression nonBlank( program.value( "pattern" ).toString() );
    REQUIRE( nonBlank.isValid() );
    CHECK( nonBlank.match( "tool.exe" ).hasMatch() );
    CHECK_FALSE( nonBlank.match( "   " ).hasMatch() );
    for ( const auto* key : { "program", "working_directory" } ) {
        CAPTURE( key );
        const QRegularExpression forbidden( properties.value( QLatin1String( key ) )
                                                .toObject()
                                                .value( "not" )
                                                .toObject()
                                                .value( "pattern" )
                                                .toString() );
        REQUIRE( forbidden.isValid() );
        CHECK( forbidden.match( "C:/x/${1}" ).hasMatch() );
        CHECK_FALSE( forbidden.match( "C:/x/{name}/$1" ).hasMatch() );
    }
    // A filter group number from 0 that fits an int.
    const auto group = properties.value( "filter" )
                           .toObject()
                           .value( "properties" )
                           .toObject()
                           .value( "group" )
                           .toObject();
    CHECK( group.value( "minimum" ).toInt( -1 ) == 0 );
    CHECK( group.value( "maximum" ).toDouble() == std::numeric_limits<int>::max() );
    // A batch file's arguments may hold no placeholder: the process branch refers to the rule.
    const auto batch = defs.value( "processStepWithoutBatchPlaceholders" ).toObject().value( "not" ).toObject();
    const QRegularExpression batchProgram( batch.value( "properties" )
                                               .toObject()
                                               .value( "program" )
                                               .toObject()
                                               .value( "pattern" )
                                               .toString() );
    REQUIRE( batchProgram.isValid() );
    // Review round 2: the same programs as the validation and the pack check (processstepcases.h).
    for ( const auto* name : processstepcases::Interpreters ) {
        CAPTURE( name );
        CHECK( batchProgram.match( QString::fromLatin1( name ) ).hasMatch() );
    }
    for ( const auto* name : processstepcases::Plain ) {
        CAPTURE( name );
        CHECK_FALSE( batchProgram.match( QString::fromLatin1( name ) ).hasMatch() );
    }
    // A quoted program is refused by the program's own rule.
    const QRegularExpression programForbidden(
        program.value( "not" ).toObject().value( "pattern" ).toString() );
    for ( const auto* quoted : processstepcases::Quoted ) {
        CAPTURE( quoted );
        CHECK( programForbidden.match( QString::fromLatin1( quoted ) ).hasMatch() );
    }
    for ( const auto* name : processstepcases::Plain ) {
        CAPTURE( name );
        CHECK_FALSE( programForbidden.match( QString::fromLatin1( name ) ).hasMatch() );
    }
    for ( const auto* name : processstepcases::Interpreters ) {
        CAPTURE( name );
        CHECK_FALSE( programForbidden.match( QString::fromLatin1( name ) ).hasMatch() );
    }
    // Review round 3: and so is a colon other than the drive's (an NTFS stream).
    for ( const auto* stream : processstepcases::Streams ) {
        CAPTURE( stream );
        CHECK( programForbidden.match( QString::fromLatin1( stream ) ).hasMatch() );
    }
    // Review round 5: and so is a shape Windows would rewrite, while plain paths stay allowed.
    for ( const auto* shape : processstepcases::Shapes ) {
        CAPTURE( shape );
        CHECK( programForbidden.match( QString::fromLatin1( shape ) ).hasMatch() );
    }
    // Review round 4: and so is a control or format character, or whitespace but a plain space,
    // in the program or the working directory.
    const QRegularExpression folderForbidden( properties.value( "working_directory" )
                                                  .toObject()
                                                  .value( "not" )
                                                  .toObject()
                                                  .value( "pattern" )
                                                  .toString() );
    REQUIRE( folderForbidden.isValid() );
    for ( const auto* text : processstepcases::ControlCharacters ) {
        CAPTURE( QString::fromUtf16( text ) );
        CHECK( programForbidden.match( QString::fromUtf16( text ) ).hasMatch() );
        CHECK( folderForbidden.match( QStringLiteral( "C:/w/" ) + QString::fromUtf16( text ) )
                   .hasMatch() );
    }
    CHECK( programForbidden.match( QStringLiteral( "run.bat" ) + QChar( 0 ) ).hasMatch() );
    CHECK_FALSE( programForbidden.match( QStringLiteral( "C:/Program Files/tool.exe" ) ).hasMatch() );
    CHECK_FALSE( folderForbidden.match( QStringLiteral( "C:/my work" ) ).hasMatch() );
    // Every code point the schema's class refuses is one CILogg refuses, and the other way round
    // (the class is written out by hand, so this keeps it in step with Qt's Unicode tables).
    // Deliberate drift detection (#259b review round 5): CILogg refuses by Qt's Unicode tables
    // (QChar::category, QChar::isSpace), the schema by a fixed class. When a Qt upgrade brings a
    // Unicode version with new Cc or Cf characters (or new spaces), this fails and names them in
    // `disagreeing` (hex): add them to the class in schemas/actions.schema.json (program and
    // working_directory, both "not" patterns; a supplementary one as its surrogate pair) and to
    // the documentation, then re-run the jsonschema check of the shared table. Do not loosen this
    // check to make it pass.
    QStringList disagreeing;
    for ( char32_t codePoint = 0; codePoint <= 0x10FFFF; ++codePoint ) {
        if ( ( codePoint >= 0xD800 && codePoint <= 0xDFFF ) || codePoint == U'"'
             || codePoint == U':' ) {
            continue; // lone surrogates; a quote and a colon have rules of their own
        }
        const auto candidate = QStringLiteral( "a" ) + QString::fromUcs4( &codePoint, 1 )
                               + QStringLiteral( ".exe" );
        const bool refused = cilogg::plugins::processstep::holdsControlCharacter( candidate );
        if ( programForbidden.match( candidate ).hasMatch() != refused
             || folderForbidden.match( candidate ).hasMatch() != refused ) {
            disagreeing.append( QString::number( static_cast<uint>( codePoint ), 16 ) );
        }
    }
    CAPTURE( disagreeing );
    CHECK( disagreeing.isEmpty() );
    CHECK( batch.value( "properties" )
               .toObject()
               .value( "arguments" )
               .toObject()
               .value( "contains" )
               .toObject()
               .value( "pattern" )
               .toString()
           == QStringLiteral( "\\$\\{" ) );
    CHECK( batch.value( "required" ).toArray() == QJsonArray{ "program", "arguments" } );
    const auto processBranch = step.value( "oneOf" ).toArray().at( 2 ).toObject();
    CHECK( processBranch.value( "allOf" ).toArray().contains(
        QJsonObject{ { "$ref", "#/$defs/processStepWithoutBatchPlaceholders" } } ) );
    CHECK( defs.value( "responseInstruction" )
               .toObject()
               .value( "properties" )
               .toObject()
               .contains( "skip_if_running" ) );
}

TEST_CASE( "An actions file older than version 5 may not hold process steps or skip_if_running",
           "[actionsconfig][responses][process]" )
{
    // Merge of #277 into #259b: version 5 marks every file an older CILogg cannot read, so the
    // parser and the schema refuse process steps and skip_if_running under 1, 3 or 4, as they do
    // inline steps.
    const auto file = []( const QString& version, const QString& run ) {
        return QStringLiteral( R"({ %1 "actions": [ { "id": 3, "name": "a",
                                     "sequence": { "type": "string", "value": "x" } } ],
            "responses": [ { "id": 1, "name": "r", "match": { "type": "string", "value": "boot" },
                             "response": %2 } ] })" )
            .arg( version, run )
            .toUtf8();
    };
    const auto process = QStringLiteral(
        R"({ "steps": [ { "kind": " Process ", "program": "notify", "wait": false } ] })" );
    const auto skip
        = QStringLiteral( R"({ "skip_if_running": true, "steps": [ { "action_id": 3 } ] })" );
    for ( const auto& run : { process, skip } ) {
        INFO( run.toStdString() );
        for ( const auto* older : { "\"version\": 1,", "\"version\": 3,", "\"version\": 4," } ) {
            CAPTURE( older );
            const auto parsed
                = ActionsConfigParser().parseJson( file( QString::fromLatin1( older ), run ) );
            REQUIRE( !parsed.errors.isEmpty() );
            CHECK( parsed.errors.first().contains( "version 5" ) );
        }
        const auto current = ActionsConfigParser().parseJson( file( "\"version\": 5,", run ) );
        CHECK( current.errors.isEmpty() );
        CHECK( current.warnings.isEmpty() );
        CHECK( ActionsConfigParser().parseJson( file( QString(), run ) ).errors.isEmpty() );
    }

    // The schema's rule for versions 1, 3 and 4 names both step kinds and skip_if_running.
    QFile schemaFile( QStringLiteral( CILOGG_ACTIONS_SCHEMA_PATH ) );
    REQUIRE( schemaFile.open( QIODevice::ReadOnly ) );
    const auto schema = QJsonDocument::fromJson( schemaFile.readAll() ).object();
    const auto responseRule = schema.value( "then" )
                                  .toObject()
                                  .value( "properties" )
                                  .toObject()
                                  .value( "responses" )
                                  .toObject()
                                  .value( "items" )
                                  .toObject()
                                  .value( "properties" )
                                  .toObject()
                                  .value( "response" )
                                  .toObject();
    CHECK( responseRule.value( "not" ).toObject().value( "required" ).toArray()
           == QJsonArray{ "skip_if_running" } );
    const auto kinds = responseRule.value( "properties" )
                           .toObject()
                           .value( "steps" )
                           .toObject()
                           .value( "items" )
                           .toObject()
                           .value( "not" )
                           .toObject()
                           .value( "properties" )
                           .toObject()
                           .value( "kind" )
                           .toObject()
                           .value( "enum" )
                           .toArray();
    CHECK( kinds == QJsonArray{ "inline", "process" } );
}

namespace {
// A response with this one process step, as Commander, the CLI, Python or the JSON view hands it
// to responseDefinitionFromVariantMap.
QVariantMap round7ResponseMap( const QVariantMap& step )
{
    return { { "id", 61 },
             { "name", "round 7" },
             { "match", QVariantMap{ { "type", "string" }, { "value", "READY" } } },
             { "response", QVariantMap{ { "steps", QVariantList{ step } } } } };
}

// The same response in an actions file (version 5).
QByteArray round7ActionsFile( const QVariantMap& step )
{
    return QJsonDocument(
               QJsonObject{ { "version", 5 },
                            { "actions", QJsonArray{} },
                            { "responses", QJsonArray{ QJsonObject::fromVariantMap(
                                               round7ResponseMap( step ) ) } } } )
        .toJson();
}

// Every field of a decoded process step, its kept source included, as JSON (so a number read as
// an int and one read as a double compare equal).
QJsonObject decodedStep( const ResponseProcessStep& process )
{
    return QJsonObject{ { "program", process.program },
                        { "arguments", QJsonArray::fromStringList( process.arguments ) },
                        { "working_directory", process.workingDirectory },
                        { "wait", process.wait },
                        { "timeout_ms", process.timeoutMs },
                        { "capture", process.capture },
                        { "capture_stderr", process.captureStderr },
                        { "pattern", process.filter.pattern },
                        { "invert", process.filter.invert },
                        { "case_insensitive", process.filter.caseInsensitive },
                        { "group", process.filter.group },
                        { "stop_on_failure", process.stopOnFailure },
                        { "output_tab", process.outputTab },
                        { "output_marker", process.outputMarker },
                        { "source", QJsonObject::fromVariantMap( process.source ) },
                        { "source_fields", QJsonObject::fromVariantMap( process.sourceFields ) } };
}

// The step as an actions file load decodes it (the load keeps its response).
QJsonObject fileDecodedStep( const QVariantMap& step, QStringList* warnings )
{
    const auto parsed = ActionsConfigParser().parseJson( round7ActionsFile( step ) );
    *warnings = parsed.warnings;
    REQUIRE( parsed.errors.isEmpty() );
    REQUIRE( parsed.responses.size() == 1 );
    REQUIRE( parsed.responses.front().response.steps.size() == 1 );
    return decodedStep( parsed.responses.front().response.steps.front().process );
}
} // namespace

TEST_CASE( "A definition map's lossy process step is refused, naming the field, and decodes as a "
           "file load does (#259b review round 7)",
           "[actionsconfig][responses][process][commander]" )
{
    // Commander, the CLI, Python and the JSON view once coerced "true" to true, "5000" to 5000 and
    // ["a", 5] to strings, and dropped an unknown filter key, while a reload of the saved file
    // read the step otherwise: what was approved was not what ran.
    struct Lossy {
        const char* label;
        QVariantMap step;
        QStringList named;
    };
    const QVariantMap base{ { "kind", "process" }, { "program", "tool" } };
    const auto with = [ &base ]( const QVariantMap& more ) {
        auto step = base;
        step.insert( more );
        return step;
    };
    const QVector<Lossy> cases = {
        { "a flag as text, and an unknown key",
          with( { { "stop_on_failure", "true" }, { "later", 1 } } ),
          { "stop_on_failure", "property 'later'" } },
        { "an unknown filter key",
          with( { { "filter", QVariantMap{ { "pattern", "x" }, { "later", true } } } } ),
          { "filter property 'later'" } },
        { "an argument that is not text",
          with( { { "arguments", QVariantList{ "a", 5 } } } ),
          { "arguments" } },
        { "a timeout that is not a number", with( { { "timeout_ms", "abc" } } ), { "timeout_ms" } },
        { "a timeout as text", with( { { "timeout_ms", "5000" } } ), { "timeout_ms" } },
        { "a negative timeout", with( { { "timeout_ms", -1 } } ), { "timeout_ms" } },
        { "wait as text", with( { { "wait", "false" } } ), { "wait" } },
        { "capture as a number", with( { { "capture", 1 } } ), { "capture" } },
        { "a filter flag as text",
          with( { { "filter", QVariantMap{ { "invert", "yes" } } } } ),
          { "filter.invert" } },
        { "a filter group that is not a whole number",
          with( { { "filter", QVariantMap{ { "group", 1.5 } } } } ),
          { "filter.group" } },
        { "a program that is not text", with( { { "program", 5 } } ), { "program" } },
        { "a working directory that is not text",
          with( { { "working_directory", QVariantList{ "C:/" } } } ),
          { "working_directory" } },
    };
    for ( const auto& lossy : cases ) {
        INFO( lossy.label );
        QString error;
        const auto response
            = responseDefinitionFromVariantMap( round7ResponseMap( lossy.step ), &error );
        INFO( error.toStdString() );
        CHECK_FALSE( error.isEmpty() );
        for ( const auto& name : lossy.named ) {
            CHECK( error.contains( name ) );
        }
        CHECK( error.contains( "step 1" ) );
        // The same decoding as the file loader's, which keeps the step and its JSON.
        QStringList warnings;
        const auto fromFile = fileDecodedStep( lossy.step, &warnings );
        CHECK_FALSE( warnings.isEmpty() );
        REQUIRE( response.response.steps.size() == 1 );
        CHECK( decodedStep( response.response.steps.front().process ) == fromFile );
        CHECK_FALSE( response.response.steps.front().process.source.isEmpty() );
    }
}

TEST_CASE( "A definition map refuses a process step's bad delay and a skip_if_running that is not "
           "true or false (#259b review round 8)",
           "[actionsconfig][responses][process][commander]" )
{
    // A map once coerced "500" to 500 and "no" to true, while the actions file and the pack check
    // took neither.
    const QVariantMap base{ { "kind", "process" }, { "program", "tool" } };
    for ( const auto& delay : QVariantList{ QVariant( "500" ), QVariant( -1 ), QVariant( 1.5 ),
                                            QVariant( 3000000000.0 ) } ) {
        INFO( delay.toString().toStdString() );
        auto step = base;
        step.insert( "delay_ms", delay );
        QString error;
        responseDefinitionFromVariantMap( round7ResponseMap( step ), &error );
        INFO( error.toStdString() );
        CHECK( error.contains( "delay_ms" ) );
        CHECK( error.contains( "step 1" ) );
        // A file keeps the step, reads the delay as 0 and warns about it (#323).
        QStringList warnings;
        fileDecodedStep( step, &warnings );
        CHECK( warnings.join( ' ' ).contains( "delay_ms" ) );
        // A step kept as it was read (here for a property this CILogg does not know) is written
        // back unchanged, its bad delay included (#323); once the delay is set, the new one is.
        auto keptStep = step;
        keptStep.insert( "future_option", 1 );
        const auto parsed = ActionsConfigParser().parseJson( round7ActionsFile( keptStep ) );
        REQUIRE( parsed.responses.size() == 1 );
        REQUIRE( parsed.responses.front().response.steps.size() == 1 );
        CHECK( parsed.responses.front().response.steps.front().delayMs == 0 );
        REQUIRE_FALSE( parsed.responses.front().response.steps.front().process.source.isEmpty() );
        auto loaded = parsed.responses.front();
        const auto written = [ &loaded ] {
            return responseDefinitionToVariantMap( loaded )
                .value( "response" )
                .toMap()
                .value( "steps" )
                .toList()
                .front()
                .toMap()
                .value( "delay_ms" );
        };
        CHECK( QJsonValue::fromVariant( written() ) == QJsonValue::fromVariant( delay ) );
        loaded.response.steps.front().delayMs = 40;
        CHECK( written().toInt() == 40 );
    }
    {
        auto step = base;
        step.insert( "delay_ms", 500 );
        QString error;
        const auto response
            = responseDefinitionFromVariantMap( round7ResponseMap( step ), &error );
        INFO( error.toStdString() );
        CHECK( error.isEmpty() );
        REQUIRE( response.response.steps.size() == 1 );
        CHECK( response.response.steps.front().delayMs == 500 );
    }
    for ( const auto& skip : QVariantList{ QVariant( "no" ), QVariant( "true" ), QVariant( 1 ) } ) {
        INFO( skip.toString().toStdString() );
        auto map = round7ResponseMap( base );
        auto responseAction = map.value( "response" ).toMap();
        responseAction.insert( "skip_if_running", skip );
        map.insert( "response", responseAction );
        QString error;
        responseDefinitionFromVariantMap( map, &error );
        CHECK( error.contains( "skip_if_running" ) );
    }
    for ( const bool skip : { true, false } ) {
        auto map = round7ResponseMap( base );
        auto responseAction = map.value( "response" ).toMap();
        responseAction.insert( "skip_if_running", skip );
        map.insert( "response", responseAction );
        QString error;
        const auto response = responseDefinitionFromVariantMap( map, &error );
        INFO( error.toStdString() );
        CHECK( error.isEmpty() );
        CHECK( response.response.skipIfRunning == skip );
    }
}

TEST_CASE( "An action or inline step's delay_ms is read by one strict reader from a map and from "
           "the actions file (#323)",
           "[actionsconfig][responses][commander]" )
{
    // A map once read "500" as 500 and the actions file read it as 0, with no word from either:
    // a response saved through Commander ran with another delay after a reload.
    const QVariantMap actionStep{ { "action_id", 2 } };
    const QVariantMap inlineStep{ { "kind", "inline" },
                                  { "action", QVariantMap{ { "type", "string" },
                                                           { "value", "GO" } } } };
    for ( const auto& base : { actionStep, inlineStep } ) {
        INFO( base.value( "kind", "action" ).toString().toStdString() );
        for ( const auto& delay :
              QVariantList{ QVariant( "500" ), QVariant( -1 ), QVariant( 1.5 ),
                            QVariant( 3000000000.0 ), QVariant( true ), QVariant() } ) {
            INFO( delay.toString().toStdString() );
            auto step = base;
            step.insert( "delay_ms", delay );
            // A map (Commander, the CLI, Python, MCP, the JSON view) refuses it, naming the field.
            QString error;
            responseDefinitionFromVariantMap( round7ResponseMap( step ), &error );
            INFO( error.toStdString() );
            CHECK( error.contains( "delay_ms" ) );
            CHECK( error.contains( "step 1" ) );
            // A file keeps the step, reads the delay as 0 and warns about it.
            const auto parsed = ActionsConfigParser().parseJson( round7ActionsFile( step ) );
            REQUIRE( parsed.errors.isEmpty() );
            REQUIRE( parsed.responses.size() == 1 );
            REQUIRE( parsed.responses.front().response.steps.size() == 1 );
            CHECK( parsed.responses.front().response.steps.front().delayMs == 0 );
            CHECK( parsed.warnings.join( ' ' ).contains( "delay_ms" ) );
        }
        // A whole number from 0 reads the same from both.
        for ( const auto& delay : QVariantList{ QVariant( 0 ), QVariant( 500 ), QVariant( 500.0 ) } ) {
            INFO( delay.toString().toStdString() );
            auto step = base;
            step.insert( "delay_ms", delay );
            QString error;
            const auto fromMap
                = responseDefinitionFromVariantMap( round7ResponseMap( step ), &error );
            INFO( error.toStdString() );
            CHECK_FALSE( error.contains( "delay_ms" ) );
            REQUIRE( fromMap.response.steps.size() == 1 );
            const auto parsed = ActionsConfigParser().parseJson( round7ActionsFile( step ) );
            REQUIRE( parsed.responses.size() == 1 );
            REQUIRE( parsed.responses.front().response.steps.size() == 1 );
            CHECK( fromMap.response.steps.front().delayMs == delay.toInt() );
            CHECK( parsed.responses.front().response.steps.front().delayMs == delay.toInt() );
            CHECK_FALSE( parsed.warnings.join( ' ' ).contains( "delay_ms" ) );
        }
    }
    // A step of an unknown kind keeps its delay as written, with no delay warning (#322).
    {
        const QVariantMap future{ { "kind", "confirm" }, { "delay_ms", "soon" } };
        const auto parsed = ActionsConfigParser().parseJson( round7ActionsFile( future ) );
        REQUIRE( parsed.responses.size() == 1 );
        REQUIRE( parsed.responses.front().response.steps.size() == 1 );
        CHECK( parsed.responses.front().response.steps.front().unknownSource.value( "delay_ms" )
               == QVariant( "soon" ) );
        CHECK_FALSE( parsed.warnings.join( ' ' ).contains( "Invalid delay_ms" ) );
    }
    // Every number type a caller may hand a map (Python ints arrive as qlonglong) reads the same.
    for ( const auto& delay : QVariantList{ QVariant( qlonglong( 250 ) ), QVariant( uint( 250 ) ),
                                            QVariant( 250.0f ) } ) {
        auto step = actionStep;
        step.insert( "delay_ms", delay );
        QString error;
        const auto fromMap = responseDefinitionFromVariantMap( round7ResponseMap( step ), &error );
        CHECK_FALSE( error.contains( "delay_ms" ) );
        REQUIRE( fromMap.response.steps.size() == 1 );
        CHECK( fromMap.response.steps.front().delayMs == 250 );
    }
    // No delay at all is 0, with no word.
    {
        QString error;
        const auto fromMap
            = responseDefinitionFromVariantMap( round7ResponseMap( actionStep ), &error );
        CHECK_FALSE( error.contains( "delay_ms" ) );
        REQUIRE( fromMap.response.steps.size() == 1 );
        CHECK( fromMap.response.steps.front().delayMs == 0 );
    }
    int delay = -1;
    CHECK( readResponseStepDelay( QJsonValue( QJsonValue::Undefined ), &delay ) );
    CHECK( delay == 0 );
    CHECK_FALSE( readResponseStepDelay( QJsonValue( QJsonValue::Null ), &delay ) );
    CHECK( readResponseStepDelay( QJsonValue( 2147483647.0 ), &delay ) );
    CHECK( delay == 2147483647 );
}

TEST_CASE( "Every valid process step shape reads the same from a map and after a save and reload "
           "(#259b review round 7)",
           "[actionsconfig][responses][process]" )
{
    // Qt turns a map's int into a JSON number (a double): a whole one is a timeout or a group.
    const QVariantMap base{ { "kind", "process" }, { "program", "tool.exe" } };
    const auto with = [ &base ]( const QVariantMap& more ) {
        auto step = base;
        step.insert( more );
        return step;
    };
    const auto fromJson = []( const char* json ) {
        return QJsonDocument::fromJson( QByteArray( json ) ).object().toVariantMap();
    };
    const QVector<QVariantMap> shapes = {
        base,
        with( { { "delay_ms", 25 },
                { "arguments", QStringList{ "--port", "${port}", "two words" } },
                { "working_directory", "C:/work" },
                { "wait", false },
                { "timeout_ms", 0 },
                { "capture", true },
                { "capture_stderr", true },
                { "filter", QVariantMap{ { "pattern", "^OK (\\d+)" },
                                         { "invert", false },
                                         { "case_insensitive", true },
                                         { "group", "1" } } },
                { "stop_on_failure", true } } ),
        with( { { "timeout_ms", 5000 } } ),
        with( { { "timeout_ms", qlonglong( 5000 ) } } ),
        with( { { "timeout_ms", 5000.0 } } ),
        with( { { "timeout_ms", std::numeric_limits<int>::max() } } ),
        with( { { "arguments", QVariantList{ "a", "b" } } } ),
        with( { { "arguments", QStringList{ QString(), "a\nb" } } } ),
        with( { { "arguments", QVariantList{} } } ),
        with( { { "capture", true }, { "filter", QVariantMap{ { "group", 2 } } } } ),
        with( { { "capture", true },
                { "filter", QVariantMap{ { "pattern", "(?<id>\\d+)" }, { "group", "id" } } } } ),
        with( { { "filter", QVariantMap{} } } ),
        // #259c: the output routing.
        with( { { "capture", true },
                { "output_tab", "Process output" },
                { "output_marker", true } } ),
        with( { { "capture", true }, { "output_tab", "Build log" }, { "output_marker", false } } ),
        with( { { "output_tab", "" } } ),
        // As the CLI and Python send it: parsed from JSON text.
        fromJson( R"({ "kind": "process", "program": "tool", "arguments": [ "x" ],
                       "timeout_ms": 1500, "wait": true, "filter": { "group": 0 } })" ),
    };
    for ( qsizetype index = 0; index < shapes.size(); ++index ) {
        CAPTURE( index );
        const auto& shape = shapes.at( index );
        QString error;
        const auto response = responseDefinitionFromVariantMap( round7ResponseMap( shape ), &error );
        INFO( error.toStdString() );
        REQUIRE( error.isEmpty() );
        REQUIRE( response.response.steps.size() == 1 );
        const auto& process = response.response.steps.front().process;
        CHECK( process.source.isEmpty() );
        // The file loader reads the same map the same way, without a warning.
        QStringList warnings;
        CHECK( decodedStep( process ) == fileDecodedStep( shape, &warnings ) );
        CHECK( warnings.isEmpty() );
        // Saved and reloaded: identical fields.
        const auto parsed = ActionsConfigParser().parseJson(
            ActionsRepository::serialize( {}, { response } ) );
        INFO( parsed.warnings.join( "; " ).toStdString() );
        REQUIRE( parsed.errors.isEmpty() );
        CHECK( parsed.warnings.isEmpty() );
        REQUIRE( parsed.responses.size() == 1 );
        REQUIRE( parsed.responses.front().response.steps.size() == 1 );
        const auto& reloaded = parsed.responses.front().response.steps.front();
        CHECK( decodedStep( reloaded.process ) == decodedStep( process ) );
        CHECK( reloaded.delayMs == response.response.steps.front().delayMs );
        // And through the map again (the JSON view, Commander's get then update).
        const auto again = responseDefinitionFromVariantMap(
            responseDefinitionToVariantMap( parsed.responses.front() ), &error );
        REQUIRE( error.isEmpty() );
        REQUIRE( again.response.steps.size() == 1 );
        CHECK( decodedStep( again.response.steps.front().process ) == decodedStep( process ) );
    }
}

TEST_CASE( "A process step's output routing roundtrips and its tab name is checked (#259c)",
           "[actionsconfig][responses][process]" )
{
    auto response = processResponse();
    auto& process = response.response.steps[ 1 ].process;
    process.outputTab = QStringLiteral( "Build log" );
    process.outputMarker = true;
    QString error;
    REQUIRE( validateResponseDefinition( response, &error ) );

    // Through a definition map (Commander, CLI, MCP, Python, the JSON view).
    const auto map = responseDefinitionToVariantMap( response );
    const auto stepMap
        = map.value( "response" ).toMap().value( "steps" ).toList().at( 1 ).toMap();
    CHECK( stepMap.value( "output_tab" ) == QStringLiteral( "Build log" ) );
    CHECK( stepMap.value( "output_marker" ).toBool() );
    const auto restored = responseDefinitionFromVariantMap( map, &error );
    INFO( error.toStdString() );
    REQUIRE( error.isEmpty() );
    REQUIRE( restored.response.steps.size() == 2 );
    CHECK( restored.response.steps.at( 1 ).process.outputTab == QStringLiteral( "Build log" ) );
    CHECK( restored.response.steps.at( 1 ).process.outputMarker );
    CHECK( restored.response.steps.at( 1 ).process.source.isEmpty() );

    // Through an actions file (version 5, as for any process step), without a warning.
    const auto parsed = ActionsConfigParser().parseJson( ActionsRepository::serialize( {}, { response } ) );
    INFO( parsed.warnings.join( "; " ).toStdString() );
    REQUIRE( parsed.errors.isEmpty() );
    REQUIRE( parsed.warnings.isEmpty() );
    REQUIRE( parsed.responses.size() == 1 );
    const auto& reloaded = parsed.responses.front().response.steps.at( 1 ).process;
    CHECK( reloaded.outputTab == QStringLiteral( "Build log" ) );
    CHECK( reloaded.outputMarker );
    CHECK( actionsFileVersionFor( { response } ) == 5 );

    // A step without routing writes neither field, so a CILogg from before them reads it as it
    // was.
    const auto plainStep = responseDefinitionToVariantMap( processResponse() )
                               .value( "response" )
                               .toMap()
                               .value( "steps" )
                               .toList()
                               .at( 1 )
                               .toMap();
    CHECK_FALSE( plainStep.contains( "output_tab" ) );
    CHECK_FALSE( plainStep.contains( "output_marker" ) );

    // The tab name: at most 100 characters, not only spaces, no control or format character.
    CHECK( responseProcessDefaultOutputTab() == QStringLiteral( "Process output" ) );
    for ( const auto& good : { QString(), responseProcessDefaultOutputTab(),
                               QStringLiteral( "two words" ), QString( 100, QLatin1Char( 'x' ) ) } ) {
        CAPTURE( good );
        process.outputTab = good;
        CHECK( validateResponseProcessStep( process, &error ) );
        CHECK( responseProcessOutputTabRefusal( good ).isEmpty() );
    }
    for ( const auto& bad : { QStringLiteral( "   " ), QString( 101, QLatin1Char( 'x' ) ),
                              QStringLiteral( "a\tb" ), QStringLiteral( "a\nb" ),
                              QString( QStringLiteral( "a" ) + QChar( 0x202E )
                                       + QStringLiteral( "b" ) ) } ) {
        CAPTURE( bad );
        process.outputTab = bad;
        CHECK_FALSE( validateResponseProcessStep( process, &error ) );
        CHECK( error.contains( "output tab" ) );
        CHECK_FALSE( validateResponseDefinition( response, &error ) );
    }

    // The length counts code points, as the schema's maxLength does: a character outside the
    // Basic Multilingual Plane (two UTF-16 units) is one (review of #259c).
    const char32_t face = 0x1F600;
    const auto astral = QString::fromUcs4( &face, 1 );
    REQUIRE( astral.size() == 2 );
    CHECK( cilogg::plugins::processstep::codePointCount( astral ) == 1 );
    CHECK( cilogg::plugins::processstep::codePointCount( QStringLiteral( "ab" ) + astral ) == 3 );
    // A lone surrogate is one code point too.
    CHECK( cilogg::plugins::processstep::codePointCount( QString( QChar( 0xD800 ) ) ) == 1 );
    const auto astralName = []( const QString& character, int count ) {
        QString name;
        for ( int index = 0; index < count; ++index ) {
            name += character;
        }
        return name;
    };
    const auto longest = astralName( astral, cilogg::plugins::processstep::MaxOutputTabNameChars );
    REQUIRE( longest.size() == 2 * cilogg::plugins::processstep::MaxOutputTabNameChars );
    CHECK( cilogg::plugins::processstep::validOutputTabName( longest ) );
    process.outputTab = longest;
    CHECK( validateResponseProcessStep( process, &error ) );
    const auto tooLong
        = astralName( astral, cilogg::plugins::processstep::MaxOutputTabNameChars + 1 );
    CHECK_FALSE( cilogg::plugins::processstep::validOutputTabName( tooLong ) );
    process.outputTab = tooLong;
    CHECK_FALSE( validateResponseProcessStep( process, &error ) );
    CHECK( error.contains( "output tab" ) );
    // Mixed: 99 plain characters and one astral one make 100.
    CHECK( cilogg::plugins::processstep::validOutputTabName(
        QString( cilogg::plugins::processstep::MaxOutputTabNameChars - 1, QLatin1Char( 'x' ) )
        + astral ) );
}

TEST_CASE( "A definition map refuses output routing it cannot read; a file keeps the step "
           "(#259c)",
           "[actionsconfig][responses][process][commander]" )
{
    struct Lossy {
        const char* label;
        QVariantMap more;
        const char* named;
    };
    const QVector<Lossy> cases = {
        { "a tab that is a number", { { "output_tab", 5 } }, "output_tab" },
        { "a tab that is a flag", { { "output_tab", true } }, "output_tab" },
        { "a blank tab", { { "output_tab", "   " } }, "output_tab" },
        { "a tab with a line break", { { "output_tab", "a\nb" } }, "output_tab" },
        { "a tab too long", { { "output_tab", QString( 101, QLatin1Char( 'x' ) ) } }, "output_tab" },
        { "a marker as text", { { "output_marker", "yes" } }, "output_marker" },
        { "a marker as a number", { { "output_marker", 1 } }, "output_marker" },
    };
    for ( const auto& lossy : cases ) {
        INFO( lossy.label );
        QVariantMap step{ { "kind", "process" }, { "program", "tool" }, { "capture", true } };
        step.insert( lossy.more );
        QString error;
        const auto response = responseDefinitionFromVariantMap( round7ResponseMap( step ), &error );
        INFO( error.toStdString() );
        CHECK( error.contains( QLatin1String( lossy.named ) ) );
        CHECK( error.contains( "step 1" ) );
        // The file loader decodes it the same way, keeps it as written, and warns.
        QStringList warnings;
        const auto fromFile = fileDecodedStep( step, &warnings );
        CHECK_FALSE( warnings.isEmpty() );
        REQUIRE( response.response.steps.size() == 1 );
        const auto& process = response.response.steps.front().process;
        CHECK( decodedStep( process ) == fromFile );
        CHECK_FALSE( process.source.isEmpty() );
        // What it could not read keeps its default: no tab, no marker.
        CHECK( process.outputTab.isEmpty() );
        CHECK_FALSE( process.outputMarker );
        // And a save writes the step back as the file had it.
        const auto saved = responseDefinitionToVariantMap( response )
                               .value( "response" )
                               .toMap()
                               .value( "steps" )
                               .toList()
                               .front()
                               .toMap();
        CHECK( saved == process.source );
    }
}

TEST_CASE( "The public schema documents a process step's output routing (#259c)",
           "[actionsconfig][responses][process]" )
{
    QFile file( QStringLiteral( CILOGG_ACTIONS_SCHEMA_PATH ) );
    REQUIRE( file.open( QIODevice::ReadOnly ) );
    const auto defs = QJsonDocument::fromJson( file.readAll() ).object().value( "$defs" ).toObject();
    const auto properties
        = defs.value( "responseStep" ).toObject().value( "properties" ).toObject();
    const auto tab = properties.value( "output_tab" ).toObject();
    CHECK( tab.value( "type" ).toString() == QStringLiteral( "string" ) );
    CHECK( tab.value( "maxLength" ).toInt()
           == cilogg::plugins::processstep::MaxOutputTabNameChars );
    CHECK( properties.value( "output_marker" ).toObject().value( "type" ).toString()
           == QStringLiteral( "boolean" ) );
    const QRegularExpression notBlank( tab.value( "pattern" ).toString() );
    REQUIRE( notBlank.isValid() );
    CHECK( notBlank.match( QString() ).hasMatch() );
    CHECK( notBlank.match( QStringLiteral( "Process output" ) ).hasMatch() );
    CHECK_FALSE( notBlank.match( QStringLiteral( "   " ) ).hasMatch() );
    const QRegularExpression forbidden(
        tab.value( "not" ).toObject().value( "pattern" ).toString() );
    REQUIRE( forbidden.isValid() );
    CHECK_FALSE( forbidden.match( QStringLiteral( "Process output" ) ).hasMatch() );
    for ( const auto* text : processstepcases::ControlCharacters ) {
        CAPTURE( QString::fromUtf16( text ) );
        CHECK( forbidden.match( QStringLiteral( "tab " ) + QString::fromUtf16( text ) ).hasMatch() );
    }
    // The same characters as the working directory refuses (one class, kept in step with Qt by
    // the process step schema test).
    CHECK( QStringLiteral( "\\$\\{|" ) + tab.value( "not" ).toObject().value( "pattern" ).toString()
           == properties.value( "working_directory" )
                  .toObject()
                  .value( "not" )
                  .toObject()
                  .value( "pattern" )
                  .toString() );
    // A step of kind "action" or "inline" holds neither.
    const auto withoutProcess
        = defs.value( "responseStepWithoutProcessFields" ).toObject().value( "not" ).toObject();
    const auto required = withoutProcess.value( "anyOf" ).toArray();
    CHECK( required.contains( QJsonObject{ { "required", QJsonArray{ "output_tab" } } } ) );
    CHECK( required.contains( QJsonObject{ { "required", QJsonArray{ "output_marker" } } } ) );
}
