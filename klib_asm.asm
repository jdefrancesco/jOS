Section .text

global memset
global memcpy
global memmove
global memcmp
global out_byte
global in_byte
global out_word
global in_word
global in_words
global out_words

memset:
	cld
	mov ecx, edx
	mov al, sil
	rep stosb
	ret

memcmp:
	cld
	xor eax, eax
	mov ecx, edx
	repe cmpsb
	setnz al
	ret

; Implement these as one for now
memcpy:
memmove:
	cld
	cmp rsi, rdi
	jae .copy
	mov r8, rsi
	add r8, rdx
	cmp r8, rdi
	jbe .copy

.overlap:
	std
	add rdi, rdx
	add rsi, rdx
	sub rdi, 1
	sub rsi, 1

.copy:
	mov ecx, edx
	rep movsb
	cld
	ret

; void out_byte(uint16_t port (rdi), uint8_t value (rsi))
out_byte:
	mov rdx, rdi
	mov rax, rsi
	out dx, al
	ret

; uint8_t in_byte(uint16_t port (rdi))
in_byte:
	mov rdx, rdi
	in al, dx
	ret

; void out_word(uint16_t port (rdi), uint16_t value (rsi))
out_word:
	mov rdx, rdi
	mov rax, rsi
	out dx, ax
	ret

; uint16_t in_word(uint16_t port (rdi))
in_word:
	mov rdx, rdi
	in ax, dx
	ret

; void in_words(uint16_t port (rdi), void *buffer (rsi), uint32_t count (edx))
; Read count 16-bit words from port into buffer.
in_words:
	mov ecx, edx
	mov rdx, rdi
	mov rdi, rsi
	cld
	rep insw
	ret

; void out_words(uint16_t port (rdi), const void *buffer (rsi), uint32_t count (edx))
; Write count 16-bit words from buffer to port. A loop rather than rep outsw:
; some ATA drives cannot take back-to-back words from rep outsw.
out_words:
	mov ecx, edx
	mov rdx, rdi
	cld
	test ecx, ecx
	jz .done
.next:
	outsw
	dec ecx
	jnz .next
.done:
	ret
