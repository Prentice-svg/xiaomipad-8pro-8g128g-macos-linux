// SPDX-License-Identifier: BSD-2-Clause-Patent
// End-to-end verification & stress probe for PianoFastrpcUserClient on SM8750 (piano).
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum {
    SEL_INVOKE = 0,
    SEL_ALLOC = 1,
    SEL_FREE = 2,
    SEL_SET_OPTION = 5,
    SEL_GET_INFO = 6,
    SEL_MEM_MAP = 8,
    SEL_MEM_UNMAP = 9,
    SEL_END_PROCESS = 10,
};

struct PfUcArg {
    uint64_t ptr;
    uint64_t length;
    int32_t fd;
    uint32_t attr;
};

struct PfUcInvokeIn {
    uint32_t handle;
    uint32_t sc;
    uint32_t n;
    uint32_t pad;
    struct PfUcArg args[32];
};

struct PfUcInvokeOut { int32_t retval; uint32_t pad; };
struct PfUcAllocIn { uint32_t size; uint32_t flags; };
struct PfUcAllocOut { int32_t fd; uint32_t pad; };
struct PfUcFreeIn { int32_t fd; uint32_t pad; };
struct PfUcSimpleIn { uint32_t a; uint32_t b; };
struct PfUcSimpleOut { int32_t rc; uint32_t value; };
struct PfUcMemMapIn { int32_t fd; uint32_t flags; uint64_t offset; uint64_t length; };
struct PfUcMemMapOut { int32_t rc; uint32_t dsp; uint64_t vaddrout; };
struct PfUcMemUnmapIn { int32_t fd; uint32_t pad; uint64_t vaddrout; uint64_t length; };

static uint32_t pf_sc(uint32_t method, uint32_t ins, uint32_t outs) {
    return (method << 24) | ((ins & 0xffu) << 16) | ((outs & 0xffu) << 8);
}

static io_connect_t open_client(void) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("PianoFastrpc"));
    if (!svc) return IO_OBJECT_NULL;
    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    return kr == KERN_SUCCESS ? conn : IO_OBJECT_NULL;
}

static kern_return_t rc_open(io_connect_t conn, const char *name, int32_t *retval,
                             uint32_t *out_handle, uint32_t *out_err, char *dlerr, size_t dlerr_sz) {
    uint32_t name_len = (uint32_t)strlen(name) + 1;
    uint32_t prim_in[2] = {name_len, (uint32_t)dlerr_sz};
    uint32_t prim_out[2] = {0, 0};
    memset(dlerr, 0, dlerr_sz);

    struct PfUcInvokeIn inv = {0};
    inv.handle = 0;
    inv.sc = pf_sc(0, 2, 2);
    inv.n = 4;
    inv.args[0] = (struct PfUcArg){(uint64_t)(uintptr_t)prim_in, sizeof(prim_in), 0, 0};
    inv.args[1] = (struct PfUcArg){(uint64_t)(uintptr_t)name, name_len, 0, 0};
    inv.args[2] = (struct PfUcArg){(uint64_t)(uintptr_t)prim_out, sizeof(prim_out), 0, 0};
    inv.args[3] = (struct PfUcArg){(uint64_t)(uintptr_t)dlerr, dlerr_sz, 0, 0};

    struct PfUcInvokeOut iout = {0, 0};
    size_t iout_sz = sizeof(iout);
    kern_return_t kr = IOConnectCallStructMethod(conn, SEL_INVOKE, &inv, 16 + inv.n * sizeof(struct PfUcArg), &iout, &iout_sz);
    *retval = iout.retval;
    *out_handle = prim_out[0];
    *out_err = prim_out[1];
    return kr;
}

static int do_end_process(io_connect_t conn) {
    struct PfUcSimpleIn ein = {0, 0};
    struct PfUcSimpleOut eout = {0, 0};
    size_t esz = sizeof(eout);
    kern_return_t kr = IOConnectCallStructMethod(conn, SEL_END_PROCESS, &ein, sizeof(ein), &eout, &esz);
    if (kr != KERN_SUCCESS || eout.rc != 0) {
        fprintf(stderr, "end_process failed: kr=0x%x rc=%d\n", kr, eout.rc);
        return -1;
    }
    return 0;
}

static int run_basic(void) {
    io_connect_t conn = open_client();
    if (!conn) { fprintf(stderr, "PianoFastrpc open failed\n"); return 1; }
    printf("open: ok (conn=0x%x)\n", conn);

    for (uint32_t attr = 0; attr < 4; ++attr) {
        struct PfUcSimpleIn in = {attr, 0};
        struct PfUcSimpleOut out = {0, 0};
        size_t sz = sizeof(out);
        kern_return_t kr = IOConnectCallStructMethod(conn, SEL_GET_INFO, &in, sizeof(in), &out, &sz);
        printf("get_info[%u]: kr=0x%x rc=%d val=0x%x\n", attr, kr, out.rc, out.value);
    }

    int32_t retval = 0; uint32_t h = 0, err = 0; char dlerr[256];
    kern_return_t kr = rc_open(conn, "adsp_default_listener", &retval, &h, &err, dlerr, sizeof(dlerr));
    printf("open(adsp_default_listener): kr=0x%x retval=%d handle=%u err=0x%x\n", kr, retval, h, err);
    if (kr != KERN_SUCCESS || retval != 0 || h == 0) {
        IOServiceClose(conn);
        return 2;
    }

    int rc = do_end_process(conn);
    IOServiceClose(conn);
    return rc ? 3 : 0;
}

static int run_serve_test(const char *uri) {
    io_connect_t conn = open_client();
    if (!conn) { fprintf(stderr, "open failed\n"); return 1; }
    int32_t retval = 0; uint32_t h = 0, err = 0; char dlerr[256];
    kern_return_t kr = rc_open(conn, uri, &retval, &h, &err, dlerr, sizeof(dlerr));
    printf("serve_open(%s): kr=0x%x retval=0x%x (%d) handle=%u err=0x%x dlerr=\"%.160s\"\n",
           uri, kr, (unsigned)retval, retval, h, err, dlerr);
    int rc = do_end_process(conn);
    IOServiceClose(conn);
    return (kr == KERN_SUCCESS && rc == 0) ? 0 : 1;
}

static int run_dma_test(int cycles, unsigned hold_ms) {
    io_connect_t conn = open_client();
    if (!conn) { fprintf(stderr, "open failed\n"); return 1; }

    const uint32_t buf_sz = 65536;
    for (int i = 0; i < cycles; ++i) {
        struct PfUcAllocIn ain = {buf_sz, 0};
        struct PfUcAllocOut aout = {-1, 0};
        size_t asz = sizeof(aout);
        kern_return_t kr = IOConnectCallStructMethod(conn, SEL_ALLOC, &ain, sizeof(ain), &aout, &asz);
        if (kr != KERN_SUCCESS || aout.fd <= 0) {
            fprintf(stderr, "cycle %d: alloc failed kr=0x%x fd=%d\n", i, kr, aout.fd);
            IOServiceClose(conn);
            return 2;
        }

        mach_vm_address_t va = 0;
        mach_vm_size_t vlen = 0;
        kr = IOConnectMapMemory64(conn, (uint32_t)aout.fd, mach_task_self(), &va, &vlen, kIOMapAnywhere);
        if (kr != KERN_SUCCESS || !va || vlen < buf_sz) {
            fprintf(stderr, "cycle %d: map memory failed kr=0x%x va=0x%llx len=%llu\n",
                    i, kr, (unsigned long long)va, (unsigned long long)vlen);
            IOServiceClose(conn);
            return 3;
        }
        volatile uint32_t *words = (volatile uint32_t *)(uintptr_t)va;
        words[0] = 0x5049414eu ^ (uint32_t)i;
        words[buf_sz / 4 - 1] = 0x43445350u ^ (uint32_t)i;
        if (words[0] != (0x5049414eu ^ (uint32_t)i) || words[buf_sz / 4 - 1] != (0x43445350u ^ (uint32_t)i)) {
            fprintf(stderr, "cycle %d: WC buffer readback mismatch\n", i);
            IOConnectUnmapMemory64(conn, (uint32_t)aout.fd, mach_task_self(), va);
            IOServiceClose(conn);
            return 4;
        }

        int32_t retval = 0; uint32_t h = 0, err = 0; char dlerr[256];
        kr = rc_open(conn, "adsp_default_listener", &retval, &h, &err, dlerr, sizeof(dlerr));
        if (kr != KERN_SUCCESS || retval != 0 || h == 0) {
            fprintf(stderr, "cycle %d: remotectl.open failed kr=0x%x retval=%d h=%u\n", i, kr, retval, h);
            IOConnectUnmapMemory64(conn, (uint32_t)aout.fd, mach_task_self(), va);
            IOServiceClose(conn);
            return 5;
        }

        struct PfUcMemMapIn min = {aout.fd, 0, 0, buf_sz};
        struct PfUcMemMapOut mout = {0, 0, 0};
        size_t msz = sizeof(mout);
        kern_return_t mkr = IOConnectCallStructMethod(conn, SEL_MEM_MAP, &min, sizeof(min), &mout, &msz);
        printf("cycle %d: mem_map kr=0x%x rc=%d dsp=0x%x va=0x%llx\n",
               i, mkr, mout.rc, mout.dsp, (unsigned long long)mout.vaddrout);
        if (i == 0 && hold_ms > 0) {
            fflush(stdout);
            usleep(hold_ms * 1000u);
        }
        if (mkr == KERN_SUCCESS && mout.rc == 0 && mout.vaddrout != 0) {
            struct PfUcMemUnmapIn uin = {aout.fd, 0, mout.vaddrout, buf_sz};
            struct PfUcSimpleOut uout = {0, 0};
            size_t usz = sizeof(uout);
            kern_return_t ukr = IOConnectCallStructMethod(conn, SEL_MEM_UNMAP, &uin, sizeof(uin), &uout, &usz);
            printf("cycle %d: mem_unmap kr=0x%x rc=%d dsp=0x%x\n", i, ukr, uout.rc, uout.value);
            if (ukr != KERN_SUCCESS || uout.rc != 0) {
                IOConnectUnmapMemory64(conn, (uint32_t)aout.fd, mach_task_self(), va);
                IOServiceClose(conn);
                return 6;
            }
        }

        IOConnectUnmapMemory64(conn, (uint32_t)aout.fd, mach_task_self(), va);
        if (do_end_process(conn)) { IOServiceClose(conn); return 7; }

        struct PfUcFreeIn fin = {aout.fd, 0};
        struct PfUcSimpleOut fout = {0, 0};
        size_t fsz = sizeof(fout);
        kr = IOConnectCallStructMethod(conn, SEL_FREE, &fin, sizeof(fin), &fout, &fsz);
        if (kr != KERN_SUCCESS || fout.rc != 0) {
            fprintf(stderr, "cycle %d: free failed kr=0x%x rc=%d\n", i, kr, fout.rc);
            IOServiceClose(conn);
            return 8;
        }
    }
    IOServiceClose(conn);
    printf("dma_test: %d cycles ok\n", cycles);
    return 0;
}

static int run_kill_test(void) {
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return 1; }
    if (pid == 0) {
        io_connect_t conn = open_client();
        if (!conn) _exit(10);
        struct PfUcAllocIn ain = {65536, 0};
        struct PfUcAllocOut aout = {-1, 0};
        size_t asz = sizeof(aout);
        if (IOConnectCallStructMethod(conn, SEL_ALLOC, &ain, sizeof(ain), &aout, &asz) != KERN_SUCCESS) _exit(11);
        int32_t retval = 0; uint32_t h = 0, err = 0; char dlerr[256];
        if (rc_open(conn, "adsp_default_listener", &retval, &h, &err, dlerr, sizeof(dlerr)) != KERN_SUCCESS) _exit(12);
        // Intentionally hang until parent kills us with SIGKILL.
        pause();
        _exit(0);
    }
    usleep(300 * 1000u);
    kill(pid, SIGKILL);
    int st = 0;
    waitpid(pid, &st, 0);
    usleep(400 * 1000u);
    printf("kill_test: child reaped (status=0x%x)\n", st);
    return WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL ? 0 : 2;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "basic";
    if (!strcmp(mode, "basic")) return run_basic();
    if (!strcmp(mode, "serve")) return run_serve_test(argc > 2 ? argv[2] : "file:///libc++.so.1?libc++&_dom=cdsp");
    if (!strcmp(mode, "dma")) {
        int cycles = argc > 2 ? atoi(argv[2]) : 5;
        unsigned hold_ms = argc > 3 ? (unsigned)atoi(argv[3]) : 2500u;
        return run_dma_test(cycles, hold_ms);
    }
    if (!strcmp(mode, "kill")) return run_kill_test();
    fprintf(stderr, "usage: %s [basic|serve [URI]|dma [CYCLES] [HOLD_MS]|kill]\n", argv[0]);
    return 64;
}
