#ifndef ASSERT_H
#define ASSERT_H

/* panic(): print message, file, line, then spin forever.
   Always use polled TX — the interrupt system may be broken. */
void panic(const char *msg, const char *file, int line) __attribute__((noreturn));

/* ASSERT macro: evaluates expr; if false, calls panic with location info. */
#define ASSERT(expr)                                                                                                   \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            panic(#expr, __FILE__, __LINE__);                                                                          \
        }                                                                                                              \
    } while (0)

#endif /* ASSERT_H */