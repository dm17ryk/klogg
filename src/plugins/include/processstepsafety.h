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
// - the program has a plain shape (review round 5, ProgramShape): once trimmed, it does not end in
//   a separator ('\' or '/'), has no empty component ("C:\x\\run.bat"; the leading "\\" of a UNC
//   path or of a "\\?\" or "\\.\" prefix is not one), its last component is not "." or "..", and
//   no component ends in a dot or a space, except a "." or ".." folder before the last component
//   (review round 6: "./run.sh", "../bin/tool", "C:\x\..\cmd.exe"), which only moves the folder;
//   after a "\\?\" or "\\.\" prefix not even those. Windows rewrites each refused shape before it
//   opens the file (it drops a component's trailing dots and spaces, folds "." and "..", merges
//   separators), so "C:\x\run.bat\." runs C:\x\run.bat while the text's file name, after its
//   last separator, is empty. With them refused, the file name checked below is the one Windows
//   opens: the class of rewrites is closed, not one case;
// - a program that reads its own arguments as a command line (cmd / cmd.exe, a .bat or a .cmd
//   file, which Windows runs through cmd.exe and which QProcess does not quote for) holds no
//   placeholder in its arguments.
//
// The runtime adds a second layer just before a program starts (review round 5): it resolves the
// program to the file that will run (resolvedProgram), checks that file (and the file it links
// to) for an interpreter (resolvedParsesOwnArguments), and starts that absolute path, so the
// string checked is the one the operating system is given.
namespace cilogg::plugins::processstep {

enum class Refusal {
    None,
    ProgramPlaceholder,
    ProgramControlCharacter,
    ProgramQuoted,
    ProgramColon,
    ProgramShape,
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

// Whether `program` (trimmed) has a shape Windows would rewrite before it opens the file: it ends
// in a separator, or after its root (a drive "C:" or "C:\", a leading separator, a UNC "\\", or a
// "\\?\" or "\\.\" prefix with an optional drive) it is empty or has an empty component, a last
// component "." or "..", or a component that ends in a dot or a space other than a "." or ".."
// folder before the last component (allowed without a "\\?\" or "\\.\" prefix, review round 6).
bool holdsAmbiguousShape( const QString& program );

// The program trimmed and without trailing dots, spaces and separators (what is left of the path
// once Windows drops what it ignores at the end). The validation refuses such programs
// (holdsAmbiguousShape); this keeps parsesOwnArguments right for them all the same.
QString normalisedProgram( const QString& program );

// Whether `program`, once normalised, is a command interpreter that parses its own arguments:
// its base name (after the last separator or the drive's colon) is cmd or cmd.exe, or its
// extension is .bat or .cmd (any case).
bool parsesOwnArguments( const QString& program );

// Why a step of this program, working directory and arguments may not run, or Refusal::None.
Refusal refusal( const QString& program, const QString& workingDirectory,
                 const QStringList& arguments );

// The file a step's program (trimmed) runs, as an absolute path, resolved the way the platform's
// process start resolves it, or an empty string when there is no such file:
// - Windows (CreateProcess with no application name, as QProcess calls it, '/' turned into '\';
//   probed with CreateProcessW in review rounds 5 and 6): a relative program ("tool.exe",
//   "sub\tool.exe") is looked for in CILogg's own folder, the current folder (unless
//   NoDefaultCurrentDirectoryInExePath is set and the program holds no '\'), the system folder,
//   the 16-bit system folder, the Windows folder and then the PATH folders, in this order, with
//   ".exe" appended when its file name has no extension; a drive-absolute, drive-relative
//   ("C:tool.exe"), rooted ("\tools\tool.exe"), UNC or dot-relative (".\tool.exe",
//   "..\bin\tool.exe") one is that one file, made absolute against the current folder, and
//   without an extension it is the file as written if there is one, else the file with ".exe".
//   The working directory plays no part. QStandardPaths::findExecutable is not used there: it
//   searches only PATH and tries every PATHEXT extension (.bat, .cmd, ...), so "run" could be
//   found as run.bat while Windows runs run.exe or nothing.
// - Elsewhere (as QProcess resolves it): a name without '/' through QStandardPaths::findExecutable
//   (PATH), and a path with '/' (".\run.sh" and "../bin/tool" too) against the working directory
//   (the child's current folder when execve runs), or CILogg's current folder when there is none.
//   On macOS a "<name>.app" bundle folder resolves to its executable (CFBundle, as QProcess).
//
// The approval covers the command as written, not this file (review round 6, as a shell's
// command does): a PATH change, or a tool.exe put in CILogg's folder or the current folder, runs
// under the same approval. An absolute program path avoids that; the journal records the file.
QString resolvedProgram( const QString& program, const QString& workingDirectory );

// Whether `resolvedPath` (from resolvedProgram), or the file it links to (its canonical path), is
// a command interpreter (parsesOwnArguments) as Windows starts it. Always false on other
// platforms: only Windows runs a .bat or .cmd file through cmd.exe and makes cmd.exe parse the
// command line it is given.
bool resolvedParsesOwnArguments( const QString& resolvedPath );

// #259c: the longest name of the CILogg tab a process step writes its kept output to.
constexpr int MaxOutputTabNameChars = 100;

// Whether `name` is a process step's output tab ("output_tab") CILogg takes: empty (no tab), or
// text that holds something other than spaces, at most MaxOutputTabNameChars characters (code
// points, as the schema's maxLength counts them: a character outside the Basic Multilingual Plane
// is one) and no control or format character (holdsControlCharacter but a plain space). It only
// names a tab (CILogg makes the file name from it), so it decides nothing about what runs.
bool validOutputTabName( const QString& name );

// How many code points `text` holds: a surrogate pair counts once, a lone surrogate once.
qsizetype codePointCount( const QString& text );

} // namespace cilogg::plugins::processstep
