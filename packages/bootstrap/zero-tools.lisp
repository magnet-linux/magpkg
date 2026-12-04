#!/bin/lisp
(load "/fetch/prelude.lisp")

(defun new-directory (dir)
  (check (= (mkdir dir 493) 0) (concat "cannot create " dir)))

(new-directory "/out/bin")
(new-directory "/out/zero")
(let ((dirs '("lib" "cc" "as" "ld" "ar")))
  (while dirs
    (new-directory (join-path "/out/zero" (car dirs)))
    (setq dirs (cdr dirs))))

(defun install-scripts (dir names)
  (while names
    (let ((file (concat (car names) ".lisp")))
      (write-file (join-path (join-path "/out/zero" dir) file)
                  (read-file (join-path "/fetch" file))))
    (setq names (cdr names))))
(install-scripts "lib" '("prelude" "archive" "elf" "binary"))
(install-scripts "as" '("as" "encode" "macros" "reader"))
(let ((tools '("cc" "as" "ar" "ld")))
  (while tools
    (let ((tool (car tools)))
      (unless (string=? tool "as") (install-scripts tool (list tool)))
      (let ((fd (open (join-path "/out/bin" tool) 577 493)))
        (check (not (signed< fd 0)) (concat "cannot install " tool))
        (write-text (concat "#!/bin/lisp\n(load \"/zero/" (concat tool (concat "/" (concat tool ".lisp\")\n")))) fd)
        (check (= (close fd) 0) "cannot close tool wrapper")))
    (setq tools (cdr tools))))
