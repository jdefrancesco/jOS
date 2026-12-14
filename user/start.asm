Section .text 

global start

extern main
extern exitu

; The kernel enters here with rdi = argc, rsi = argv and rsp 16-byte
; aligned, so they pass straight through to main(argc, argv).
start: 
    call main
    call exitu
    jmp $