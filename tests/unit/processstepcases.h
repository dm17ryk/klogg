#pragma once

// #259b review rounds 2 to 5: the programs every layer (validation, parser, runtime, pack check,
// schema) must agree on. A command interpreter (cmd / cmd.exe, a .bat or .cmd file) may not take a
// placeholder in its arguments; a quoted program, one with a colon other than its drive's (an
// NTFS stream), and one whose shape Windows would rewrite (round 5: a trailing separator, an
// empty component, a last "." or ".." component, a component ending in a dot or a space other
// than a "." or ".." folder before the file name, which round 6 allows) are refused whatever
// their arguments. A program is trimmed first: leading and trailing spaces of the whole text are
// not part of it.
namespace processstepcases {

// Programs that parse their own arguments: refused with a ${...} argument, allowed without one.
// (Round 5: "x.bat." and "cmd.exe." moved to Shapes, refused whatever their arguments.)
constexpr const char* Interpreters[] = {
    "run.bat",
    "RUN.CMD",
    "  C:/x/Run.Bat  ",
    "a.cmd ",
    "x.bat ",
    "x.BAT",
    "cmd",
    "cmd.exe",
    "CMD.EXE",
    "C:\\Windows\\System32\\CMD.EXE",
    // Drive-relative: still cmd.exe and x.bat in the drive's current folder.
    "C:cmd.exe",
    "C:x.bat",
    // A drive after a "\\?\" or "\\.\" prefix.
    "\\\\?\\C:\\tools\\run.bat",
    "\\\\.\\C:\\Windows\\System32\\cmd.exe",
    "\\\\?\\C:cmd.exe",
    // Review round 6: "." and ".." folders before the file name only move the folder.
    "C:\\x\\..\\cmd.exe",
    ".\\run.bat",
    "../tools/run.cmd",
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
    // Round 5: plain shapes stay allowed: forward slashes, spaces, dots inside a name.
    "tools/run.exe",
    "C:\\Program Files\\tool.exe",
    "C:/a b/c d.exe",
    "C:\\ lead\\tool.exe",
    "/usr/bin/python3",
    ".hidden.exe",
    "C:\\x\\.tools\\tool.exe",
    "\\\\?\\UNC\\server\\share\\tool.exe",
    // Review round 6: a "." or ".." folder before the file name (a program in the working
    // directory on Linux and macOS, or next to CILogg's current folder).
    "./run.sh",
    "../bin/tool",
    "..\\tool.exe",
    "tools/./run.exe",
    "a/../b/tool.exe",
    "C:\\x\\.\\tool.exe",
    "\\\\server\\share\\..\\tool.exe",
};

// Review round 5: programs whose shape Windows rewrites before it opens the file (it drops a
// component's trailing dots and spaces, folds "." and "..", merges separators), refused even with
// fixed arguments: "C:\x\run.bat\." runs run.bat while its text has an empty file name.
constexpr const char* Shapes[] = {
    "run.bat\\.",
    "run.bat/.",
    "run.bat\\.\\.",
    "run.bat.\\.",
    "C:\\Windows\\System32\\cmd.exe\\.",
    "C:\\x\\\\run.bat",
    "C:\\x\\run.bat\\",
    "run.bat .",
    "C:\\a.\\tool.exe",
    // Round 2's trailing dots: refused now rather than read as the name without them.
    "x.bat.",
    "cmd.exe.",
    "C:\\tools\\notify.bat. . ",
    "tool.exe.",
    // More of the same class.
    "C:\\a \\tool.exe",
    "tools//run.exe",
    "C:",
    "C:\\",
    "/",
    "\\\\",
    "\\\\\\tool.exe",
    "\\\\?\\",
    "\\\\.\\C:\\x\\..\\cmd.exe",
    "\\\\?\\C:\\tools\\run.bat\\.",
    // Review round 6: still refused: a "." or ".." last part, a folder ending in a dot or a space
    // other than "." and "..", and "." or ".." after a "\\?\" or "\\.\" prefix.
    ".",
    "..",
    "./",
    "tools/..",
    "tools\\.",
    "../",
    "C:\\x\\...\\tool.exe",
    ". \\tool.exe",
    "\\\\?\\C:\\x\\.\\tool.exe",
    "\\\\?\\C:\\x\\..\\tool.exe",
    "//?/C:/x/../tool.exe",
};

// Shapes whose file name, once Windows drops what it ignores, is an interpreter: the helper still
// says so (defence in depth behind the shape rule).
constexpr const char* ShapedInterpreters[] = {
    "run.bat\\.",   "run.bat/.", "run.bat\\.\\.", "run.bat.\\.",
    "C:\\Windows\\System32\\cmd.exe\\.", "x.bat.", "cmd.exe.", "C:\\tools\\notify.bat. . ",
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
    // U+202E as a hex escape: GCC's -Werror=bidi-chars refuses the \u form of a bidi control.
    u"C:\\x\\run.bat\x202E" u"txt.exe",
    u"run.bat\u200Bfoo",
    u"run.bat\uFEFFfoo",
    u"run.bat\001foo",
    u"run.bat\x85" u"foo",
    u"run.bat\x7F" u"foo",
    u"tool\U000E0001.exe",
};

} // namespace processstepcases
