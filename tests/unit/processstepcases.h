#pragma once

// #259b review round 2: the programs every layer (validation, parser, runtime, pack check,
// schema) must agree on. A command interpreter (cmd / cmd.exe, a .bat or .cmd file, after
// trailing dots and spaces and an NTFS stream suffix are stripped) may not take a placeholder in
// its arguments; a quoted program is refused whatever its arguments.
namespace processstepcases {

// Programs that parse their own arguments: refused with a ${...} argument, allowed without one.
constexpr const char* Interpreters[] = {
    "run.bat",
    "RUN.CMD",
    "  C:/x/Run.Bat  ",
    "a.cmd ",
    "x.bat.",
    "x.bat ",
    "x.BAT",
    "x.bat::$DATA",
    "x.bat:stream",
    "C:\\tools\\notify.bat. . ",
    "C:\\tools\\notify.bat.::$DATA",
    "cmd",
    "cmd.exe",
    "CMD.EXE",
    "cmd.exe.",
    "C:\\Windows\\System32\\CMD.EXE",
    "C:/Windows/System32/cmd.exe::$DATA",
    "C:cmd.exe",
    "C:x.bat",
};

// Programs that do not: their arguments may hold placeholders.
constexpr const char* Plain[] = {
    "tool.exe",
    "notify",
    "python.exe",
    "C:\\a.b\\tool.exe",
    "C:\\x.bat\\tool.exe",
    "C:\\cmd\\tool.exe",
    "batch.bat.exe",
    "mycmd.exe",
    "cmdx",
    "cmd .exe",
    "cmd.exe.bak",
    "ab:c.bat",
};

// Quoted programs: refused even with fixed arguments (QProcess quotes the program itself, and
// passes one that already holds quotes on as it is).
constexpr const char* Quoted[] = {
    "\"x.bat\"",
    "\"C:\\tools\\notify.bat\"",
    "\"C:\\Program Files\\tool.exe\"",
    "tool\".exe",
};

} // namespace processstepcases
