/* A tiny stack-machine interpreter run inside the emulator: structs,
   switch tables, function pointers and recursion. Computes a few
   programs and prints their results. */
#include "rt.h"

enum op { PUSH, ADD, SUB, MUL, DUP, SWAP, JZ, JMP, CALL, RET, PRINT, HALT, OVER, DROP, LT };

struct insn {
    enum op op;
    int32_t arg;
};

struct vm {
    int32_t stack[64], rstack[64];
    int sp, rsp;
};

static int run(struct vm *m, const struct insn *code) {
    int pc = 0, steps = 0;
    for (;;) {
        const struct insn *in = &code[pc++];
        steps++;
        switch (in->op) {
        case PUSH: m->stack[m->sp++] = in->arg; break;
        case ADD:
            m->sp--;
            m->stack[m->sp - 1] += m->stack[m->sp];
            break;
        case SUB:
            m->sp--;
            m->stack[m->sp - 1] -= m->stack[m->sp];
            break;
        case MUL:
            m->sp--;
            m->stack[m->sp - 1] *= m->stack[m->sp];
            break;
        case LT:
            m->sp--;
            m->stack[m->sp - 1] = m->stack[m->sp - 1] < m->stack[m->sp];
            break;
        case DUP:
            m->stack[m->sp] = m->stack[m->sp - 1];
            m->sp++;
            break;
        case OVER:
            m->stack[m->sp] = m->stack[m->sp - 2];
            m->sp++;
            break;
        case DROP: m->sp--; break;
        case SWAP: {
            int32_t t = m->stack[m->sp - 1];
            m->stack[m->sp - 1] = m->stack[m->sp - 2];
            m->stack[m->sp - 2] = t;
            break;
        }
        case JZ:
            if (!m->stack[--m->sp]) pc = in->arg;
            break;
        case JMP: pc = in->arg; break;
        case CALL:
            m->rstack[m->rsp++] = pc;
            pc = in->arg;
            break;
        case RET: pc = m->rstack[--m->rsp]; break;
        case PRINT:
            put_int(m->stack[--m->sp]);
            put_char('\n');
            break;
        case HALT: return steps;
        }
    }
}

/* fib(n) by recursion: CALL 3 with n on the stack. */
static const struct insn fib[] = {{PUSH, 24},        {CALL, 3}, {HALT, 0},
                                  /* 3: */ {DUP, 0}, {PUSH, 2}, {LT, 0},   {JZ, 8},   {RET, 0},
                                  /* 8: */ {DUP, 0}, {PUSH, 1}, {SUB, 0},  {CALL, 3}, {SWAP, 0},
                                  {PUSH, 2},         {SUB, 0},  {CALL, 3}, {ADD, 0},  {RET, 0}};

/* 12! by a loop. Stack: acc n. */
static const struct insn fact[] = {{PUSH, 1},           {PUSH, 12},
                                   /* 2: */ {DUP, 0},   {JZ, 11},   {SWAP, 0}, {OVER, 0}, {MUL, 0},
                                   {SWAP, 0},           {PUSH, 1},  {SUB, 0},  {JMP, 2},
                                   /* 11: */ {DROP, 0}, {PRINT, 0}, {HALT, 0}};

typedef int32_t (*binop)(int32_t, int32_t);
static int32_t gcd(int32_t a, int32_t b) { return b ? gcd(b, a % b) : a; }
static int32_t lcm(int32_t a, int32_t b) { return a / gcd(a, b) * b; }
static int32_t pw(int32_t a, int32_t b) { return b ? a * pw(a, b - 1) : 1; }

int test_main(void) {
    struct vm m = {0};
    int steps = run(&m, fib);
    put_str("fib(24) = ");
    put_int(m.stack[m.sp - 1]);
    put_str(" in ");
    put_int(steps);
    put_str(" steps\n");

    struct vm m2 = {0};
    put_str("12! = ");
    run(&m2, fact);

    static const binop ops[] = {gcd, lcm, pw};
    static const char *names[] = {"gcd", "lcm", "pow"};
    for (int i = 0; i < 3; i++) {
        put_str(names[i]);
        put_str(i == 2 ? "(12, 3) = " : "(12, 18) = ");
        put_int(ops[i](12, i == 2 ? 3 : 18));
        put_char('\n');
    }
    return m.stack[m.sp - 1] == 46368 ? 0 : 1;
}
