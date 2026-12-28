#pragma once
#include <stddef.h>
void abort(void) __attribute__((noreturn));
void arc4random_buf(void *, size_t);
