# Freestanding Linux x86-64 Zero Lisp. eval and the reader save their callers'
# persistent registers (rbx, rbp, r12-r15). Primitive and special-form handlers
# share the eval frame and may use those registers as scratch, except r13.
# Values: symbols are offsets into symtab (stride 32); integers normally use
# (signed word << 1) | 1. Tagged pointers end in 2 (cons), 4 (string), or
# 6 (full-width integer). Static arenas reserve virtual address space only.
.text
.globl _start
_start:
 mov %rsp,stacktop
 mov (%rsp),%r12
 lea 16(%rsp,%r12,8),%rax
 mov %rax,environ
 mov $symnames,%rbx
init_names:
 cmpb $0,(%rbx)
 je init_done
 mov %rbx,%rdi
 call strlen
 mov %rax,%rsi
 call intern
 lea 1(%rbx,%rsi),%rbx
 jmp init_names
init_done:
 mov symnext,%rax
 mov symtab,%rcx
 mov %rcx,symtab(%rax)
 mov symtab+32,%rcx
 mov %rcx,symtab+32(%rax)
 addq $64,symnext
 cmp $1,%r12
 je stdin_mode
 # Start with one million slots. Grow only when a collection retains over 75%.
 movq $cells+16777216,celllimit
 xor %ebx,%ebx
argv_loop:
 dec %r12
 cmp $1,%r12
 je argv_done
 mov 8(%rsp,%r12,8),%rdi
 call cstring
 mov %rax,%rdi
 mov %rbx,%rsi
 call cons
 mov %rax,%rbx
 jmp argv_loop
argv_done:
 mov %rbx,symtab+ARGV+8
 movl $1,symtab+ARGV+24
 mov 16(%rsp),%rdi
 call runfile
 jmp done
stdin_mode:
 movq $256,maxdepth
 mov $inputbuf,%rbx
stdin_loop:
 xor %eax,%eax
 xor %edi,%edi
 mov %rbx,%rsi
 mov $inputend,%edx
 sub %rbx,%rdx
 syscall
 cmp $-4,%rax
 je stdin_loop
 test %rax,%rax
 js fail
 jz stdin_done
 add %rax,%rbx
 cmp $inputend,%rbx
 jb stdin_loop
 jmp fail
stdin_done:
 mov $inputbuf,%rdi
 mov %rbx,%rsi
 call runsource
done:
 xor %edi,%edi
exit_status:
 mov $60,%eax
 syscall
# Named errors print the offending symbol or path before their explanation.
unbound:
 mov symtab(%rdi),%rdi
 add $4,%rdi
 mov $unbound_msg,%esi
 jmp fail_name
undefined:
 mov symtab(%rbp),%rdi
 add $4,%rdi
 mov $undefined_msg,%esi
 jmp fail_name
cannot_open:
 mov $open_msg,%esi
fail_name:
 push %rsi
 mov %rdi,%rsi
 call strlen
 mov %rax,%rdx
 mov $2,%edi
 mov $1,%eax
 syscall
 pop %rdi
 jmp fail_text
bad_integer:
 mov $integer_msg,%edi
 jmp fail_text
bad_string:
 mov $string_msg,%edi
 jmp fail_text
bad_pair:
 mov $pair_msg,%edi
 jmp fail_text
bad_arity:
 mov $arity_msg,%edi
 jmp fail_text
zero_divisor:
 mov $division_msg,%edi
 jmp fail_text
fail:
 mov $error_msg,%edi
fail_text:
 call strlen
 mov %rdi,%rsi
 mov %rax,%rdx
 mov $2,%edi
 mov $1,%eax
 syscall
 mov $1,%edi
 jmp exit_status

# Text is immutable and NUL terminated, even when it contains embedded NULs.
strlen:
 xor %eax,%eax
strlen_loop:
 cmpb $0,(%rdi,%rax)
 je strlen_done
 inc %rax
 jmp strlen_loop
strlen_done:
 ret
strspace:
 mov textnext,%rax
 lea 16(%rsi,%rax),%rcx
 and $-8,%rcx
 cmp $textend,%rcx
 ja fail
 mov %rcx,textnext
 mov %rsi,(%rax)
 add $4,%rax
 ret
cstring:
 call strlen
 mov %rax,%rsi
mkstr:
 push %rsi
 call strspace
 mov %rsi,%rcx
 mov %rdi,%rsi
 lea 4(%rax),%rdi
 rep movsb
 pop %rsi
 ret

# symtab record: spelling, global value, function, defined flag, hash link.
intern:
 xor %eax,%eax
 xor %ecx,%ecx
intern_hash:
 cmp %rsi,%rcx
 je intern_bucket
 imul $31,%eax,%eax
 movzbl (%rdi,%rcx),%edx
 add %edx,%eax
 inc %rcx
 jmp intern_hash
intern_bucket:
 and $65535,%eax
 lea buckets(,%rax,4),%r8
 mov (%r8),%edx
intern_chain:
 test %edx,%edx
 jz intern_new
 lea -1(%rdx),%eax
 mov symtab(%rax),%r9
 cmp -4(%r9),%rsi
 jne intern_next
 xor %ecx,%ecx
intern_cmp:
 cmp %rsi,%rcx
 je intern_found
 mov (%rdi,%rcx),%dl
 cmp 4(%r9,%rcx),%dl
 jne intern_next
 inc %rcx
 jmp intern_cmp
intern_next:
 mov symtab+28(%rax),%edx
 jmp intern_chain
intern_found:
 ret
intern_new:
 call mkstr
 mov symnext,%rdx
 cmp $16777216,%rdx
 jae fail
 addq $32,symnext
 mov %rax,symtab(%rdx)
 mov (%r8),%eax
 mov %eax,symtab+28(%rdx)
 lea 1(%rdx),%eax
 mov %eax,(%r8)
 mov %rdx,%rax
 ret

integer:
 lea 1(%rax,%rax),%rcx
 mov %rcx,%rdx
 sar $1,%rdx
 cmp %rax,%rdx
 jne wide_int
 mov %rcx,%rax
 ret
wide_int:
 push %rax
 call cell
 pop %rcx
 mov %rax,%rdx
 sub $cells,%rdx
 shr $4,%rdx
 movb $6,kinds(%rdx)
 mov %rcx,(%rax)
 add $6,%rax
 ret
number:
 test $1,%al
 jz wide_number
 sar $1,%rax
 ret
wide_number:
 mov %eax,%ecx
 and $7,%ecx
 cmp $6,%ecx
 jne bad_integer
 mov -6(%rax),%rax
 ret
cons:
 call cell
 mov %rax,%rdx
 sub $cells,%rdx
 shr $4,%rdx
 movb $2,kinds(%rdx)
 mov %rdi,(%rax)
 mov %rsi,8(%rax)
 add $2,%rax
 ret

# Nonmoving collection. Roots are typed values in bindings, symbol records,
# and conservatively checked words in the active machine stack and registers.
cell:
 mov freelist,%rax
 test %rax,%rax
 jnz cell_reuse
 mov bump,%rax
 cmp celllimit,%rax
 jae cell_gc
 addq $16,bump
 ret
cell_reuse:
 mov (%rax),%rcx
 mov %rcx,freelist
 ret
cell_gc:
 push %rdi
 push %rsi
 push %rbx
 push %rbp
 push %r12
 push %r13
 push %r14
 push %r15
 mov %rsp,%rbx
gc_stack:
 cmp stacktop,%rbx
 jae gc_symbols
 mov (%rbx),%rax
 call mark
 add $8,%rbx
 jmp gc_stack
gc_symbols:
 xor %ebx,%ebx
gc_symloop:
 cmp symnext,%rbx
 je gc_bindings
 mov symtab+8(%rbx),%rax
 call mark
 mov symtab+16(%rbx),%rax
 call mark
 add $32,%rbx
 jmp gc_symloop
gc_bindings:
 mov $bindings,%ebx
gc_bindloop:
 cmp bindtop,%rbx
 je gc_trace
 mov 8(%rbx),%rax
 call mark
 add $16,%rbx
 jmp gc_bindloop
gc_trace:
 mov pendingtop,%rcx
 cmp $pending,%rcx
 je gc_sweep
 sub $8,%rcx
 mov %rcx,pendingtop
 mov (%rcx),%rbx
 mov -2(%rbx),%rax
 call mark
 mov 6(%rbx),%rax
 call mark
 jmp gc_trace
gc_sweep:
 mov bump,%rbx
 sub $cells,%rbx
 shr $4,%rbx
 xor %ecx,%ecx
 xor %edi,%edi
gc_slot:
 dec %rbx
 js gc_finish
 cmpb $0,marks(%rbx)
 je gc_free
 movb $0,marks(%rbx)
 jmp gc_slot
gc_free:
 movb $0,kinds(%rbx)
 mov %rbx,%rax
 shl $4,%rax
 add $cells,%rax
 mov %rcx,(%rax)
 mov %rax,%rcx
 inc %rdi
 jmp gc_slot
gc_finish:
 mov %rcx,freelist
 cmpq $0,filepath
 jne gc_capacity
 test %rcx,%rcx
 jz fail
 jmp gc_return
gc_capacity:
 mov celllimit,%rax
 sub $cells,%rax
 mov %rax,%rdx
 shr $6,%rdx
 cmp %rdx,%rdi
 jae gc_return
 add %rax,%rax
 add $cells,%rax
 cmp $cellsend,%rax
 jbe gc_grow
 test %rdi,%rdi
 jz fail
 jmp gc_return
gc_grow:
 mov %rax,celllimit
gc_return:
 pop %r15
 pop %r14
 pop %r13
 pop %r12
 pop %rbp
 pop %rbx
 pop %rsi
 pop %rdi
 jmp cell
mark:
 mov %eax,%ecx
 and $15,%ecx
 cmp $2,%ecx
 je mark_address
 cmp $6,%ecx
 jne mark_ret
mark_address:
 cmp $cells,%rax
 jb mark_ret
 cmp bump,%rax
 jae mark_ret
 mov %rax,%rdx
 sub $cells,%rdx
 shr $4,%rdx
 cmp kinds(%rdx),%cl
 jne mark_ret
 cmpb $0,marks(%rdx)
 jne mark_ret
 movb $1,marks(%rdx)
 cmp $2,%ecx
 jne mark_ret
 mov pendingtop,%rcx
 mov %rax,(%rcx)
 addq $8,pendingtop
mark_ret:
 ret

# Reader. r15 is the next byte, r14 is one past the input.
peek:
 cmp %r14,%r15
 jae peek_eof
 movzbl (%r15),%eax
 cmp $59,%al
 je peek_comment
 cmp $32,%al
 je peek_space
 cmp $9,%al
 jb fail
 cmp $13,%al
 jbe peek_space
 cmp $33,%al
 jb fail
 cmp $126,%al
 ja fail
 ret
peek_comment:
 inc %r15
 cmp %r14,%r15
 jae peek_eof
 cmpb $10,(%r15)
 jne peek_comment
peek_space:
 inc %r15
 jmp peek
peek_eof:
 xor %eax,%eax
 ret
token_end:
 cmp %r14,%r15
 jae token_done
 movzbl (%r15),%eax
 cmp $32,%al
 jbe token_done
 cmp $126,%al
 ja fail
 cmp $34,%al
 je token_done
 cmp $39,%al
 je token_done
 cmp $40,%al
 je token_done
 cmp $41,%al
 je token_done
 cmp $59,%al
 je token_done
 inc %r15
 jmp token_end
token_done:
 ret
readform:
 incq depth
 mov depth,%rax
 cmp maxdepth,%rax
 ja fail
 push %rbx
 push %rbp
 call peek
 test %eax,%eax
 jz fail
 mov %r15,%rbx
 inc %r15
 cmp $41,%al
 je fail
 cmp $40,%al
 je reader_list
 cmp $39,%al
 je reader_quote
 cmp $34,%al
 je reader_string
 cmp $35,%al
 jne reader_token
 cmp %r14,%r15
 jae reader_token
 cmpb $92,(%r15)
 je reader_char
reader_token:
 call token_end
 xor %ebp,%ebp
 cmpq $0,filepath
 je reader_digits
 cmpb $45,(%rbx)
 jne reader_digits
 lea 1(%rbx),%rax
 cmp %r15,%rax
 jae reader_symbol
 movzbl (%rax),%ecx
 sub $48,%ecx
 cmp $9,%ecx
 ja reader_symbol
 inc %rbx
 inc %ebp
reader_digits:
 movzbl (%rbx),%ecx
 sub $48,%ecx
 cmp $9,%ecx
 ja reader_symbol
 xor %eax,%eax
 mov $10,%edi
reader_digit:
 mul %rdi
 test %rdx,%rdx
 jnz fail
 movzbl (%rbx),%ecx
 sub $48,%ecx
 cmp $9,%ecx
 ja fail
 add %rcx,%rax
 jc fail
 inc %rbx
 cmp %r15,%rbx
 jb reader_digit
 test %ebp,%ebp
 jz reader_integer
 neg %rax
reader_integer:
 call integer
 jmp reader_ret
reader_symbol:
 mov %r15,%rsi
 sub %rbx,%rsi
 mov %rbx,%rdi
 call intern
 jmp reader_ret
reader_char:
 inc %r15
 cmp %r14,%r15
 jae fail
 mov %r15,%rbx
 call token_end
 cmp %rbx,%r15
 jne reader_charlen
 inc %r15
reader_charlen:
 mov %r15,%rsi
 sub %rbx,%rsi
 cmp $1,%rsi
 jne reader_named
 movzbl (%rbx),%eax
 jmp reader_integer
reader_named:
 mov $charnames,%rdi
 mov $charcodes,%ebp
reader_name:
 cmpb $0,(%rdi)
 je fail
 call strlen
 cmp %rsi,%rax
 jne reader_nextname
 xor %ecx,%ecx
reader_namecmp:
 cmp %rax,%rcx
 je reader_namehit
 mov (%rdi,%rcx),%dl
 cmp (%rbx,%rcx),%dl
 jne reader_nextname
 inc %rcx
 jmp reader_namecmp
reader_nextname:
 lea 1(%rdi,%rax),%rdi
 inc %rbp
 jmp reader_name
reader_namehit:
 movzbl (%rbp),%eax
 jmp reader_integer
reader_string:
 mov %r15,%rbx
 xor %esi,%esi
reader_strlen:
 cmp %r14,%r15
 jae fail
 mov (%r15),%al
 inc %r15
 cmp $34,%al
 je reader_stralloc
 cmp $92,%al
 jne reader_strcount
 inc %r15
reader_strcount:
 inc %rsi
 jmp reader_strlen
reader_stralloc:
 call strspace
 lea 4(%rax),%rdi
reader_decode:
 test %rsi,%rsi
 jz reader_ret
 mov (%rbx),%cl
 inc %rbx
 cmp $92,%cl
 jne reader_store
 mov (%rbx),%cl
 inc %rbx
 cmp $92,%cl
 je reader_store
 cmp $34,%cl
 je reader_store
 cmp $110,%cl
 jne reader_cr
 mov $10,%cl
 jmp reader_store
reader_cr:
 cmp $114,%cl
 jne reader_tab
 mov $13,%cl
 jmp reader_store
reader_tab:
 cmp $116,%cl
 jne fail
 mov $9,%cl
reader_store:
 mov %cl,(%rdi)
 inc %rdi
 dec %rsi
 jmp reader_decode
reader_quote:
 call readform
 mov %rax,%rdi
 xor %esi,%esi
 call cons
 mov %rax,%rsi
 mov $QUOTE,%edi
 call cons
 jmp reader_ret
reader_list:
 xor %ebx,%ebx
 xor %ebp,%ebp
reader_item:
 call peek
 cmp $41,%al
 je reader_close
 call readform
 cmp $DOT,%rax
 jne reader_append
 cmpq $0,filepath
 je reader_append
 test %rbp,%rbp
 jz fail
 call readform
 mov %rax,6(%rbp)
 call peek
 cmp $41,%al
 jne fail
 jmp reader_close
reader_append:
 mov %rax,%rdi
 xor %esi,%esi
 call cons
 test %rbp,%rbp
 jz reader_first
 mov %rax,6(%rbp)
 jmp reader_tail
reader_first:
 mov %rax,%rbx
reader_tail:
 mov %rax,%rbp
 jmp reader_item
reader_close:
 inc %r15
 mov %rbx,%rax
reader_ret:
 pop %rbp
 pop %rbx
 decq depth
 ret

# Operator dispatch. rbx traverses forms, rbp names the operator.
# Arguments are evaluated left-to-right and rooted on the machine stack.
.macro take list,dst
 mov \list,%rax
 and $7,%eax
 cmp $2,%eax
 jne bad_pair
 mov -2(\list),\dst
 mov 6(\list),\list
.endm
.macro noextra
 test %rbx,%rbx
 jnz fail
.endm
.macro nextval
 take %rbx,%rdi
 call eval
.endm
eval:
 mov %edi,%eax
 and $7,%eax
 cmp $2,%al
 je eval_call
 test %al,%al
 jnz eval_literal
 cmp $32,%rdi
 jbe eval_literal
 call variable
 mov (%rax),%rax
 ret
eval_literal:
 mov %rdi,%rax
 ret
eval_call:
 incq depth
 mov depth,%rax
 cmp maxdepth,%rax
 ja fail
 mov -2(%rdi),%rax
 cmp $CAR,%rax
 je eval_fast_car
 cmp $CDR,%rax
 je eval_fast_cdr
 cmp $QUOTE,%rax
 je eval_fast_quote
eval_generic:
 push %rbp
 push %rbx
 push %r12
 push %r13
 push %r14
 push %r15
 mov %rsp,%r13
 mov -2(%rdi),%rbp
 mov 6(%rdi),%rbx
 test $31,%bpl
 jnz fail
 cmp symnext,%rbp
 jae fail
 cmp $ARGV,%rbp
 ja eval_args
 mov %rbp,%rax
 shr $2,%rax
 cmpb $0,operators+6(%rax)
 je eval_args
 mov operators(%rax),%eax
 jmp eval_jump
eval_args:
 xor %r12d,%r12d
eval_arg:
 test %rbx,%rbx
 jz eval_apply
 nextval
 push %rax
 inc %r12
 cmp $16384,%r12
 ja fail
 jmp eval_arg
eval_apply:
 # First argument is at -8(r13), second at -16, etc.
 mov symtab+16(%rbp),%rbx
 test %rbx,%rbx
 jnz user_apply
 cmp $ARGV,%rbp
 ja undefined
 mov %rbp,%rdx
 shr $2,%rdx
 movzbl operators+4(%rdx),%eax
 cmp %rax,%r12
 jb bad_arity
 movzbl operators+5(%rdx),%eax
 cmp $255,%eax
 je eval_dispatch
 cmp %rax,%r12
 ja bad_arity
eval_dispatch:
 mov -8(%r13),%rdi
 mov -16(%r13),%rsi
 mov operators(%rdx),%eax
eval_jump:
 call *%rax
eval_return:
 mov %r13,%rsp
 pop %r15
 pop %r14
 pop %r13
 pop %r12
 pop %rbx
 pop %rbp
 decq depth
 ret
# These primitives cannot be rebound. Preserve normal argument evaluation,
# including side effects on malformed calls, by using this path only for arity one.
.macro unary_operand fallback
 mov 6(%rdi),%rcx
 mov %ecx,%edx
 and $7,%edx
 cmp $2,%edx
 jne \fallback
 cmpq $0,6(%rcx)
 jne \fallback
 mov -2(%rcx),%rdi
.endm
eval_fast_car:
 unary_operand eval_generic
 call eval
 mov %eax,%edx
 and $7,%edx
 cmp $2,%edx
 jne bad_pair
 mov -2(%rax),%rax
 jmp eval_fast_done
eval_fast_cdr:
 unary_operand eval_generic
 call eval
 mov %eax,%edx
 and $7,%edx
 cmp $2,%edx
 jne bad_pair
 mov 6(%rax),%rax
 jmp eval_fast_done
eval_fast_quote:
 unary_operand fail
 mov %rdi,%rax
eval_fast_done:
 decq depth
 ret
user_apply:
 take %rbx,%r14
 mov bindtop,%r15
 xor %ecx,%ecx
user_param:
 mov %r14d,%eax
 and $7,%eax
 cmp $2,%eax
 jne user_rest
 cmp %r12,%rcx
 jae fail
 take %r14,%rdi
 mov %rcx,%rdx
 neg %rdx
 mov -8(%r13,%rdx,8),%rsi
 call bind
 inc %rcx
 jmp user_param
user_rest:
 test %r14,%r14
 jnz user_restlist
 cmp %r12,%rcx
 jne fail
 jmp user_body
user_restlist:
 call arglist
 mov %rax,%rsi
 mov %r14,%rdi
 call bind
user_body:
 pushq framebase
 mov %r15,framebase
 mov %rbx,%rdi
 call sequence
 popq framebase
 mov %r15,bindtop
 jmp eval_return
arglist:
 # Build argument suffix starting at index rcx.
 push %rbx
 push %rbp
 mov %r12,%rbx
 mov %rcx,%rbp
 xor %esi,%esi
arglist_loop:
 cmp %rbp,%rbx
 je arglist_done
 mov %rbx,%rax
 neg %rax
 mov (%r13,%rax,8),%rdi
 call cons
 mov %rax,%rsi
 dec %rbx
 jmp arglist_loop
arglist_done:
 mov %rsi,%rax
 pop %rbp
 pop %rbx
 ret
bind:
 test $31,%dil
 jnz fail
 cmp $32,%rdi
 jbe fail
 mov bindtop,%rax
 cmp $bindend,%rax
 jae fail
 mov %rdi,(%rax)
 mov %rsi,8(%rax)
 addq $16,bindtop
 ret
variable:
 mov bindtop,%rax
variable_loop:
 cmp framebase,%rax
 jbe variable_global
 sub $16,%rax
 cmp (%rax),%rdi
 jne variable_loop
 add $8,%rax
 ret
variable_global:
 cmpl $0,symtab+24(%rdi)
 je unbound
 lea symtab+8(%rdi),%rax
 ret
sequence:
 push %rbx
 mov %rdi,%rbx
 xor %eax,%eax
seq_loop:
 test %rbx,%rbx
 jz seq_done
 nextval
 jmp seq_loop
seq_done:
 pop %rbx
 ret
sp_quote:
 take %rbx,%rdi
 noextra
 mov %rdi,%rax
 ret
sp_begin:
 mov %rbx,%rdi
 jmp sequence
sp_set:
 take %rbx,%r12
 test $31,%r12b
 jnz fail
 cmp $32,%r12
 jbe fail
 nextval
 noextra
 cmp $DEFINE,%rbp
 jne sp_setq
 mov %rax,symtab+8(%r12)
 movl $1,symtab+24(%r12)
 ret
sp_setq:
 mov %rax,%rsi
 mov %r12,%rdi
 call variable
 mov %rsi,(%rax)
 mov %rsi,%rax
 ret
sp_if:
 nextval
 mov %rax,%r12
 cmp $IF,%rbp
 jne sp_when
 take %rbx,%rdi
 cmpq $0,filepath
 jne sp_branch
 test %rbx,%rbx
 jz fail
 mov %ebx,%edx
 and $7,%edx
 cmp $2,%edx
 jne fail
 cmpq $0,6(%rbx)
 jne fail
sp_branch:
 test %r12,%r12
 jnz eval
 jmp sp_begin
sp_when:
 test %r12,%r12
 jz sp_false
 cmp $WHEN,%rbp
 je sp_begin
 jmp return_nil
sp_false:
 cmp $UNLESS,%rbp
 je sp_begin
return_nil:
 xor %eax,%eax
 ret
sp_bool:
 xor %eax,%eax
 cmp $AND_OP,%rbp
 jne sp_bool_loop
 mov $32,%eax
sp_bool_loop:
 test %rbx,%rbx
 jz sp_bool_ret
 nextval
 test %rax,%rax
 jz sp_bool_nil
 cmp $OR_OP,%rbp
 jne sp_bool_loop
 ret
sp_bool_nil:
 cmp $AND_OP,%rbp
 jne sp_bool_loop
sp_bool_ret:
 ret
sp_while:
 take %rbx,%r12
sp_while_loop:
 mov %r12,%rdi
 call eval
 test %rax,%rax
 jz return_nil
 mov %rbx,%rdi
 call sequence
 jmp sp_while_loop
sp_cond:
 cmp $CASE_OP,%rbp
 jne sp_clause
 nextval
 mov %rax,%r12
sp_clause:
 test %rbx,%rbx
 jz return_nil
 take %rbx,%r14
 take %r14,%r15
 cmp $ELSE_OP,%r15
 je sp_else
 cmp $CASE_OP,%rbp
 je sp_choices
 mov %r15,%rdi
 call eval
 test %rax,%rax
 jnz sp_hit
 jmp sp_clause
sp_choices:
 test %r15,%r15
 jz sp_clause
 take %r15,%rdi
 mov %r12,%rsi
 call prim_eq
 test %rax,%rax
 jz sp_choices
 jmp sp_hit
sp_else:
 mov $32,%eax
sp_hit:
 test %r14,%r14
 jz sp_hit_ret
 mov %r14,%rdi
 jmp sequence
sp_hit_ret:
 ret
sp_let:
 take %rbx,%r14
 mov bindtop,%r15
 mov %rsp,%rbp
sp_decl:
 test %r14,%r14
 jz sp_bind
 take %r14,%r12
 take %r12,%rdi
 push %rdi
 take %r12,%rdi
 test %r12,%r12
 jnz fail
 call eval
 push %rax
 jmp sp_decl
sp_bind:
 mov %rbp,%rcx
sp_bind_loop:
 cmp %rsp,%rcx
 je sp_letbody
 sub $16,%rcx
 mov 8(%rcx),%rdi
 mov (%rcx),%rsi
 call bind
 jmp sp_bind_loop
sp_letbody:
 mov %rbx,%rdi
 call sequence
 mov %r15,bindtop
 mov %rbp,%rsp
 ret
sp_def:
 take %rbx,%r12
 test $31,%r12b
 jnz fail
 cmp $DEFALIAS,%r12
 jbe fail
 cmp $DEFALIAS,%rbp
 je sp_alias
 mov %rbx,%r14
 take %rbx,%r15
 test %rbx,%rbx
 jz fail
sp_validate:
 mov %r15d,%eax
 and $7,%eax
 cmp $2,%eax
 jne sp_restparam
 take %r15,%rdi
 call paramcheck
 mov %r15,%rdx
sp_dup:
 cmp %rdx,%rdi
 je fail
 mov %edx,%eax
 and $7,%eax
 cmp $2,%eax
 jne sp_validate
 cmp -2(%rdx),%rdi
 je fail
 mov 6(%rdx),%rdx
 jmp sp_dup
sp_restparam:
 test %r15,%r15
 jz sp_deffinish
 cmpq $0,filepath
 je fail
 mov %r15,%rdi
 call paramcheck
sp_deffinish:
 mov %r14,symtab+16(%r12)
 jmp return_nil
paramcheck:
 test $31,%dil
 jnz fail
 cmp $32,%rdi
 jbe fail
 ret
sp_alias:
 take %rbx,%rdi
 noextra
 test $31,%dil
 jnz fail
 mov symtab+16(%rdi),%rax
 test %rax,%rax
 jz fail
 mov %rax,symtab+16(%r12)
 mov %r12,%rax
 ret

prim_car:
 take %rdi,%rsi
 mov %rsi,%rax
 ret
prim_cdr:
 take %rdi,%rsi
 mov %rdi,%rax
 ret
prim_setpair:
 mov %edi,%eax
 and $7,%eax
 cmp $2,%eax
 jne fail
 cmp $SETCAR,%rbp
 jne prim_setcdr
 mov %rsi,-2(%rdi)
 jmp eval_literal
prim_setcdr:
 mov %rsi,6(%rdi)
 jmp eval_literal
prim_atom:
 and $7,%edi
 cmp $2,%edi
 setne %al
 jmp boolean
prim_not:
 test %rdi,%rdi
 sete %al
 jmp boolean
prim_intp:
 test $1,%dil
 jnz return_true
 and $7,%edi
 cmp $6,%edi
 sete %al
 jmp boolean
prim_symp:
 cmp $32,%rdi
 jbe return_nil
 test $31,%dil
 sete %al
 jmp boolean
prim_strp:
 and $7,%edi
 cmp $4,%edi
 sete %al
 jmp boolean
boolean:
 movzbl %al,%eax
 shl $5,%eax
 ret
return_true:
 mov $32,%eax
 ret
prim_eq:
 cmp %rdi,%rsi
 je return_true
 # Each word has exactly one encoding class. Only boxed words need comparison.
 mov %edi,%eax
 and $7,%eax
 cmp $6,%eax
 jne return_nil
 mov %esi,%eax
 and $7,%eax
 cmp $6,%eax
 jne return_nil
 mov -6(%rdi),%rax
 cmp -6(%rsi),%rax
 sete %al
 jmp boolean
prim_fold:
 mov %rdi,%rax
 call number
 mov %rax,%rbx
 mov $-2,%r14
 neg %r12
prim_fold_loop:
 cmp %r12,%r14
 jl prim_fold_done
 mov (%r13,%r14,8),%rax
 call number
 cmp $ADD,%rbp
 jne prim_product
 add %rax,%rbx
 jmp prim_fold_next
prim_product:
 imul %rax,%rbx
prim_fold_next:
 dec %r14
 jmp prim_fold_loop
prim_fold_done:
 mov %rbx,%rax
 jmp integer
prim_math:
 mov %rdi,%rax
 call number
 mov %rax,%rdi
 cmp $1,%r12
 jne prim_binary
 neg %rax
 jmp integer
prim_binary:
 mov %rsi,%rax
 call number
 mov %rax,%rsi
 mov %rdi,%rax
 cmp $SUB,%rbp
 je math_sub
 cmp $LT,%rbp
 je math_lt
 cmp $SLT,%rbp
 je math_slt
 cmp $NUMEQ,%rbp
 je math_eq
 cmp $BAND,%rbp
 je math_and
 cmp $BOR,%rbp
 je math_or
 cmp $BXOR,%rbp
 je math_xor
 cmp $SHIFT,%rbp
 je math_shift
 test %rsi,%rsi
 jz zero_divisor
 cmp $SDIV,%rbp
 je math_signed
 cmp $SMOD,%rbp
 je math_signed
 xor %edx,%edx
 div %rsi
 cmp $MOD,%rbp
 je math_rem
 jmp integer
math_signed:
 cmp $-1,%rsi
 jne math_idiv
 neg %rax
 xor %edx,%edx
 jmp math_quotient
math_idiv:
 cqo
 idiv %rsi
math_quotient:
 cmp $SMOD,%rbp
 jne integer
math_rem:
 mov %rdx,%rax
 jmp integer
math_sub:
 sub %rsi,%rax
 jmp integer
math_lt:
 cmp %rsi,%rax
 setb %al
 jmp boolean
math_slt:
 cmp %rsi,%rax
 setl %al
 jmp boolean
math_eq:
 cmp %rsi,%rax
 sete %al
 jmp boolean
math_and:
 and %rsi,%rax
 jmp integer
math_or:
 or %rsi,%rax
 jmp integer
math_xor:
 xor %rsi,%rax
 jmp integer
math_shift:
 mov %rsi,%rcx
 cmp $64,%rcx
 jb math_left
 neg %rcx
 cmp $64,%rcx
 jae fail
 sar %cl,%rax
 jmp integer
math_left:
 shl %cl,%rax
 jmp integer
prim_list:
 xor %ecx,%ecx
 jmp arglist
strcheck:
 mov %edi,%eax
 and $7,%eax
 cmp $4,%eax
 jne bad_string
 ret
pathcheck:
 call strcheck
 add $4,%rdi
 call strlen
 cmp -8(%rdi),%rax
 jne fail
 ret
prim_strlen:
 call strcheck
 mov -4(%rdi),%rax
 jmp integer
prim_strref:
 call strcheck
 mov %rsi,%rax
 call number
 cmp -4(%rdi),%rax
 jae fail
 movzbl 4(%rdi,%rax),%eax
 jmp integer
prim_symstr:
 test $31,%dil
 jnz fail
 mov symtab(%rdi),%rax
 ret
prim_strsym:
 call strcheck
 mov -4(%rdi),%rsi
 add $4,%rdi
 call intern
 cmp $32,%rax
 ja prim_strsym_done
 add $LITERAL_NIL,%rax
prim_strsym_done:
 ret
prim_gensym:
 mov $gensym_text,%edi
 call cstring
 mov symnext,%rdx
 cmp $16777216,%rdx
 jae fail
 addq $32,symnext
 mov %rax,symtab(%rdx)
 mov %rdx,%rax
 ret
prim_liststr:
 mov %rdi,%rbx
 xor %esi,%esi
prim_listlen:
 test %rdi,%rdi
 jz prim_listalloc
 take %rdi,%rdx
 inc %rsi
 jmp prim_listlen
prim_listalloc:
 call strspace
 mov %rax,%r12
 lea 4(%rax),%rsi
prim_listbyte:
 test %rbx,%rbx
 jz prim_listdone
 take %rbx,%rdi
 mov %rdi,%rax
 call number
 cmp $255,%rax
 ja fail
 mov %al,(%rsi)
 inc %rsi
 jmp prim_listbyte
prim_listdone:
 mov %r12,%rax
 ret
prim_range:
 call strcheck
 mov %rdi,%rbx
 mov %rsi,%rax
 call number
 mov %rax,%r14
 mov -24(%r13),%rax
 call number
 cmp %rax,%r14
 ja fail
 cmp -4(%rbx),%rax
 ja fail
 mov %rax,%r12
 sub %r14,%r12
 lea 4(%rbx,%r14),%rbx
 cmp $SUBSTR,%rbp
 jne prim_buffer
 mov %rbx,%rdi
 mov %r12,%rsi
 jmp mkstr
prim_buffer:
 mov -32(%r13),%rax
 call number
 mov %rax,%rdi
 mov %r12,%rdx
 mov %rbx,%rsi
prim_bufloop:
 test %rdx,%rdx
 jz prim_bufdone
 mov $1,%eax
 syscall
 cmp $-4,%rax
 je prim_bufloop
 test %rax,%rax
 jle fail
 sub %rax,%rdx
 add %rax,%rsi
 jmp prim_bufloop
prim_bufdone:
 mov %r12,%rax
 jmp integer
prim_byte:
 mov %rdi,%rax
 call number
 cmp $255,%rax
 ja fail
 push %rax
 mov $1,%edi
 cmp $EMIT,%rbp
 je prim_wbyte
 mov %rsi,%rax
 call number
 mov %rax,%rdi
prim_wbyte:
 mov %rsp,%rsi
 mov $1,%edx
 mov $1,%eax
 syscall
 cmp $-4,%rax
 je prim_wbyte
 pop %rcx
 cmp $EMIT,%rbp
 jne integer
 cmp $1,%rax
 jne fail
 mov %rcx,%rax
 jmp integer
prim_exit:
 mov %rdi,%rax
 call number
 mov %rax,%rdi
 jmp exit_status
prim_close:
 mov %rdi,%rax
 call number
 mov %rax,%rdi
 mov $3,%eax
 jmp prim_sys
prim_open:
 call pathcheck
 mov %rsi,%rax
 call number
 mov %rax,%rsi
 mov -24(%r13),%rax
 call number
 mov %rax,%rdx
 mov $2,%eax
 jmp prim_sys
prim_mkdir:
 call pathcheck
 mov %rsi,%rax
 call number
 mov %rax,%rsi
 mov $83,%eax
 jmp prim_sys
prim_paths:
 call pathcheck
 mov %rdi,%rbx
 mov %rsi,%rdi
 call pathcheck
 mov %rdi,%rsi
 mov %rbx,%rdi
 mov $82,%eax
 cmp $RENAME,%rbp
 je prim_sys
 mov $88,%eax
 jmp prim_sys
prim_unlink:
 call pathcheck
 mov $87,%eax
prim_sys:
 syscall
 jmp integer
prim_getenv:
 call pathcheck
 mov environ,%rdx
env_loop:
 mov (%rdx),%rsi
 test %rsi,%rsi
 jz return_nil
 xor %ecx,%ecx
env_cmp:
 cmp %rax,%rcx
 je env_eq
 mov (%rdi,%rcx),%bl
 cmp (%rsi,%rcx),%bl
 jne env_next
 inc %rcx
 jmp env_cmp
env_eq:
 cmpb $61,(%rsi,%rcx)
 jne env_next
 lea 1(%rsi,%rcx),%rdi
 jmp cstring
env_next:
 add $8,%rdx
 jmp env_loop
prim_readfile:
 call pathcheck
readfile:
 push %rbx
 push %rbp
 xor %esi,%esi
 mov $2,%eax
 syscall
 test %rax,%rax
 js cannot_open
 mov %rax,%rbx
 mov %rax,%rdi
 mov $2,%edx
 mov $8,%eax
 syscall
 test %rax,%rax
 js fail
 cmp $536870912,%rax
 jae fail
 mov %rax,%rsi
 call strspace
 mov %rax,%rbp
 xor %esi,%esi
 xor %edx,%edx
 mov $8,%eax
 syscall
 test %rax,%rax
 js fail
 lea 4(%rbp),%rsi
 mov -4(%rbp),%rdx
readfile_loop:
 test %rdx,%rdx
 jz readfile_close
 xor %eax,%eax
 syscall
 cmp $-4,%rax
 je readfile_loop
 test %rax,%rax
 jle fail
 add %rax,%rsi
 sub %rax,%rdx
 jmp readfile_loop
readfile_close:
 mov $3,%eax
 syscall
 test %rax,%rax
 js fail
 mov %rbp,%rax
 pop %rbp
 pop %rbx
 ret
prim_load:
 call pathcheck
 mov %rdi,%rbx
 mov filepath,%rsi
 test %rsi,%rsi
 jz load_run
 cmpb $47,(%rdi)
 je load_run
 xor %ecx,%ecx
 xor %r14d,%r14d
load_prefix:
 mov (%rsi,%rcx),%dl
 inc %rcx
 cmp $47,%dl
 jne load_scan
 mov %rcx,%r14
load_scan:
 test %dl,%dl
 jnz load_prefix
 mov -8(%rbx),%rsi
 add %r14,%rsi
 call strspace
 lea 4(%rax),%r12
 mov %r12,%rdi
 mov filepath,%rsi
 mov %r14,%rcx
 rep movsb
 mov %rbx,%rsi
 mov -8(%rbx),%rcx
 rep movsb
 mov %r12,%rdi
load_run:
 call runfile
 jmp return_nil
runfile:
 incq loaddepth
 cmpq $64,loaddepth
 ja fail
 pushq filepath
 mov %rdi,filepath
 call readfile
 lea 4(%rax),%rdi
 mov -4(%rax),%rsi
 add %rdi,%rsi
 call runsource
 popq filepath
 decq loaddepth
 ret
runsource:
 push %r14
 push %r15
 pushq framebase
 pushq depth
 movq $0,depth
 mov bindtop,%rax
 mov %rax,framebase
 mov %rdi,%r15
 mov %rsi,%r14
 sub %rdi,%rsi
 cmp $2,%rsi
 jb runforms
 cmpw $8483,(%r15)
 jne runforms
skip_shebang:
 inc %r15
 cmp %r14,%r15
 jae runforms
 cmpb $10,(%r15)
 jne skip_shebang
runforms:
 call peek
 test %eax,%eax
 jz runend
 call readform
 mov %rax,%rdi
 call eval
 jmp runforms
runend:
 popq depth
 popq framebase
 pop %r15
 pop %r14
 ret
fork_process:
 mov $57,%eax
 syscall
 test %rax,%rax
 js fail
 ret
wait_process:
 mov %rax,%rdi
 push $0
 mov %rsp,%rsi
 xor %edx,%edx
 xor %r10d,%r10d
wait_again:
 mov $61,%eax
 syscall
 cmp $-4,%rax
 je wait_again
 cmp %rdi,%rax
 jne fail
 pop %rax
 mov %eax,%edx
 and $127,%edx
 jz wait_normal
 lea 128(%rdx),%eax
 jmp integer
wait_normal:
 shr $8,%eax
 jmp integer
sp_child:
 call fork_process
 jnz wait_process
 call sp_begin
 xor %edi,%edi
 jmp exit_status
prim_run:
 call pathcheck
 mov %rsi,%rbx
 mov %rdi,%r12
 push $0
 mov %rsp,%r14
 # Push argv on the stack, then reverse its entries into execve order.
 push %rdi
run_arg:
 test %rbx,%rbx
 jz run_reverse
 take %rbx,%rdi
 call pathcheck
 push %rdi
 mov %r14,%rax
 sub %rsp,%rax
 cmp $131072,%rax
 ja fail
 jmp run_arg
run_reverse:
 lea -8(%r14),%rax
 mov %rsp,%rdx
run_swap:
 cmp %rax,%rdx
 jae run_fork
 mov (%rax),%rcx
 mov (%rdx),%rdi
 mov %rdi,(%rax)
 mov %rcx,(%rdx)
 add $8,%rdx
 sub $8,%rax
 jmp run_swap
run_fork:
 call fork_process
 jnz run_wait
 mov %rsp,%rsi
 mov environ,%rdx
 mov %r12,%rdi
 mov $59,%eax
 syscall
 jmp fail
run_wait:
 lea 8(%r14),%rsp
 jmp wait_process
prim_directory:
 call pathcheck
 mov $65536,%esi
 mov $2,%eax
 syscall
 cmp $-2,%rax
 je return_nil
 test %rax,%rax
 js fail
 mov %rax,%r14
 sub $4096,%rsp
 push $0
dir_read:
 mov %r14,%rdi
 lea 8(%rsp),%rsi
 mov $4096,%edx
 mov $217,%eax
 syscall
 cmp $-4,%rax
 je dir_read
 test %rax,%rax
 js fail
 jz dir_close
 lea 8(%rsp),%r15
 lea (%r15,%rax),%r12
dir_entry:
 cmp %r12,%r15
 jae dir_read
 lea 19(%r15),%rdi
 movzwl 16(%r15),%eax
 add %rax,%r15
 cmpb $46,(%rdi)
 jne dir_name
 cmpb $0,1(%rdi)
 je dir_entry
 cmpw $46,1(%rdi)
 je dir_entry
dir_name:
 call cstring
 mov %rax,%rbx
 mov %rsp,%rbp
dir_insert:
 mov (%rbp),%rsi
 test %rsi,%rsi
 jz dir_prepend
 mov -2(%rsi),%rdi
 xor %ecx,%ecx
dir_compare:
 movzbl 4(%rbx,%rcx),%eax
 cmp 4(%rdi,%rcx),%al
 jb dir_prepend
 ja dir_advance
 inc %rcx
 test %al,%al
 jnz dir_compare
dir_advance:
 lea 6(%rsi),%rbp
 jmp dir_insert
dir_prepend:
 mov %rbx,%rdi
 call cons
 mov %rax,(%rbp)
 jmp dir_entry
dir_close:
 mov %r14,%rdi
 mov $3,%eax
 syscall
 test %rax,%rax
 js fail
 pop %rax
 add $4096,%rsp
 ret

# Tables share intern order. Each symbol record occupies 32 bytes.
.equ NIL,0
.equ TRUE_OP,32
.equ QUOTE,64
.equ IF,96
.equ DEFUN,128
.equ CONS,160
.equ CAR,192
.equ CDR,224
.equ ATOM,256
.equ EQ,288
.equ ADD,320
.equ SUB,352
.equ MUL,384
.equ DIV,416
.equ MOD,448
.equ LT,480
.equ EMIT,512
.equ BEGIN,544
.equ WHILE,576
.equ LET,608
.equ SETQ,640
.equ DEFINE,672
.equ AND_OP,704
.equ OR_OP,736
.equ COND,768
.equ CASE_OP,800
.equ WHEN,832
.equ UNLESS,864
.equ LIST,896
.equ NOT_OP,928
.equ NUMEQ,960
.equ SLT,992
.equ SDIV,1024
.equ SMOD,1056
.equ BAND,1088
.equ BOR,1120
.equ BXOR,1152
.equ SHIFT,1184
.equ SETCAR,1216
.equ SETCDR,1248
.equ INTP,1280
.equ SYMBOLP,1312
.equ STRINGP,1344
.equ STRLEN,1376
.equ STRREF,1408
.equ LISTSTR,1440
.equ SYMSTR,1472
.equ STRSYM,1504
.equ GENSYM,1536
.equ OPEN,1568
.equ CLOSE,1600
.equ READFILE,1632
.equ WRITEBYTE,1664
.equ SUBSTR,1696
.equ WRITEBUF,1728
.equ EXIT,1760
.equ LOAD,1792
.equ RUNPROGRAM,1824
.equ DIRECTORY,1856
.equ MKDIR,1888
.equ RENAME,1920
.equ SYMLINK,1952
.equ UNLINK,1984
.equ GETENV,2016
.equ INCHILD,2048
.equ DEFALIAS,2080
.equ ELSE_OP,2112
.equ DOT,2144
.equ ARGV,2176
.equ LITERAL_NIL,2208
.section .rodata
symnames:
 .asciz "nil"
 .asciz "t"
 .asciz "quote"
 .asciz "if"
 .asciz "defun"
 .asciz "cons"
 .asciz "car"
 .asciz "cdr"
 .asciz "atom"
 .asciz "eq"
 .asciz "+"
 .asciz "-"
 .asciz "*"
 .asciz "/"
 .asciz "%"
 .asciz "<"
 .asciz "emit"
 .asciz "begin"
 .asciz "while"
 .asciz "let"
 .asciz "setq"
 .asciz "define"
 .asciz "and"
 .asciz "or"
 .asciz "cond"
 .asciz "case"
 .asciz "when"
 .asciz "unless"
 .asciz "list"
 .asciz "not"
 .asciz "="
 .asciz "signed<"
 .asciz "signed/"
 .asciz "mod"
 .asciz "bit-and"
 .asciz "bit-or"
 .asciz "bit-xor"
 .asciz "shift"
 .asciz "setcar"
 .asciz "setcdr"
 .asciz "integer?"
 .asciz "symbol?"
 .asciz "string?"
 .asciz "string-length"
 .asciz "string-ref"
 .asciz "list->string"
 .asciz "symbol->string"
 .asciz "string->symbol"
 .asciz "gensym"
 .asciz "open"
 .asciz "close"
 .asciz "read-file-bytes"
 .asciz "write-byte"
 .asciz "substring"
 .asciz "write-buffer"
 .asciz "exit"
 .asciz "load"
 .asciz "run-program"
 .asciz "directory"
 .asciz "mkdir"
 .asciz "rename"
 .asciz "symlink"
 .asciz "unlink"
 .asciz "getenv"
 .asciz "in-child"
 .asciz "defalias"
 .asciz "else"
 .asciz "."
 .asciz "argv"
 .byte 0
charnames:
 .asciz "space"
 .asciz "newline"
 .asciz "tab"
 .asciz "return"
 .asciz "nul"
 .asciz "alarm"
 .asciz "backspace"
 .asciz "escape"
 .asciz "delete"
 .byte 0
charcodes:
 .byte 32,10,9,13,0,7,8,27,127
gensym_text:
 .asciz "#:g"
error_msg:
 .asciz "zero-lisp: invalid input or resource limit\n"
unbound_msg: .asciz ": unbound name\n"
undefined_msg: .asciz ": undefined function\n"
open_msg: .asciz ": cannot open\n"
integer_msg: .asciz "expected integer\n"
string_msg: .asciz "expected string\n"
pair_msg: .asciz "expected list element\n"
arity_msg: .asciz "wrong number of arguments\n"
division_msg: .asciz "division by zero\n"
.align 8
# Handler, minimum arity, maximum arity, special-form flag.
.macro operator handler,lo,hi,special
 .long \handler
 .byte \lo,\hi,\special,0
.endm
operators:
 operator fail,0,0,0  # nil
 operator fail,0,0,0  # t
 operator sp_quote,0,0,1  # quote
 operator sp_if,0,0,1  # if
 operator sp_def,0,0,1  # defun
 operator cons,2,2,0  # cons
 operator prim_car,1,1,0  # car
 operator prim_cdr,1,1,0  # cdr
 operator prim_atom,1,1,0  # atom
 operator prim_eq,2,2,0  # eq
 operator prim_fold,1,255,0  # +
 operator prim_math,1,2,0  # -
 operator prim_fold,1,255,0  # *
 operator prim_math,2,2,0  # /
 operator prim_math,2,2,0  # %
 operator prim_math,2,2,0  # <
 operator prim_byte,1,1,0  # emit
 operator sp_begin,0,0,1  # begin
 operator sp_while,0,0,1  # while
 operator sp_let,0,0,1  # let
 operator sp_set,0,0,1  # setq
 operator sp_set,0,0,1  # define
 operator sp_bool,0,0,1  # and
 operator sp_bool,0,0,1  # or
 operator sp_cond,0,0,1  # cond
 operator sp_cond,0,0,1  # case
 operator sp_if,0,0,1  # when
 operator sp_if,0,0,1  # unless
 operator prim_list,0,255,0  # list
 operator prim_not,1,1,0  # not
 operator prim_math,2,2,0  # =
 operator prim_math,2,2,0  # signed<
 operator prim_math,2,2,0  # signed/
 operator prim_math,2,2,0  # mod
 operator prim_math,2,2,0  # bit-and
 operator prim_math,2,2,0  # bit-or
 operator prim_math,2,2,0  # bit-xor
 operator prim_math,2,2,0  # shift
 operator prim_setpair,2,2,0  # setcar
 operator prim_setpair,2,2,0  # setcdr
 operator prim_intp,1,1,0  # integer?
 operator prim_symp,1,1,0  # symbol?
 operator prim_strp,1,1,0  # string?
 operator prim_strlen,1,1,0  # string-length
 operator prim_strref,2,2,0  # string-ref
 operator prim_liststr,1,1,0  # list->string
 operator prim_symstr,1,1,0  # symbol->string
 operator prim_strsym,1,1,0  # string->symbol
 operator prim_gensym,0,0,0  # gensym
 operator prim_open,3,3,0  # open
 operator prim_close,1,1,0  # close
 operator prim_readfile,1,1,0  # read-file-bytes
 operator prim_byte,2,2,0  # write-byte
 operator prim_range,3,3,0  # substring
 operator prim_range,4,4,0  # write-buffer
 operator prim_exit,1,1,0  # exit
 operator prim_load,1,1,0  # load
 operator prim_run,2,2,0  # run-program
 operator prim_directory,1,1,0  # directory
 operator prim_mkdir,2,2,0  # mkdir
 operator prim_paths,2,2,0  # rename
 operator prim_paths,2,2,0  # symlink
 operator prim_unlink,1,1,0  # unlink
 operator prim_getenv,1,1,0  # getenv
 operator sp_child,0,0,1  # in-child
 operator sp_def,0,0,1  # defalias
 operator fail,0,0,0  # else
 operator fail,0,0,0  # .
 operator fail,0,0,0  # argv
.data
.align 8
textnext: .quad texts
bump: .quad cells
celllimit: .quad cells+4194304
pendingtop: .quad pending
framebase: .quad bindings
bindtop: .quad bindings
maxdepth: .quad 2048
.bss
.align 16
cells: .zero 536870912
cellsend:
marks: .zero 33554432
kinds: .zero 33554432
pending: .zero 268435456
texts: .zero 536870912
textend:
symtab: .zero 16777216
bindings: .zero 262144
bindend:
buckets: .zero 262144
inputbuf: .zero 1048577
inputend:
.align 8
stacktop: .zero 8
freelist: .zero 8
symnext: .zero 8
depth: .zero 8
loaddepth: .zero 8
filepath: .zero 8
environ: .zero 8
