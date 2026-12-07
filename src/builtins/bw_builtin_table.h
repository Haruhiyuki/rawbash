#ifndef BW_BUILTIN_TABLE_H
#define BW_BUILTIN_TABLE_H
/* 同一份名称表供查找、帮助、补全与拼写提示使用。 */
#define BW_BUILTIN_TABLE(X) \
    X("cd", cd, "cd [-L|-P] [dir]", "Change the working directory.", "-L use the logical path; -P use the physical path. With no dir, use HOME; cd - uses OLDPWD.") \
    X("pwd", pwd, "pwd [-L|-P]", "Print the working directory.", "-L print the logical directory; -P print the physical directory.") \
    X("pushd", pushd, "pushd [-n] [+N | -N | dir]", "Add or rotate directories on the directory stack.", "-n leave the working directory unchanged.") \
    X("popd", popd, "popd [-n] [+N | -N]", "Remove a directory from the directory stack.", "-n leave the working directory unchanged.") \
    X("dirs", dirs, "dirs [-clpv] [+N | -N]", "Display the directory stack.", "-c clear; -l full paths; -p one entry per line; -v include indices.") \
    X("type", type, "type [-atpP] name ...", "Describe how names are interpreted as commands.", "-a list all matches; -t print the command type; -p/-P print executable paths.") \
    X("command", command, "command [-pVv] command [arg ...]", "Run a command, bypassing shell functions.", "-v print how command is resolved; -V describe it; -p use the default search path.") \
    X("builtin", builtin, "builtin [name [arg ...]]", "Run a shell builtin.", "Arguments are passed to the builtin without resolving a function or an external command.") \
    X("echo", echo, "echo [-neE] [arg ...]", "Write arguments to standard output.", "-n omit the final newline; -e interpret backslash escapes; -E disable escapes.") \
    X("printf", printf, "printf [-v var] format [arguments]", "Format and print arguments.", "The format is reused for remaining arguments. -v var assigns the formatted result instead of printing it.") \
    X("read", read, "read [-r] [-n count] [-d delim] [-p prompt] [-a array] [-u fd] [-t timeout] [name ...]", "Read a line and assign fields to variables.", "-r preserve backslashes; -n count limit characters; -d delim use a delimiter; -a array collect fields; -u fd read from a descriptor; -t timeout set a read deadline.") \
    X("mapfile", mapfile, "mapfile [-t] [-d delim] [-n count] [-s count] [-O origin] [-u fd] [array]", "Read records into an indexed array.", "-t strip delimiters; -d select delimiter; -n limit records; -s skip records; -O start at index; -u select input descriptor.") \
    X("readarray", mapfile, "readarray [-t] [-d delim] [-n count] [-s count] [-O origin] [-u fd] [array]", "Alias for mapfile.", "Accepts the same supported options as mapfile.") \
    X("getopts", getopts, "getopts optstring name [arg ...]", "Parse short options.", "OPTIND selects the argument; OPTARG contains its value; a leading colon enables silent error reporting.") \
    X("export", export, "export [-n] [name[=value] ...] or export -p", "Mark variables for export to child processes.", "-n remove the export attribute; -p display exported variables.") \
    X("unset", unset, "unset [-fv] [name ...]", "Remove variables or functions.", "-v remove variables; -f remove functions.") \
    X("declare", declare, "declare [-aAigprx] [name[=value] ...]", "Set variable attributes and values.", "-a indexed array; -A associative array; -i integer; -g global; -p print; -r readonly; -x export.") \
    X("typeset", declare, "typeset [-aAigprx] [name[=value] ...]", "Alias for declare.", "Accepts the same supported options as declare.") \
    X("local", local, "local [option] name[=value] ...", "Declare variables local to a function.", "The variable is scoped to the current function. Options are similar to declare.") \
    X("readonly", readonly, "readonly [-aAp] [name[=value] ...]", "Mark variables as readonly.", "-a indexed array; -A associative array; -p display readonly variables.") \
    X("exit", exit, "exit [n]", "Exit the shell with status n.", "If n is omitted, use the status of the last command.") \
    X("return", return, "return [n]", "Return from a function or sourced script.", "If n is omitted, use the status of the last command.") \
    X("break", break, "break [n]", "Exit an enclosing loop.", "If n is specified, exit n levels of enclosing loops.") \
    X("continue", continue, "continue [n]", "Resume an enclosing loop.", "If n is specified, resume the nth enclosing loop.") \
    X("jobs", jobs, "jobs [-l|-p]", "List background jobs.", "-l include process IDs; -p print process IDs only.") \
    X("wait", wait, "wait [id ...]", "Wait for background jobs.", "Accepts a process ID or job specifier; without operands wait for all jobs.") \
    X("kill", kill, "kill [-s sigspec | -n signum | -sigspec] pid|%job ...", "Send a signal to a process or job.", "-l list or translate signal names; supports HUP, INT, KILL, TERM and 0.") \
    X("shift", shift, "shift [n]", "Shift positional parameters.", "Remove n positional parameters; default n is 1.") \
    X("source", source, "source filename [arguments]", "Execute commands from a file in this shell.", "Optional arguments become positional parameters while the file runs.") \
    X(".", source, ". filename [arguments]", "Execute commands from a file in this shell.", "Optional arguments become positional parameters while the file runs.") \
    X("eval", eval, "eval [arg ...]", "Evaluate arguments as shell commands.", "Join arguments with spaces and parse the resulting string as shell input.") \
    X("exec", exec, "exec [command [arguments]]", "Execute a command and exit the shell, or apply redirections.", "Without a command, apply redirections to the current shell.") \
    X("set", set, "set [-eufxCB] [-o option] [--] [arg ...]", "Set shell options or positional parameters.", "-o selects a named option; +o clears it. -- replaces the positional parameters.") \
    X("shopt", shopt, "shopt [-pqsu] [-o] [option ...]", "Set or display shell options.", "-s enable; -u disable; -q test silently; -p print restorable commands; -o select set options.") \
    X("alias", alias, "alias [-p] [name[=value] ...]", "Define or display aliases.", "With no operands, list aliases; name=value creates or replaces an alias.") \
    X("unalias", unalias, "unalias [-a] name ...", "Remove aliases.", "-a removes all aliases.") \
    X("trap", trap, "trap [-lp] [arg] [signal ...]", "Set or display signal handlers.", "-l list known signals; -p display traps; use - as the action to restore the default.") \
    X("history", history, "history [-c] [n]", "Display or clear command history.", "-c clear the history; n limits the number of lines printed.") \
    X("test", test, "test [expr]", "Evaluate a conditional expression.", "Return 0 for true and 1 for false. Supports string, numeric and file tests.") \
    X("[", test, "[ expr ]", "Evaluate a conditional expression.", "Like test, but requires the closing ] operand.") \
    X("true", true, "true", "Return a successful status.", "Exit status: 0.") \
    X("false", false, "false", "Return an unsuccessful status.", "Exit status: 1.") \
    X(":", true, ":", "Do nothing and return success.", "Arguments and redirections are evaluated. Exit status: 0.") \
    X("help", help, "help [-s] [name ...]", "Display information about shell builtins.", "Without operands, list supported builtins. -s prints just the usage of each named builtin.")
#endif
