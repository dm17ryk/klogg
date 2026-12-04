#pragma once

#include <QString>
#include <QStringList>

// The one rule (#259b review rounds 1 and 2) for what a response's process step may hold, shared
// by the validation and the actions file parser (responseProcessStepRefusal), the runtime check
// before a program starts, and the configuration pack check (packcanonical). The public schema
// (schemas/actions.schema.json, processStepWithoutBatchPlaceholders) mirrors it as far as a JSON
// Schema pattern can.
//
// The approval covers a step as written, so the log may not choose what runs:
// - the program and the working directory hold no placeholder (${...});
// - the program holds no '"' (QProcess quotes the program itself; a program that already holds
//   quotes is passed on as it is);
// - a program that reads its own arguments as a command line (cmd / cmd.exe, a .bat or a .cmd
//   file, which Windows runs through cmd.exe and which QProcess does not quote for) holds no
//   placeholder in its arguments.
namespace cilogg::plugins::processstep {

enum class Refusal {
    None,
    ProgramPlaceholder,
    ProgramQuoted,
    WorkingDirectoryPlaceholder,
    InterpreterArgumentPlaceholder,
};

// Whether `text` holds a placeholder (anything from "${").
bool hasPlaceholder( const QString& text );

// The program path as Windows resolves it: trimmed, without an NTFS stream suffix (":stream" or
// "::$DATA" after the file name; a drive's colon stays) and without trailing dots and spaces.
QString normalisedProgram( const QString& program );

// Whether `program`, once normalised, is a command interpreter that parses its own arguments:
// its base name is cmd or cmd.exe, or its extension is .bat or .cmd (any case).
bool parsesOwnArguments( const QString& program );

// Why a step of this program, working directory and arguments may not run, or Refusal::None.
Refusal refusal( const QString& program, const QString& workingDirectory,
                 const QStringList& arguments );

} // namespace cilogg::plugins::processstep
