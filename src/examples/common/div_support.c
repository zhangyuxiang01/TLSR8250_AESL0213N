/* 极简 32 位除法支持：TC32 工具链没有 libgcc，裸机示例又需要除法/取模 */
unsigned int __udivsi3(unsigned int n, unsigned int d) {
    unsigned int q = 0, r = 0;
    if (d == 0) {
        return 0xFFFFFFFFu;
    }
    for (int i = 31; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) {
            r -= d;
            q |= (1u << i);
        }
    }
    return q;
}

unsigned int __umodsi3(unsigned int n, unsigned int d) {
    if (d == 0) {
        return n;
    }
    return n - __udivsi3(n, d) * d;
}

int __divsi3(int a, int b) {
    unsigned int ua = (a < 0) ? (unsigned int)(-a) : (unsigned int)a;
    unsigned int ub = (b < 0) ? (unsigned int)(-b) : (unsigned int)b;
    unsigned int q = __udivsi3(ua, ub);
    return ((a < 0) ^ (b < 0)) ? -(int)q : (int)q;
}

int __modsi3(int a, int b) {
    if (b == 0) {
        return a;
    }
    return a - __divsi3(a, b) * b;
}
