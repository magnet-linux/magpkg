#!/bin/lisp
(load "/fetch/build.lisp")
(make-dir "/src")
(check (= (symlink "/busybox-1.38.0" "/src/busybox-1.38.0") 0) "cannot stage BusyBox source")

; Static ash and the file/text tools used by subsequent bootstrap scripts.
(define bb-src "/src/busybox-1.38.0")
(define bb-build "/build/busybox")
(make-dir bb-build)

; Upstream dispatch looks up applets in bytewise name order.
(define bb-applets
  '("[" "ash" "awk" "basename" "cat" "chmod" "cmp" "comm" "cp" "cut" "date" "dd" "diff"
    "dirname" "echo" "egrep" "env" "expr" "false" "fgrep" "find" "grep" "head"
    "hostname" "id" "install" "kill" "ln" "ls" "mkdir" "mktemp" "mv" "nproc"
    "od" "printf" "pwd" "readlink" "realpath" "rm" "rmdir" "sed" "sh" "sleep" "sort" "tail"
    "tee" "test" "touch" "tr" "true" "uname" "uniq" "wc" "which" "xargs"))

(defun bb-config-name (name)
  (cond ((string=? name "[") 'TEST1) ((string=? name "sh") 'SH_IS_ASH)
    (else (let ((bytes (byte-list name)) (upper ()))
      (while bytes (setq upper (cons (- (car bytes) 32) upper)) (setq bytes (cdr bytes)))
      (string->symbol (list->string (reverse-list upper)))))))

(define bb-options (new-table))
(let ((xs bb-applets))
  (while xs (table-put bb-options (bb-config-name (car xs)) "1") (setq xs (cdr xs))))
(let ((xs '(HAVE_DOT_CONFIG BUSYBOX STATIC INSTALL_APPLET_SYMLINKS FEATURE_BUFFERS_USE_MALLOC
            SHELL_ASH ASH_OPTIMIZE_FOR_SIZE ASH_JOB_CONTROL ASH_ALIAS ASH_ECHO ASH_PRINTF
            ASH_TEST ASH_GETOPTS FEATURE_SH_MATH FEATURE_SH_MATH_64 FEATURE_TEST_64
            FEATURE_LS_SORTFILES
            FEATURE_AWK_LIBM FEATURE_FIND_PRINT0 FEATURE_FIND_MTIME FEATURE_FIND_MMIN
            FEATURE_FIND_PERM FEATURE_FIND_TYPE FEATURE_FIND_MAXDEPTH FEATURE_FIND_NEWER
            FEATURE_FIND_EXEC FEATURE_FIND_NOT FEATURE_FIND_PAREN FEATURE_FIND_PRUNE
            FEATURE_FIND_DEPTH FEATURE_FIND_PATH FEATURE_FIND_REGEX FEATURE_FIND_LINKS
            FEATURE_XARGS_SUPPORT_QUOTES FEATURE_XARGS_SUPPORT_ZERO_TERM
            FEATURE_XARGS_SUPPORT_REPL_STR FEATURE_SORT_BIG FEATURE_READLINK_FOLLOW
            FEATURE_DIFF_DIR FEATURE_TR_CLASSES FEATURE_TR_EQUIV FEATURE_FANCY_ECHO
            FEATURE_FANCY_HEAD FEATURE_FANCY_TAIL FEATURE_TOUCH_SUSV3
            FEATURE_PRESERVE_HARDLINKS LONG_OPTS FEATURE_INSTALL_LONG_OPTIONS
            FEATURE_DD_IBS_OBS FEATURE_DATE_ISOFMT FEATURE_DATE_COMPAT
            FEATURE_GREP_CONTEXT FEATURE_LS_FOLLOWLINKS FEATURE_LS_TIMESTAMPS
            FEATURE_LS_FILETYPES FEATURE_LS_RECURSIVE)))
  (while xs (table-put bb-options (car xs) "1") (setq xs (cdr xs))))
(let ((xs '((BUSYBOX_EXEC_PATH "\"/proc/self/exe\"") (FEATURE_COPYBUF_KB "4") (UNAME_OSNAME "\"GNU/Linux\"")
            (FEATURE_EDITING_MAX_LEN "0") (FEATURE_EDITING_HISTORY "0")
            (LAST_SUPPORTED_WCHAR "0") (FEATURE_DEFAULT_PASSWD_ALGO "\"\""))))
  (while xs (table-put bb-options (car (car xs)) (cadr (car xs))) (setq xs (cdr xs))))

(define bb-fd ())
(defun bb-open-header (name)
  (setq bb-fd (open (join-path bb-build name) 577 420))
  (check (not (signed< bb-fd 0)) (concat "cannot generate " name)))
(defun bb-line (parts)
  (while parts (write-text (car parts) bb-fd) (setq parts (cdr parts)))
  (write-byte 10 bb-fd))
(defun bb-close-header () (check (= (close bb-fd) 0) "cannot close BusyBox header"))

; Config.src and the //config: annotations in each directory form its Kconfig
; input. Follow the same source directives as the upstream top-level Config.in.
(defun bb-config-option (name)
  (let ((v (table-get bb-options (string->symbol name))))
    (when v (bb-line (list "#define CONFIG_" name " " v)))
    (bb-line (list "#define ENABLE_" name (if v " 1" " 0")))
    (bb-line (list "#define IF_" name "(...)" (if v " __VA_ARGS__" "")))
    (bb-line (list "#define IF_NOT_" name "(...)" (if v "" " __VA_ARGS__")))))

(defun bb-config-file (path annotations)
  (let ((s (read-file path)) (i 0) (j 0) (line ()) (prefix ()))
    (while (signed< i (string-length s))
      (setq j i)
      (while (and (signed< j (string-length s)) (not (= (string-ref s j) 10))) (setq j (+ j 1)))
      (when (or (not annotations) (= (string-ref s i) 47))
        (setq line (slice s i j))
        (setq prefix (cond ((starts? line "//config:config ") 16) ((starts? line "//config:menuconfig ") 20)
                           ((and (not annotations) (starts? line "config ")) 7)
                           ((and (not annotations) (starts? line "menuconfig ")) 11)))
        (cond (prefix (bb-config-option (trim-space (slice line prefix (string-length line)))))
              ((and (not annotations) (starts? line "source ") (ends-with line "/Config.in"))
                (bb-config-dir (join-path bb-src (slice line 7 (- (string-length line) 10)))))))
      (setq i (+ j 1)))))

(defun bb-config-dir (dir)
  (bb-config-file (join-path dir "Config.src") ())
  (let ((files (directory dir)))
    (while files
      (when (ends-with (car files) ".c") (bb-config-file (join-path dir (car files)) t))
      (setq files (cdr files)))))

(bb-open-header "autoconf.h")
(bb-line '("#define BB_EXTRA_VERSION \"\""))
(bb-config-file (join-path bb-src "Config.in") ())
(bb-close-header)

(defun bb-main (name)
  (cond ((string=? name "sh") "ash") ((string=? name "[") "test")
        ((or (string=? name "egrep") (string=? name "fgrep")) "grep") (else name)))
(bb-open-header "applets.h")
(let ((xs bb-applets))
  (while xs (bb-line (list "int " (bb-main (car xs)) "_main(int, char **);")) (setq xs (cdr xs))))
(bb-close-header)

(write-file (join-path bb-build "NUM_APPLETS.h")
  (concat "#define NUM_APPLETS " (concat (number-text (count bb-applets)) "\n")))
(bb-open-header "applet_tables.h")
(bb-line '("#include \"NUM_APPLETS.h\""))
(bb-line '("#define KNOWN_APPNAME_OFFSETS 0"))
(bb-line '("const char applet_names[] ALIGN1 ="))
(let ((xs bb-applets) (i 0))
  (while xs
    (bb-line (list "\"" (car xs) "\\0\""))
    (unless (string=? (car xs) "[") (bb-line (list "#define APPLET_NO_" (car xs) " " (number-text i))))
    (setq i (+ i 1)) (setq xs (cdr xs))))
(bb-line '(";"))
(bb-line '("#ifndef SKIP_applet_main"))
(bb-line '("int (*const applet_main[])(int, char **) = {"))
(let ((xs bb-applets))
  (while xs (bb-line (list (bb-main (car xs)) "_main,")) (setq xs (cdr xs))))
(bb-line '("};"))
(bb-line '("#endif"))
(bb-close-header)

(write-file (join-path bb-build "usage_compressed.h") "#define UNPACKED_USAGE_LENGTH 0\n")
(write-file (join-path bb-build "common_bufsiz.h")
  "enum { COMMON_BUFSIZE = 1024 };\nextern char bb_common_bufsiz1[];\n#define setup_common_bufsiz() ((void)0)\n")

(define bb-flags
  '("-O1" "-funsigned-char" "-D_GNU_SOURCE" "-DNDEBUG" "-DBB_VER=\"1.38.0\""
    "-I/build/busybox" "-I/src/busybox-1.38.0/include" "-I/src/busybox-1.38.0/libbb" "-I/usr/include"))

(define bb-sources
  '(
    ("coreutils"
      basename cat chmod comm cp cut date dd dirname echo env expr false head id install
      ln ls mkdir mktemp mv nproc od printf pwd readlink realpath rm rmdir sleep sort
      tail tee test test_ptr_hack touch tr true uname uniq wc)
    ("coreutils/libcoreutils"
      cp_mv_stat)
    ("debianutils"
      which)
    ("editors"
      awk cmp diff sed)
    ("findutils"
      find grep xargs)
    ("libbb"
      alloc_affinity appletlib ask_confirmation auto_string bb_cat bb_getgroups bb_pwd
      bb_qsort bb_strtonum c_escape common_bufsiz compare_string_array concat_path_file
      concat_subpath_file copy_file copyfd default_error_retval dump endofname executable
      fclose_nonstdin fflush_stdout_and_exit full_write get_last_path_component
      get_line_from_file getopt32 herror_msg human_readable inode_hash isdirectory isqrt
      last_char_is llist make_directory messages mode_string parse_config parse_mode
      perror_msg perror_nomsg_and_die poll_with_signals popcnt
      printable_string process_escape_sequence procps ptr_to_globals read read_printf
      recursive_action remove_file replace safe_gethostname safe_poll safe_strncpy safe_write
      signals single_argv skip_whitespace sysconf time u_signal_names verror_msg
      vfork_daemon_rexec wfopen wfopen_input xatonum xfunc_die xfuncs xfuncs_printf xgetcwd
      xgethostbyname xreadlink xrealloc_vector xregcomp)
    ("networking"
      hostname)
    ("procps"
      kill)
    ("shell"
      ash ash_ptr_hack math shell_common)
  ))

(let ((groups bb-sources) (objects ()) (compile-args ()))
  (while groups
    (let ((dir (car (car groups))) (files (cdr (car groups))))
      (while files
        (let ((name (symbol->string (car files))))
          (let ((obj (join-path bb-build (concat name ".o")))
                (input (join-path bb-build (concat name ".input.c")))
                (source (join-path (join-path bb-src dir) (concat name ".c"))))
            (write-file input (concat "#include \"autoconf.h\"\n#include \"" (concat source "\"\n")))
            (setq compile-args (cons input (cons obj compile-args)))
            (setq objects (cons obj objects))))
        (setq files (cdr files))))
    (setq groups (cdr groups)))
  (let ((jobs (or (getenv "BUILD_PARALLELISM") "1"))
        (args (append-lists '("-c" "-o" "--") (reverse-list compile-args))))
    (write-text (concat "BusyBox: compiling " (number-text (count objects))) 1)
    (write-text (concat " objects with up to " (concat jobs " workers\n")) 1)
    (setq args (append-lists (list jobs "2" "/bin/cc") (append-lists bb-flags args)))
    (let ((status (run-program "/bin/parallel-run" args)))
      (check (= status 0) (concat "parallel BusyBox compile exited with status " (number-text status)))))
  (command "/bin/cc" (append-lists '("-o" "/bin/busybox.new") (reverse-list objects))))
(publish "/bin/busybox.new" "/bin/busybox")

(defun bb-install-link (name)
  (let ((dest (join-path "/bin" name)))
    (let ((tmp (concat dest ".new")))
      (let ((result (unlink tmp)))
        (check (or (= result 0) (= result -2)) (concat "cannot replace " tmp)))
      (check (= (symlink "busybox" tmp) 0) (concat "cannot link " name))
      (publish tmp dest))))
(let ((xs bb-applets))
  (while xs (unless (string=? (car xs) "sh") (bb-install-link (car xs))) (setq xs (cdr xs))))
(bb-install-link "sh")
(make-dir "/out/bin")
(publish "/bin/busybox" "/out/bin/busybox")
(let ((xs bb-applets))
  (while xs
    (publish (join-path "/bin" (car xs)) (join-path "/out/bin" (car xs)))
    (setq xs (cdr xs))))
