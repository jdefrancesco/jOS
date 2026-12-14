; syscall.asm - user-space system call stubs.
;
; Convention: rax = system call number, rdi = argument count, rsi = pointer
; to the arguments (copied onto our stack). The result comes back in rax.
; Numbers must match enum syscall_nr_t in the kernel's syscall.h.
Section .text

%define SYS_WRITE          0
%define SYS_SLEEP          1
%define SYS_EXIT           2
%define SYS_WAIT           3
%define SYS_KEYBOARD_READ  4
%define SYS_TOTAL_MEM      5
%define SYS_OPEN           6
%define SYS_READ           7
%define SYS_FSIZE          8
%define SYS_CLOSE          9
%define SYS_FORK           10
%define SYS_EXEC           11
%define SYS_READDIR        12
%define SYS_GETPID         13
%define SYS_PROCINFO       14
%define SYS_CREATE         15
%define SYS_REMOVE         16
%define SYS_FREE_MEM       17
%define SYS_SHUTDOWN       18

; EXPORT These symbolS
global writeu
global sleepu
global exitu
global waitu
global keyboard_readu
global get_total_memoryu
global openu
global readu
global fsizeu
global closeu
global forku
global execu
global readdiru
global getpidu
global procinfou
global createu
global removeu
global freememu
global shutdownu

; syscall0 NR
%macro syscall0 1
    mov eax, %1
    xor edi, edi
    int 0x80
    ret
%endmacro

; syscall1 NR: argument in rdi
%macro syscall1 1
    sub rsp, 8
    mov eax, %1
    mov [rsp], rdi
    mov rdi, 1
    mov rsi, rsp
    int 0x80
    add rsp, 8
    ret
%endmacro

; syscall2 NR: arguments in rdi, rsi
%macro syscall2 1
    sub rsp, 16
    mov eax, %1
    mov [rsp], rdi
    mov [rsp+8], rsi
    mov rdi, 2
    mov rsi, rsp
    int 0x80
    add rsp, 16
    ret
%endmacro

; syscall3 NR: arguments in rdi, rsi, rdx
%macro syscall3 1
    sub rsp, 24
    mov eax, %1
    mov [rsp], rdi
    mov [rsp+8], rsi
    mov [rsp+16], rdx
    mov rdi, 3
    mov rsi, rsp
    int 0x80
    add rsp, 24
    ret
%endmacro

;int64_t writeu(int fd (rdi), const void *buffer (rsi), uint32_t size (rdx));
writeu:            syscall3 SYS_WRITE
sleepu:            syscall1 SYS_SLEEP
exitu:             syscall1 SYS_EXIT
waitu:             syscall2 SYS_WAIT
keyboard_readu:    syscall0 SYS_KEYBOARD_READ
get_total_memoryu: syscall0 SYS_TOTAL_MEM
openu:             syscall1 SYS_OPEN
readu:             syscall3 SYS_READ
fsizeu:            syscall1 SYS_FSIZE
closeu:            syscall1 SYS_CLOSE
forku:             syscall0 SYS_FORK
execu:             syscall2 SYS_EXEC
readdiru:          syscall2 SYS_READDIR
getpidu:           syscall0 SYS_GETPID
procinfou:         syscall2 SYS_PROCINFO
createu:           syscall1 SYS_CREATE
removeu:           syscall1 SYS_REMOVE
freememu:          syscall0 SYS_FREE_MEM
shutdownu:         syscall0 SYS_SHUTDOWN
