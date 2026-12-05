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
// - the program and the working directory hold no control or format character (Unicode
//   categories Cc and Cf: U+0001, U+202E, ...) and no whitespace but U+0020 (tab, vertical tab,
//   form feed, NBSP, U+2028, ...) (review round 4): QProcess quotes a program only when it holds a
//   space, and Windows (CreateProcess, with no application name) ends the program at a space OR a
//   tab, and the whole command line at a NUL, so "C:\x\run.bat<TAB>x" runs run.bat while the rule
//   below would check the file name "run.bat<TAB>x";
// - the program holds no '"' (QProcess quotes the program itself; a program that already holds
//   quotes is passed on as it is);
// - the program holds no colon but a drive's (review round 3): "C:\x\notes.txt:run.bat" names an
//   NTFS stream of notes.txt, which would be checked as notes.txt; no real program needs one;
// - a program that reads its own arguments as a command line (cmd / cmd.exe, a .bat or a .cmd
//   file, which Windows runs through cmd.exe and which QProcess does not quote for) holds no
//   placeholder in its arguments.
namespace cilogg::plugins::processstep {

enum class Refusal {
    None,
    ProgramPlaceholder,
    ProgramControlCharacter,
    ProgramQuoted,
    ProgramColon,
    WorkingDirectoryPlaceholder,
    WorkingDirectoryControlCharacter,
    InterpreterArgumentPlaceholder,
};

// Whether `text` holds a placeholder (anything from "${").
bool hasPlaceholder( const QString& text );

// Whether `text` holds a control or format character (Unicode categories Cc and Cf, by code
// point, so outside the BMP too) or whitespace other than U+0020 (QChar::isSpace: tab, line
// breaks, NBSP, U+2028, U+3000, ...).
bool holdsControlCharacter( const QString& text );

// Whether `program` (trimmed) holds a colon other than a drive's: the drive's is at index 1 after
// a drive letter ("C:\x", "C:x") or right after a "\\?\" or "\\.\" prefix and a drive letter.
bool holdsNonDriveColon( const QString& program );

// The program path as Windows resolves it: trimmed and without trailing dots and spaces.
QString normalisedProgram( const QString& program );

// Whether `program`, once normalised, is a command interpreter that parses its own arguments:
// its base name (after the last separator or the drive's colon) is cmd or cmd.exe, or its
// extension is .bat or .cmd (any case).
bool parsesOwnArguments( const QString& program );

// Why a step of this program, working directory and arguments may not run, or Refusal::None.
Refusal refusal( const QString& program, const QString& workingDirectory,
                 const QStringList& arguments );

} // namespace cilogg::plugins::processstep
