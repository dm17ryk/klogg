#pragma once

// #259b review rounds 2 and 3: the programs every layer (validation, parser, runtime, pack check,
// schema) must agree on. A command interpreter (cmd / cmd.exe, a .bat or .cmd file, after
// trailing dots and spaces are stripped) may not take a placeholder in its arguments; a quoted
// program, or one with a colon other than its drive's (an NTFS stream), is refused whatever its
// arguments.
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
    "C:\\tools\\notify.bat. . ",
    "cmd",
    "cmd.exe",
    "CMD.EXE",
    "cmd.exe.",
    "C:\\Windows\\System32\\CMD.EXE",
    // Drive-relative: still cmd.exe and x.bat in the drive's current folder.
    "C:cmd.exe",
    "C:x.bat",
    // A drive after a "\\?\" or "\\.\" prefix.
    "\\\\?\\C:\\tools\\run.bat",
    "\\\\.\\C:\\Windows\\System32\\cmd.exe",
    "\\\\?\\C:cmd.exe",
};

// Programs that do not: their arguments may hold placeholders.
constexpr const char* Plain[] = {
    "tool.exe",
    "notify",
    "python.exe",
    "C:\\a\\tool.exe",
    "C:\\a.b\\tool.exe",
    "C:\\x.bat\\tool.exe",
    "C:\\cmd\\tool.exe",
    "batch.bat.exe",
    "mycmd.exe",
    "cmdx",
    "cmd .exe",
    "cmd.exe.bak",
    "\\\\?\\C:\\tools\\tool.exe",
    "\\\\server\\share\\tool.exe",
};

// Quoted programs: refused even with fixed arguments (QProcess quotes the program itself, and
// passes one that already holds quotes on as it is).
constexpr const char* Quoted[] = {
    "\"x.bat\"",
    "\"C:\\tools\\notify.bat\"",
    "\"C:\\Program Files\\tool.exe\"",
    "tool\".exe",
};

// Review round 3: programs with a colon other than a drive's (an NTFS stream, which Windows runs
// as a file of its own), refused even with fixed arguments.
constexpr const char* Streams[] = {
    "ab:c.bat",
    "x.bat::$DATA",
    "x.bat:stream",
    "C:\\x\\notes.txt:run.bat",
    "C:\\tools\\notify.bat.::$DATA",
    "C:/Windows/System32/cmd.exe::$DATA",
    "C:cmd.exe:s",
    "C::x.bat",
    "1:\\tool.exe",
    "\\\\?\\C:\\x\\notes.txt:run.bat",
    "\\\\?\\:\\tool.exe",
    "tool.exe:",
};

// Review round 4: programs (and working directories) with a control or format character, or with
// whitespace other than U+0020, refused even with fixed arguments. QProcess quotes a program only
// when it holds a space, and Windows ends the program at a tab as at a space: "C:\x\run.bat<TAB>foo"
// runs run.bat through cmd.exe. (A NUL, which ends the whole command line, cannot be in this table:
// the tests check it on its own.) Adjacent literals keep a hex escape from taking the next letters.
constexpr const char16_t* ControlCharacters[] = {
    u"C:\\x\\run.bat\tfoo",
    u"run.bat\tfoo",
    u"tool.exe\t--fixed",
    u"run.bat\t",
    u"\trun.bat",
    u"run.bat\vfoo",
    u"run.bat\ffoo",
    u"run.bat\rfoo",
    u"run.bat\nfoo",
    u"run.bat\u00A0foo",
    u"run.bat\u2028foo",
    u"run.bat\u2029foo",
    u"run.bat\u3000foo",
    u"C:\\x\\run.bat\u202Etxt.exe",
    u"run.bat\u200Bfoo",
    u"run.bat\uFEFFfoo",
    u"run.bat\001foo",
    u"run.bat\x85" u"foo",
    u"run.bat\x7F" u"foo",
    u"tool\U000E0001.exe",
};

} // namespace processstepcases
