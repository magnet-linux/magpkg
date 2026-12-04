#!/bin/lisp
(load "/fetch/build.lisp")
(make-dir "/src")
(check (= (symlink "/musl-1.2.5" "/src/musl-1.2.5") 0) "cannot stage musl source")

(define musl "/src/musl-1.2.5")
(define inc "/usr/include")
(make-dir "/lib")
(make-dir "/usr")
(make-dir inc)
(make-dir "/build/musl")
(make-dir "/build/musl/internal")

(defun install-headers (source dest)
  (make-dir dest)
  (let ((files (directory source)))
    (while files
      (when (ends-with (car files) ".h")
        (write-file (join-path dest (car files)) (read-file (join-path source (car files)))))
      (setq files (cdr files)))))

; Install public headers with x86-64 taking precedence over generic bits.
(install-headers (join-path musl "include") inc)
(let ((dirs '("arpa" "net" "netinet" "netpacket" "scsi" "sys")))
  (while dirs
    (install-headers (join-path (join-path musl "include") (car dirs)) (join-path inc (car dirs)))
    (setq dirs (cdr dirs))))
(install-headers (join-path musl "arch/generic/bits") (join-path inc "bits"))
(install-headers (join-path musl "arch/x86_64/bits") (join-path inc "bits"))

; Translate musl's alltypes.h.in and syscall.h.in as specified by tools/mkalltypes.sed
; and the two generated-header rules in its Makefile.
(define header-fd ())
(defun header-text (s) (write-text s header-fd))

(defun alltypes-line (line)
  (let ((end (string-length line)) (name ()) (kind ()) (body ()))
    (cond
      ((starts? line "TYPEDEF ")
        (let ((i (- end 1)))
          (while (not (= (string-ref line i) 32)) (setq i (- i 1)))
          (setq name (slice line (+ i 1) (- end 1))))
        (setq kind "typedef ") (setq body (slice line 8 end)))
      ((or (starts? line "STRUCT ") (starts? line "UNION "))
        (setq kind (if (starts? line "STRUCT ") "struct" "union"))
        (let ((i (+ (string-length kind) 1)) (j 0))
          (while (= (string-ref line i) 32) (setq i (+ i 1)))
          (setq j i)
          (while (not (= (string-ref line j) 32)) (setq j (+ j 1)))
          (setq name (concat kind (concat "_" (slice line i j))))
          (setq body (slice line i end)) (setq kind (concat kind " ")))))
    (if name
      (begin
        (header-text "#if defined(__NEED_") (header-text name)
        (header-text ") && !defined(__DEFINED_") (header-text name) (header-text ")\n")
        (header-text kind) (header-text body) (header-text "\n#define __DEFINED_") (header-text name)
        (header-text "\n#endif\n"))
      (begin (header-text line) (header-text "\n")))))

(defun header-lines (path syscalls)
  (let ((text (read-file (join-path musl path))) (i 0) (j 0))
    (when syscalls (header-text text))
    (while (signed< i (string-length text))
      (setq j i)
      (while (and (signed< j (string-length text)) (not (= (string-ref text j) 10))) (setq j (+ j 1)))
      (let ((line (slice text i j)))
        (if syscalls
          (when (starts? line "#define __NR_")
            (header-text "#define SYS_") (header-text (slice line 13 (string-length line))) (header-text "\n"))
          (alltypes-line line)))
      (setq i (+ j 1)))))

(defun open-header (name)
  (setq header-fd (open (join-path "/usr/include/bits" name) 577 420))
  (check (not (signed< header-fd 0)) (concat "cannot generate " name)))
(open-header "alltypes.h")
(header-lines "arch/x86_64/bits/alltypes.h.in" ())
(header-lines "include/alltypes.h.in" ())
(check (= (close header-fd) 0) "cannot close alltypes.h")
(open-header "syscall.h")
(header-lines "arch/x86_64/bits/syscall.h.in" t)
(check (= (close header-fd) 0) "cannot close syscall.h")
(write-file "/build/musl/internal/version.h" "#define VERSION \"1.2.5\"\n")

(define musl-flags
  '("-nostdinc" "-D_XOPEN_SOURCE=700"
    "-I/src/musl-1.2.5/arch/x86_64" "-I/src/musl-1.2.5/arch/generic"
    "-I/build/musl/internal" "-I/src/musl-1.2.5/src/include" "-I/src/musl-1.2.5/src/internal"
    "-I/usr/include"))
; Preserve the upstream member order separately from compiler completion order.
(define compile-args ())
(define members ())

(defun compile-member (dir file objdir)
  (let ((name (concat (slice file 0 (- (string-length file) 2)) ".o")))
    (let ((obj (join-path objdir name)))
      (setq compile-args (cons (join-path dir file) (cons obj compile-args)))
      (setq members (cons obj (cons name members))))))

(defun musl-arch-source (file)
  (or (ends-with file ".c") (ends-with file ".s") (ends-with file ".S")))

; Walk in upstream object order. Some musl members export weak and strong
; definitions of the same name, so their relative archive order matters.
(defun build-musl-directory (dir objdir)
  (let ((arch (join-path dir "x86_64")) (files (directory dir)) (overrides ()))
    (make-dir objdir)
    (let ((xs (directory arch)))
      (while xs
        (let ((f (car xs)))
          (when (musl-arch-source f)
            (setq overrides (cons (string->symbol (slice f 0 (- (string-length f) 2))) overrides))))
        (setq xs (cdr xs))))
    (while files
      (let ((f (car files)))
        (cond
          ((string=? f "x86_64")
            (let ((xs (directory arch)))
              (while xs
                (when (musl-arch-source (car xs)) (compile-member arch (car xs) objdir))
                (setq xs (cdr xs)))))
          ((string=? f "mallocng") (build-musl-directory (join-path dir f) (join-path objdir f)))
          ((and (ends-with f ".c") (not (member (string->symbol (slice f 0 (- (string-length f) 2))) overrides)))
            (compile-member dir f objdir))))
      (setq files (cdr files)))))

(let ((dirs (directory (join-path musl "src"))))
  (while dirs
    (let ((name (car dirs)))
      ; The private build tools use neither POSIX AIO, message queues, SysV IPC
      ; nor password hashing. libstdc++ configure probes do need complex math.
      (unless (member (string->symbol name) '(aio mq ipc crypt))
        (build-musl-directory (join-path (join-path musl "src") name) (join-path "/build/musl" name))))
    (setq dirs (cdr dirs))))
(let ((jobs (or (getenv "BUILD_PARALLELISM") "1")))
  (write-text (concat "musl: compiling " (number-text (/ (count compile-args) 2))) 1)
  (write-text (concat " objects with up to " (concat jobs " workers\n")) 1)
  (let ((args (append-lists '("-c" "-o" "--") (reverse-list compile-args))))
    (setq args (append-lists (list jobs "2" "/bin/cc") (append-lists musl-flags args)))
    (let ((status (run-program "/bin/parallel-run" args)))
      (check (= status 0) (concat "parallel musl compile exited with status " (number-text status))))))
(command "/bin/ar" (cons "--named" (cons "/lib/libc.a.new" (reverse-list members))))
(publish "/lib/libc.a.new" "/lib/libc.a")

(build-object (join-path musl "crt/crt1.c") "/lib/crt1.o.new" (cons "-DCRT" musl-flags))
(build-object (join-path musl "crt/x86_64/crti.s") "/lib/crti.o.new" ())
(build-object (join-path musl "crt/x86_64/crtn.s") "/lib/crtn.o.new" ())
(publish "/lib/crt1.o.new" "/lib/crt1.o")
(publish "/lib/crti.o.new" "/lib/crti.o")
(publish "/lib/crtn.o.new" "/lib/crtn.o")

; musl supplies these compatibility libraries through libc.
(let ((names '("m" "rt" "pthread" "crypt" "util" "xnet" "resolv" "dl")))
  (while names (write-file (concat "/lib/lib" (concat (car names) ".a")) "!<arch>\n")
    (setq names (cdr names))))

(publish "/lib" "/out/lib")
(publish "/usr" "/out/usr")
(make-dir "/out/usr/share")
(make-dir "/out/usr/share/licenses")
(make-dir "/out/usr/share/licenses/musl")
(write-file "/out/usr/share/licenses/musl/COPYRIGHT" (read-file "/musl-1.2.5/COPYRIGHT"))
