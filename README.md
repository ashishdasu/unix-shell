# Unix Shell

A Unix shell written in C.

## shell.c

Implements a working shell that handles interactive use and script file execution. In interactive mode it prints a prompt and ignores Ctrl-C so running commands can be interrupted without killing the shell itself. In script mode it reads and executes lines from a file passed as an argument.

Built-in commands (`cd`, `pwd`, `exit`) are handled directly in the shell process. External commands are run by forking a child process and calling `execvp`. Input and output redirection (`<` and `>`) are handled by opening the target file and remapping the appropriate file descriptor with `dup2` before exec. The `$?` token is expanded to the exit status of the last command before tokenization is passed to execution.

Pipelines of up to four commands are supported. The shell parses the token list into segments separated by `|`, creates an OS pipe between each adjacent pair of stages, forks a child for each stage, wires stdout to the write end of the next pipe and stdin to the read end of the previous one, closes all pipe ends in both parent and children, and waits on all children, returning the exit status of the last stage.
