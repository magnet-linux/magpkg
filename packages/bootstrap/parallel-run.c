/* Freestanding x86-64 Linux helper for Zero recipes, usable before libc exists.
   parallel-run JOBS WIDTH PROGRAM [COMMON_ARG ...] -- [GROUP_ARG ...]
   Each WIDTH-sized group is appended to the common arguments for one invocation. */
enum { SYS_write = 1, SYS_fork = 57, SYS_execve = 59, SYS_exit = 60, SYS_wait4 = 61 };

static long kernel(long number, long first, const void *second, long third)
{
    long result;
    __asm__ volatile ("xor %%r10d, %%r10d\nsyscall" : "=a"(result)
        : "0"(number), "D"(first), "S"(second), "d"(third)
        : "rcx", "r10", "r11", "cc", "memory");
    return result;
}

static void message(const char *text)
{
    long size = 0;
    while (text[size])
        ++size;
    while (size > 0) {
        long written = kernel(SYS_write, 2, text, size);
        if (written == -4)
            continue;
        if (written <= 0)
            return;
        text += written;
        size -= written;
    }
}

static long positive_number(const char *s)
{
    long value = 0;
    while (*s) {
        if (*s < '0' || *s > '9')
            return 0;
        value = value * 10 + (*s++ - '0');
        if (value > 4294967295L)
            return 0;
    }
    return value;
}

static int parallel(long argc, char **argv, char **env)
{
    long split = 4;
    while (split < argc && !(argv[split][0] == '-' && argv[split][1] == '-' && !argv[split][2]))
        ++split;
    if (split >= argc) {
        message("usage: parallel-run JOBS WIDTH PROGRAM [COMMON_ARG ...] -- [GROUP_ARG ...]\n");
        return 2;
    }
    long limit = positive_number(argv[1]), width = positive_number(argv[2]);
    long remaining = argc - split - 1;
    if (!limit || !width || remaining % width) {
        message("parallel-run: expected positive JOBS and WIDTH and complete argument groups\n");
        return 2;
    }
    long count = remaining / width;
    if (!count)
        return 0;
    if (limit > count)
        limit = count;

    long common = split - 3;
    char *args[common + width + 1];
    for (long i = 0; i < common; ++i)
        args[i] = argv[3 + i];
    args[common + width] = 0;

    struct worker { long pid; char **group; };
    struct worker workers[limit];
    long active = 0;
    int failure = 0;
    char **next = argv + split + 1;
    while (active || (count && !failure)) {
        while (!failure && count && active < limit) {
            long pid = kernel(SYS_fork, 0, 0, 0);
            if (!pid) {
                for (long i = 0; i < width; ++i)
                    args[common + i] = next[i];
                kernel(SYS_execve, (long)args[0], args, (long)env);
                message("parallel-run: cannot execute ");
                message(args[0]);
                message("\n");
                return 127;
            }
            if (pid < 0) {
                message("parallel-run: fork failed\n");
                failure = 1;
                break;
            }
            workers[active].pid = pid;
            workers[active].group = next;
            ++active;
            next += width;
            --count;
        }
        if (!active)
            break;
        int status = 0;
        long pid = kernel(SYS_wait4, -1, &status, 0);
        if (pid == -4)
            continue;
        if (pid < 0) {
            message("parallel-run: wait failed\n");
            return 1;
        }
        long slot = 0;
        while (slot < active && workers[slot].pid != pid)
            ++slot;
        if (slot == active) {
            message("parallel-run: unexpected child\n");
            return 1;
        }
        if (status && !failure) {
            failure = (status & 127) ? 128 + (status & 127) : status >> 8;
            message("parallel-run: failed group:");
            for (long i = 0; i < width; ++i) {
                message(" ");
                message(workers[slot].group[i]);
            }
            message("\n");
        }
        --active;
        workers[slot] = workers[active];
    }
    return failure;
}

__asm__(".text\n.globl _start\n_start: mov %rsp,%rdi\ncall run\n");
void run(long *stack)
{
    long argc = *stack;
    char **argv = (char **)(stack + 1);
    int status = parallel(argc, argv, argv + argc + 1);
    kernel(SYS_exit, status, 0, 0);
}
