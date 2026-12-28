#pragma once
/* arm64 macOS: _JBLEN is (14 + 8 + 2) * 2 ints; sigjmp_buf has one more. tests/test_sdk.py compares the size with Apple's. */
typedef int jmp_buf[48];
typedef int sigjmp_buf[49];
int sigsetjmp(sigjmp_buf, int) __attribute__((returns_twice));
void siglongjmp(sigjmp_buf, int) __attribute__((noreturn));
