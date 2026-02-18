/*
 * Author:      Ashish Dasu
 * file:        shell.c
 * description: Unix shell with pipelines, I/O redirection, and built-in commands
 */

/* <> means don't check the local directory */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <stdbool.h>

/* " " means check the local directory */
#include "parser.h"

/* you'll need these includes later: */
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <fcntl.h>
#include <limits.h>

#define MAX_TOKENS 32
#define MAX_PIPE_CMDS 4

// Calling built in cd
static int do_cd(int argc, char **argv) {
	// cd
	if (argc == 1) {
		char *dir = getenv("HOME");

		/* $HOME path error */
		if (chdir(dir) != 0) {
			fprintf(stderr, "cd: %s\n", strerror(errno));
			return 1;
		}

		// cd successful
		return 0;
	}

	// cd path
	else if (argc == 2) {
		// path does not exist
		if (chdir(argv[1]) != 0) {
			fprintf(stderr, "cd: %s\n", strerror(errno));
			return 1;
		}

		// cd path successful
		return 0;
	}

	else {
		fprintf(stderr, "cd: wrong number of arguments\n");
		return 1;
	}
}

static int do_pwd(int argc) {
	char buf[PATH_MAX];

	// pwd does not have additional args
	if (argc != 1) {
		fprintf(stderr, "pwd: too many arguments\n");
		return 1;
	}

	// Getting current working directory
	getcwd(buf, sizeof(buf));
	// Print current directory
	printf("%s\n", buf);

	return 0;
}

static int do_exit(int argc, char **argv){
	// More than 1 args
	if (argc > 2) {
		fprintf(stderr, "exit: too many arguments\n");
		return 1;
	}

	// Exit with status of 2nd arg
	if (argc == 2)
			exit(atoi(argv[1]));

	// exit
	exit(0);
}

// Starting child process for external command and returning pid to parent
static pid_t extern_cmd_start_proc(char **argv, char *infile, char *outfile) {
    pid_t pid = fork();

    // fork failed to create new child proc
    if (pid < 0) {
        fprintf(stderr, "%s\n", strerror(errno));
        return -1;
    }

    // Child
    if (pid == 0) {
        // ^C should kill child processes
        signal(SIGINT, SIG_DFL);

        // input redirection
        if (infile) {
            int fd = open(infile, O_RDONLY);
            if (fd < 0) {
                fprintf(stderr, "%s: %s\n", infile, strerror(errno));
                exit(1);
            }
            dup2(fd, 0);
            close(fd);
        }

        // output redirection
        if (outfile) {
            int fd = open(outfile, O_WRONLY | O_CREAT | O_TRUNC, 0666);
            if (fd < 0) {
                fprintf(stderr, "%s: %s\n", outfile, strerror(errno));
                exit(1);
            }
            dup2(fd, 1);
            close(fd);
        }

        // exec
        execvp(argv[0], argv);

        // exec failed
        fprintf(stderr, "%s: %s\n", argv[0], strerror(errno));
        exit(EXIT_FAILURE);
    }

    return pid;
}


// Parent waiting for pid from child
static int wait_for_proc(pid_t pid) {
	int stat;

	do {
		waitpid(pid, &stat, WUNTRACED);
	} while (!WIFEXITED(stat) && !WIFSIGNALED(stat));

	// If child exited successfully
	if (WIFEXITED(stat))
		return WEXITSTATUS(stat);

	// Child signaled
	return 1;
}


// quick scan: does the token list contain a pipe?
static bool has_pipe(char **tokens, int n_tokens) {
    for (int i = 0; i < n_tokens; i++)
        if (strcmp(tokens[i], "|") == 0) return true;
    return false;
}

// Build argv' and capture redirections from a *segment* tokens[start..end] (inclusive).
// Returns argc' (>=0) on success, or -1 on "weird input".
static int build_args_segment(char **tokens, int start, int end, char **argv_out, char **infile, char **outfile) {
    *infile = NULL;
    *outfile = NULL;

    int j = 0;
    for (int i = start; i <= end; i++) {
        if (strcmp(tokens[i], "<") == 0) {
            if (i + 1 <= end &&
                strcmp(tokens[i+1], "<") != 0 &&
                strcmp(tokens[i+1], ">") != 0 &&
                strcmp(tokens[i+1], "|") != 0)
            {
                *infile = tokens[i+1];
                i++;
            } else {
                return -1;
            }
        } else if (strcmp(tokens[i], ">") == 0) {
            if (i + 1 <= end &&
                strcmp(tokens[i+1], "<") != 0 &&
                strcmp(tokens[i+1], ">") != 0 &&
                strcmp(tokens[i+1], "|") != 0)
            {
                *outfile = tokens[i+1];
                i++;
            } else {
                return -1;
            }
        } else if (strcmp(tokens[i], "|") == 0) {
            // shouldn't happen in a single segment
            return -1;
        } else {
            argv_out[j++] = tokens[i];
        }
    }
    argv_out[j] = NULL;
    return j;
}

// Returns the pipeline exit status
static int run_pipeline(char **tokens, int n_tokens)
{
    // split by "|"
    int seg_starts[MAX_PIPE_CMDS];
    int seg_ends[MAX_PIPE_CMDS];
    int seg_count = 0;

    int cur_start = 0;
    for (int i = 0; i < n_tokens; i++) {
        if (strcmp(tokens[i], "|") == 0) {
            if (i == cur_start) {
                fprintf(stderr, "syntax error\n");
                return 1;
            }
            if (seg_count >= MAX_PIPE_CMDS) {
                fprintf(stderr, "pipeline too long\n");
                return 1;
            }
            seg_starts[seg_count] = cur_start;
            seg_ends[seg_count] = i - 1;
            seg_count++;
            cur_start = i + 1;
        }
    }
    // tail
    if (cur_start >= n_tokens) {
        fprintf(stderr, "syntax error\n");
        return 1;
    }
    if (seg_count >= MAX_PIPE_CMDS) {
        fprintf(stderr, "pipeline too long\n");
        return 1;
    }
    seg_starts[seg_count] = cur_start;
    seg_ends[seg_count] = n_tokens - 1;
    seg_count++;

    // argv/in/out per stage
    char *argvs[MAX_PIPE_CMDS][MAX_TOKENS];
    char *infiles[MAX_PIPE_CMDS];
    char *outfiles[MAX_PIPE_CMDS];

    for (int s = 0; s < seg_count; s++) {
        int argc_s = build_args_segment(tokens, seg_starts[s], seg_ends[s],
                                        argvs[s], &infiles[s], &outfiles[s]);
        if (argc_s < 0 || argvs[s][0] == NULL) {
            fprintf(stderr, "redirection: missing filename or unsupported syntax\n");
            return 1;
        }
        // no built-ins in pipelines
        if (strcmp(argvs[s][0], "cd") == 0 ||
            strcmp(argvs[s][0], "pwd") == 0 ||
            strcmp(argvs[s][0], "exit") == 0) {
            fprintf(stderr, "cannot pipe built-in command\n");
            return 1;
        }
    }

    // pipes
    int pipefd[MAX_PIPE_CMDS - 1][2];
    for (int i = 0; i < seg_count - 1; i++) {
        if (pipe(pipefd[i]) < 0) {
            fprintf(stderr, "pipe: %s\n", strerror(errno));
            // close any earlier pipes
            for (int k = 0; k < i; k++) {
                close(pipefd[k][0]);
                close(pipefd[k][1]);
            }
            return 1;
        }
    }

    // fork stages
    pid_t pids[MAX_PIPE_CMDS];
    for (int s = 0; s < seg_count; s++) {
        pid_t pid = fork();
        if (pid < 0) {
            fprintf(stderr, "%s\n", strerror(errno));
            for (int k = 0; k < seg_count - 1; k++) {
                close(pipefd[k][0]);
                close(pipefd[k][1]);
            }
            return 1;
        }

        if (pid == 0) {
            signal(SIGINT, SIG_DFL);

            if (s > 0)          dup2(pipefd[s-1][0], 0);  // stdin <- prev
            if (s < seg_count-1) dup2(pipefd[s][1], 1);   // stdout -> next

            // close fds in child
            for (int k = 0; k < seg_count - 1; k++) {
                close(pipefd[k][0]);
                close(pipefd[k][1]);
            }

            // per-stage redirection
            if (infiles[s]) {
                int fd = open(infiles[s], O_RDONLY);
                if (fd < 0) { fprintf(stderr, "%s: %s\n", infiles[s], strerror(errno)); exit(1); }
                dup2(fd, 0);
                close(fd);
            }
            if (outfiles[s]) {
                int fd = open(outfiles[s], O_WRONLY | O_CREAT | O_TRUNC, 0666);
                if (fd < 0) { fprintf(stderr, "%s: %s\n", outfiles[s], strerror(errno)); exit(1); }
                dup2(fd, 1);
                close(fd);
            }

            execvp(argvs[s][0], argvs[s]);
            fprintf(stderr, "%s: %s\n", argvs[s][0], strerror(errno));
            exit(EXIT_FAILURE);
        }

        pids[s] = pid;
    }

    // close fds in parent
    for (int k = 0; k < seg_count - 1; k++) {
        close(pipefd[k][0]);
        close(pipefd[k][1]);
    }

    // wait; return last stage status
    int last_status = 1;
    for (int s = 0; s < seg_count; s++) {
        int st = 0;
        do {
            waitpid(pids[s], &st, WUNTRACED);
        } while (!WIFEXITED(st) && !WIFSIGNALED(st));
        if (pids[s] == pids[seg_count - 1]) {
            if (WIFEXITED(st)) last_status = WEXITSTATUS(st);
            else last_status = 1;
        }
    }
    return last_status;
}


int main(int argc, char **argv)
{
	// Needed for $? so status can be set by built in commands
	int status = 0;

    bool interactive = isatty(STDIN_FILENO); /* see: man 3 isatty */
    FILE *fp = stdin;



    if (argc == 2) {
        interactive = false;
        fp = fopen(argv[1], "r");
        if (fp == NULL) {
            fprintf(stderr, "%s: %s\n", argv[1], strerror(errno));
            exit(EXIT_FAILURE); /* see: man 3 exit */
        }
    }

    if (argc > 2) {
        fprintf(stderr, "%s: too many arguments\n", argv[0]);
        exit(EXIT_FAILURE);
    }

	/* After handling args disabling ^C so that we can exit command without exiting our shell */
	if (interactive) signal(SIGINT, SIG_IGN);

    char line[1024], linebuf[1024];
    char *tokens[MAX_TOKENS];

    /* loop:
     *   if interactive: print prompt
     *   read line, break if end of file
     *   tokenize it
     *   print it out <-- your logic goes here
     */
     while (true) {
        if (interactive) {
            /* print prompt. flush stdout, since normally the tty driver doesn't
             * do this until it sees '\n'
             */
           	printf("$ ");
		fflush(stdout);
        }

        /* see: man 3 fgets (fgets returns NULL on end of file)
         */
        if (!fgets(line, sizeof(line), fp))
            break;

        /* read a line, tokenize it, and print it out
         */
        int n_tokens = parse(line, MAX_TOKENS, tokens, linebuf, sizeof(linebuf));

	/* Empty line */
	if (n_tokens == 0)
	  continue;

	// Printing exit status to buffer
	for (int i = 0; i < n_tokens; i++) {
	  // Can use static buffer since token replacement happens within iteration
	  // Where $? appears in command, replace with status code in buffer
	  if (strcmp(tokens[i], "$?") == 0) {
		  static char qbuf[16];
		  snprintf(qbuf, sizeof qbuf, "%d", status);
		  tokens[i] = qbuf;
	  }
	}

	// Pipelines
	if (has_pipe(tokens, n_tokens)) {
	  status = run_pipeline(tokens, n_tokens);
	  continue;
	}

	/* First token is cd */
	if (strcmp(tokens[0], "cd") == 0) {
	  status = do_cd(n_tokens, tokens);
	  continue;
	}

	/* First token in pwd. We do not need argv */
	if (strcmp(tokens[0], "pwd") == 0) {
	  status = do_pwd(n_tokens);
	  continue;
	}

	/* First token is exit */
	if (strcmp(tokens[0], "exit") == 0) {
	  status = do_exit(n_tokens, tokens);
	  continue;
	}

        /* External Commands */
        char *argv2[MAX_TOKENS];
        char *infile = NULL, *outfile = NULL;
        int argc2 = build_args_segment(tokens, 0, n_tokens - 1, argv2, &infile, &outfile);

        if (argc2 < 0) {
            // handle weird input or missing filenames
            fprintf(stderr, "redirection: missing filename or unsupported syntax\n");
            status = 1;
            continue;
        }

        // Nothing to exec after >. Not an error but handle
        if (argv2[0] == NULL) {
            status = 1;
            continue;
        }

        pid_t pid = extern_cmd_start_proc(argv2, infile, outfile);
        if (pid == -1) {
            status = 1;
            continue;
        }

	status = wait_for_proc(pid);
    }
	if (interactive) printf("\n"); 	/* Printing new line after ^D for clean look */

	return 0;
}
