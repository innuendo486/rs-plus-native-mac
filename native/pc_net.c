/* Winsock for the online build, and the email sign-in.

   The sandbox lets the game open unix sockets in its run directory and nothing else.
   One of them, $PC_GATEWAY, is gateway.py, which connects to Ubisoft's hosts only.
   A TCP connect() becomes "HOST PORT\n" on that socket; what follows is the game's own
   TLS, which the gateway cannot read. Loopback sockets (curl's socket pair) are unix
   sockets too. Without $PC_GATEWAY every lookup fails, as if the cable were out. */
#define __STDC_WANT_LIB_EXT1__ 1         /* memset_s */
#include <ctype.h>
#include "pc_native.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define P(x) ((void *)(uintptr_t)(x))
#define FAIL(c, e) do { wsa_err = (e); (c)->rax = (uint64_t)-1LL; return; } while (0)
enum { MAX_FD = 4096, MAX_HOST = 1024 };

static _Thread_local int wsa_err;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static char *hosts[MAX_HOST];           /* index -> name; the game sees 198.18.x.y */
static int host_count, next_port = 49152;
static struct { uint8_t used, v6; uint32_t lip, rip; uint16_t lport, rport; } sk[MAX_FD];   /* host byte order */

static int wsa(int e) {
    switch (e) {
    case 0: return 0;
    case EAGAIN: return 10035;
    case EINPROGRESS: return 10035;     /* connect() on a non-blocking socket */
    case EALREADY: return 10037;
    case ENOTSOCK: case EBADF: return 10038;
    case EPROTOTYPE: return 10041;
    case EOPNOTSUPP: return 10045;
    case EAFNOSUPPORT: return 10047;
    case EADDRINUSE: return 10048;
    case ENETDOWN: case EPERM: return 10050;
    case ENETUNREACH: return 10051;
    case ECONNABORTED: return 10053;
    case ECONNRESET: case EPIPE: return 10054;
    case EISCONN: return 10056;
    case ENOTCONN: return 10057;
    case ETIMEDOUT: return 10060;
    case ECONNREFUSED: return 10061;
    case EHOSTUNREACH: return 10065;
    case EINTR: return 10004;
    default: return 10022;
    }
}
static int known(uint64_t s) { return s < MAX_FD && sk[s].used; }
/* An IPv6 socket sees IPv4 addresses in the mapped form, ::ffff:a.b.c.d. */
static void put_sa(int v6, uint64_t dst, uint64_t len, uint32_t ip, uint16_t port) {
    if (v6) {
        uint8_t six[28] = { 23, 0, (uint8_t)(port >> 8), (uint8_t)port, [18] = ip ? 0xff : 0, ip ? 0xff : 0,
                            (uint8_t)(ip >> 24), (uint8_t)(ip >> 16), (uint8_t)(ip >> 8), (uint8_t)ip };
        if (dst) memcpy(P(dst), six, sizeof six);
        if (len) W32(len, sizeof six);
        return;
    }
    struct { uint16_t fam, port; uint32_t ip; uint64_t zero; } sa = { 2, htons(port), htonl(ip), 0 };
    if (dst) memcpy(P(dst), &sa, sizeof sa);
    if (len) W32(len, sizeof sa);
}
static int get_sa(uint64_t src, uint32_t *ip, uint16_t *port) {
    int v6 = R16(src) == 23;
    *port = ntohs(R16(src + 2));
    *ip = ntohl(R32(src + (v6 ? 20 : 4)));
    return !v6 || (!R64(src + 8) && R32(src + 16) == 0xffff0000u) || (!R64(src + 8) && !R64(src + 16));
}
static int nonblocking(int fd) { return fcntl(fd, F_GETFL) & O_NONBLOCK; }
static int unix_socket(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0), one = 1;
    if (fd >= MAX_FD) { close(fd); errno = EMFILE; return -1; }
    if (fd >= 0) setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    return fd;
}
static void loop_path(struct sockaddr_un *un, int port) {
    memset(un, 0, sizeof *un);
    un->sun_family = AF_UNIX;
    snprintf(un->sun_path, sizeof un->sun_path, "loop-%d", port);   /* cwd is the run directory */
}

/* Ask the gateway for a connection. Port 0 only asks whether the host exists. */
static int dial(const char *host, int port) {
    struct sockaddr_un un = { .sun_family = AF_UNIX };
    char line[300], ok = 0;
    int fd = unix_socket(), n = snprintf(line, sizeof line, "%s %d\n", host, port);
    if (fd < 0) return -1;
    snprintf(un.sun_path, sizeof un.sun_path, "%s", getenv("PC_GATEWAY"));
    struct pollfd p = { fd, POLLIN, 0 };
    if (connect(fd, (struct sockaddr *)&un, sizeof un) || write(fd, line, (size_t)n) != n
        || poll(&p, 1, 15000) != 1 || read(fd, &ok, 1) != 1 || ok != '+') {
        close(fd);
        errno = ECONNREFUSED;
        return -1;
    }
    return fd;
}

/* ---- names ---- */
static uint32_t host_ip(const char *name) {
    uint32_t ip = 0;
    char self[256] = "";
    if (!getenv("PC_GATEWAY") || !name || !*name || strlen(name) > 253) return 0;
    for (const char *p = name; *p; p++)
        if (!((*p | 32) >= 'a' && (*p | 32) <= 'z') && !(*p >= '0' && *p <= '9') && *p != '.' && *p != '-') return 0;
    gethostname(self, sizeof self - 1);
    if (!strcasecmp(self, name)) return INADDR_LOOPBACK;            /* this Mac's name stays here */
    pthread_mutex_lock(&mu);
    int i = 0;
    while (i < host_count && strcasecmp(hosts[i], name)) i++;
    if (i == host_count) {
        pthread_mutex_unlock(&mu);
        int fd = dial(name, 0);
        if (fd < 0) return 0;
        close(fd);
        pthread_mutex_lock(&mu);
        for (i = 0; i < host_count && strcasecmp(hosts[i], name); i++) { }
    }
    if (i == host_count && i < MAX_HOST) {
        hosts[host_count++] = strdup(name);
        fprintf(stderr, "[net] host %s\n", name);
    }
    if (i < MAX_HOST) ip = 0xc6120001u + (uint32_t)i;               /* 198.18.0.0/15, reserved for tests */
    pthread_mutex_unlock(&mu);
    return ip;
}
static const char *ip_host(uint32_t ip) {
    uint32_t i = ip - 0xc6120001u;
    return i < (uint32_t)host_count ? hosts[i] : NULL;
}
typedef struct { int32_t flags, family, type, proto; uint64_t len, name, addr, next; } WinAddrInfo;

static void w_getaddrinfo(CPU64 *c, void *ud) {
    const char *node = P(c->rcx), *service = P(c->rdx);
    if (node && strstr(node, "live-core")) {        /* name the live-core client (its resolve caller) */
        static int probe = -1;
        if (probe < 0) probe = getenv("PC_PROBE") != NULL;
        if (probe) fprintf(stderr, "[probe getaddrinfo] %s caller-ret=%llx\n",
                           node, (unsigned long long)R64(c->rsp));
    }
    const WinAddrInfo *hint = P(c->r8);
    struct in_addr num;
    uint32_t ip;
    W64(c->r9, 0);
    if (hint && hint->family == 23) { c->rax = wsa_err = 11001; return; }
    if (!node || !strcmp(node, "localhost")) ip = INADDR_LOOPBACK;
    else if (inet_pton(AF_INET, node, &num) == 1) ip = ntohl(num.s_addr);
    else ip = host_ip(node);
    if (!ip) { c->rax = wsa_err = 11001; return; }
    WinAddrInfo *ai = calloc(1, sizeof *ai);
    ai->family = 2;
    ai->type = hint && hint->type ? hint->type : 1;
    ai->proto = hint && hint->proto ? hint->proto : 6;
    ai->len = 16;
    ai->addr = (uint64_t)(uintptr_t)calloc(1, 16);
    put_sa(0, ai->addr, 0, ip, service ? (uint16_t)atoi(service) : 0);
    if (hint && hint->flags & 2 && node) ai->name = (uint64_t)(uintptr_t)strdup(node);
    W64(c->r9, (uint64_t)(uintptr_t)ai);
    c->rax = 0;
}
static void w_freeaddrinfo(CPU64 *c, void *ud) {
    for (WinAddrInfo *a = P(c->rcx), *n; a; a = n) { n = P(a->next); free(P(a->addr)); free(P(a->name)); free(a); }
}
static void w_gethostbyname(CPU64 *c, void *ud) {
    static _Thread_local struct { uint64_t name, aliases; int16_t type, len; uint32_t pad; uint64_t list; } he;
    static _Thread_local uint64_t ptrs[2], none;
    static _Thread_local uint32_t addr;
    uint32_t ip = host_ip(P(c->rcx));
    if (!ip) { wsa_err = 11001; c->rax = 0; return; }
    addr = htonl(ip);
    ptrs[0] = (uint64_t)(uintptr_t)&addr;
    he.name = c->rcx;
    he.aliases = (uint64_t)(uintptr_t)&none;
    he.type = 2; he.len = 4;
    he.list = (uint64_t)(uintptr_t)ptrs;
    c->rax = (uint64_t)(uintptr_t)&he;
}

/* ---- sockets ---- */
static void w_socket(CPU64 *c, void *ud) {
    if ((int)c->rcx != 2 && (int)c->rcx != 23) FAIL(c, 10047);
    if ((int)c->rdx != 1) FAIL(c, 10050);           /* no UDP through the gateway */
    int fd = unix_socket();
    if (fd < 0) FAIL(c, wsa(errno));
    memset(&sk[fd], 0, sizeof sk[fd]);
    sk[fd].used = 1;
    sk[fd].v6 = (int)c->rcx == 23;
    c->rax = (uint64_t)fd;
}
static void w_closesocket(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    sk[c->rcx].used = 0;
    close((int)c->rcx);
    c->rax = 0;
}
static void w_bind(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    int fd = (int)c->rcx;
    struct sockaddr_un un;
    uint32_t ip;
    uint16_t want;
    if (!get_sa(c->rdx, &ip, &want)) FAIL(c, 10050);
    if (!ip) { sk[fd].lip = 0; c->rax = 0; return; }        /* "any": before an outgoing ConnectEx */
    if (ip != INADDR_LOOPBACK) FAIL(c, 10050);      /* nothing outside may call in */
    pthread_mutex_lock(&mu);
    int port = next_port++;
    pthread_mutex_unlock(&mu);
    loop_path(&un, port);
    if (bind(fd, (struct sockaddr *)&un, sizeof un)) FAIL(c, wsa(errno));
    sk[fd].lip = ip; sk[fd].lport = (uint16_t)port;
    c->rax = 0;
}
static void w_listen(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    if (listen((int)c->rcx, (int)c->rdx)) FAIL(c, wsa(errno));
    c->rax = 0;
}
static void w_accept(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    int fd = accept((int)c->rcx, NULL, NULL), one = 1;
    if (fd < 0) FAIL(c, wsa(errno));
    if (fd >= MAX_FD) { close(fd); FAIL(c, 10024); }
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    sk[fd] = sk[c->rcx];
    sk[fd].rip = INADDR_LOOPBACK;
    put_sa(sk[fd].v6, c->rdx, c->r8, INADDR_LOOPBACK, sk[fd].rport);
    c->rax = (uint64_t)fd;
}
/* Ask the gateway for HOST:PORT. Returns a connected socket or -1 with errno set. */
static void w_connect(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    int fd = (int)c->rcx;
    uint16_t port;
    uint32_t ip;
    if (!get_sa(c->rdx, &ip, &port)) FAIL(c, 10051);
    if (ip == INADDR_LOOPBACK) {
        struct sockaddr_un un;
        loop_path(&un, port);
        if (connect(fd, (struct sockaddr *)&un, sizeof un)) FAIL(c, wsa(errno));
    } else {
        const char *host = ip_host(ip);
        int s = host ? dial(host, port) : -1, fl = nonblocking(fd);
        fprintf(stderr, "[net] connect %s:%d %s\n", host ? host : "(raw address)", port, s < 0 ? "refused" : "ok");
        if (s < 0) FAIL(c, 10061);
        dup2(s, fd);
        close(s);
        if (fl) fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    }
    sk[fd].rip = ip; sk[fd].rport = port;
    if (!sk[fd].lip) { sk[fd].lip = INADDR_LOOPBACK; sk[fd].lport = (uint16_t)(20000 + fd); }
    c->rax = 0;
}
static void w_getsockname(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    put_sa(sk[c->rcx].v6, c->rdx, c->r8, sk[c->rcx].lip, sk[c->rcx].lport);
    c->rax = 0;
}
static void w_getpeername(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    if (!sk[c->rcx].rip) FAIL(c, 10057);
    put_sa(sk[c->rcx].v6, c->rdx, c->r8, sk[c->rcx].rip, sk[c->rcx].rport);
    c->rax = 0;
}
static void w_send(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    ssize_t n = send((int)c->rcx, P(c->rdx), (size_t)(int)c->r8, 0);
    if (n < 0) FAIL(c, wsa(errno));
    c->rax = (uint64_t)n;
}
static void w_recv(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    ssize_t n = recv((int)c->rcx, P(c->rdx), (size_t)(int)c->r8, (int)c->r9 & 2 ? MSG_PEEK : 0);
    if (n < 0) FAIL(c, wsa(errno));
    c->rax = (uint64_t)n;
}
static void w_shutdown(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    if (shutdown((int)c->rcx, (int)c->rdx)) FAIL(c, wsa(errno));
    c->rax = 0;
}
static void w_no_udp(CPU64 *c, void *ud) { FAIL(c, 10050); }
static void w_ioctlsocket(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    int fd = (int)c->rcx, n = 0, fl = fcntl(fd, F_GETFL);
    if ((uint32_t)c->rdx == 0x8004667eu) fcntl(fd, F_SETFL, R32(c->r8) ? fl | O_NONBLOCK : fl & ~O_NONBLOCK);
    else if ((uint32_t)c->rdx == 0x4004667fu) { ioctl(fd, FIONREAD, &n); W32(c->r8, (uint32_t)n); }
    c->rax = 0;
}
static void w_setsockopt(CPU64 *c, void *ud) {       /* tuning only; nothing here changes behaviour */
    if (!known(c->rcx)) FAIL(c, 10038);
    c->rax = 0;
}
static void w_getsockopt(CPU64 *c, void *ud) {
    if (!known(c->rcx)) FAIL(c, 10038);
    uint64_t len = win64_arg_i(c, 4);
    int v = 0;
    socklen_t sl = sizeof v;
    if ((int)c->rdx == 0xffff && (int)c->r8 == 0x1007) {        /* SO_ERROR */
        getsockopt((int)c->rcx, SOL_SOCKET, SO_ERROR, &v, &sl);
        v = wsa(v);
    } else if ((int)c->rdx == 0xffff && (int)c->r8 == 0x1008) v = 1;       /* SO_TYPE: stream */
    else if ((int)c->rdx == 0xffff && ((int)c->r8 & ~3) == 0x1000) v = 65536;    /* buffer sizes */
    if (c->r9 && len && R32(len) >= 4) { W32(c->r9, (uint32_t)v); W32(len, 4); }
    c->rax = 0;
}

/* fd_set: u32 count, pad, u64 sockets[64]. Each socket goes to poll() once: macOS loses
   events when one is listed twice, and curl puts the same one in two sets. */
static void w_select(CPU64 *c, void *ud) {
    uint64_t set[3] = { c->rdx, c->r8, c->r9 }, tv = win64_arg_i(c, 4);
    static const short want[3] = { POLLIN, POLLOUT, 0 }, got[3] = { POLLIN | POLLHUP | POLLERR, POLLOUT, POLLERR };
    struct pollfd p[192];
    uint32_t n = 0, total = 0;
    int ms = tv ? (int32_t)R32(tv) * 1000 + ((int32_t)R32(tv + 4) + 999) / 1000 : -1;
    for (int i = 0; i < 3; i++)
        for (uint32_t k = 0; set[i] && k < R32(set[i]) && k < 64; k++) {
            uint64_t s = R64(set[i] + 8 + k * 8ULL);
            if (!known(s)) FAIL(c, 10038);
            uint32_t at = 0;
            while (at < n && p[at].fd != (int)s) at++;
            if (at == n) p[n++] = (struct pollfd){ (int)s, 0, 0 };
            p[at].events |= want[i];
        }
    if (!n) FAIL(c, 10022);
    if (poll(p, n, ms) < 0) FAIL(c, wsa(errno));
    for (int i = 0; i < 3; i++) {
        if (!set[i]) continue;
        uint32_t keep = 0, had = R32(set[i]);
        for (uint32_t k = 0; k < had && k < 64; k++) {
            uint64_t s = R64(set[i] + 8 + k * 8ULL);
            for (uint32_t at = 0; at < n; at++)
                if (p[at].fd == (int)s && p[at].revents & got[i]) W64(set[i] + 8 + 8ULL * keep++, s);
        }
        W32(set[i], keep);
        total += keep;
    }
    c->rax = total;
}
static void w_get_error(CPU64 *c, void *ud) { c->rax = (uint32_t)wsa_err; }
static void w_set_error(CPU64 *c, void *ud) { wsa_err = (int)c->rcx; }

/* ---- the "ROOT" certificate store: macOS's own list, /etc/ssl/cert.pem ----
   For code that asks Windows for its roots. The Ubiservices requests so far do not: they
   check Ubisoft's servers against a list of the game's own. */
typedef struct { uint32_t type, pad; uint64_t der; uint32_t len, pad2; uint64_t info, store; } CertContext;
static CertContext *certs;
static int cert_count;
static uint8_t cert_info[256];
static void certs_load(void) {
    FILE *f = fopen("/etc/ssl/cert.pem", "r");
    char line[256], *b64 = NULL;
    size_t n = 0;
    uint64_t forever = 0x7fffffffffffffffULL;
    memcpy(cert_info + 72, &forever, 8);            /* NotAfter; OpenSSL checks the real dates */
    if (!f) { fprintf(stderr, "[net] no /etc/ssl/cert.pem\n"); return; }
    certs = calloc(1024, sizeof *certs);
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "-----BEGIN CERT", 15)) { free(b64); b64 = calloc(1, 1 << 16); n = 0; continue; }
        if (!b64) continue;
        if (strncmp(line, "-----END", 8)) {
            for (char *p = line; *p && n < (1 << 16) - 1; p++) if (*p > ' ') b64[n++] = *p;
            continue;
        }
        uint8_t *der = malloc(n);
        uint32_t len = 0, acc = 0;
        int bits = 0;
        for (size_t i = 0; i < n && b64[i] != '='; i++) {
            static const char *abc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            const char *at = strchr(abc, b64[i]);
            acc = acc << 6 | (uint32_t)(at ? at - abc : 0);
            if ((bits += 6) >= 8) der[len++] = (uint8_t)(acc >> (bits -= 8));
        }
        if (cert_count < 1024)
            certs[cert_count++] = (CertContext){ 1, 0, (uint64_t)(uintptr_t)der, len, 0, (uint64_t)(uintptr_t)cert_info, 1 };
        free(b64); b64 = NULL;
    }
    free(b64);
    fclose(f);
    fprintf(stderr, "[net] %d trusted root certificates\n", cert_count);
}
static void w_cert_open(CPU64 *c, void *ud) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    const char *name = P(c->rdx);
    pthread_once(&once, certs_load);
    c->rax = name && !strcasecmp(name, "ROOT") ? 1 : 2;
}
static void w_cert_next(CPU64 *c, void *ud) {
    CertContext *prev = P(c->rdx);
    long i = prev ? prev - certs + 1 : 0;
    c->rax = c->rcx == 1 && i < cert_count ? (uint64_t)(uintptr_t)&certs[i] : 0;
    if (!c->rax) win32_set_last_error(0x80092004);
}
static void w_cert_usage(CPU64 *c, void *ud) { win32_set_last_error(0); c->rax = 0; }      /* no key usage field */
static void w_cert_ext_usage(CPU64 *c, void *ud) {      /* none listed + CRYPT_E_NOT_FOUND = good for all uses */
    if (c->r8) memset(P(c->r8), 0, 16);
    if (c->r9) W32(c->r9, 16);
    win32_set_last_error(0x80092004);
    c->rax = 1;
}
static void w_true(CPU64 *c, void *ud) { c->rax = 1; }

/* ---- sign-in ----
   signin.m asks for an email and password and writes them, one per line, to the pipe
   $PC_SIGNIN_FD. The game's own code sends them (pc_auth_header), and Ubisoft decides
   whether to accept them and what the account may use. They are never logged, and our copy
   is erased when the game has used it: a refused password is not tried again. (The game's
   library repeats a request itself, up to three times, if the connection or server fails.) */
static struct { char text[1024]; char *email, *password; int given; } signin;
static void signin_load(void) {
    const char *s = getenv("PC_SIGNIN_FD");
    size_t n = 0;
    ssize_t r;
    if (!s) return;
    int fd = atoi(s);
    mlock(&signin, sizeof signin);                      /* not in swap */
    while (n < sizeof signin.text - 1 && (r = read(fd, signin.text + n, sizeof signin.text - 1 - n)) > 0) n += (size_t)r;
    close(fd);
    char *rest = signin.text;
    signin.email = strsep(&rest, "\n");
    signin.password = rest ? strsep(&rest, "\n") : NULL;
    signin.given = rest && *signin.email && *signin.password;
    fprintf(stderr, "[net] sign-in details: %s\n", signin.given ? "received" : "none");
}
/* ---- the session from our own sign-in ----
   login/web.py signs in and launch.py passes its lines on through the pipe $PC_CONNECT_FD:
   "user ID NAME", "session JSON" and "ticket TEXT". The game's own session request is
   answered with it here. It is never logged. Old values are kept, since the game may still
   hold a pointer to them. */
static struct { _Atomic(char *) id, name, ticket, session; } account;
static void account_line(char *line) {
    line[strcspn(line, "\r\n")] = 0;
    if (!strncmp(line, "user ", 5)) {
        char *name = line + 5, *id = strsep(&name, " ");
        if (!*id) return;
        account.name = strdup(name && *name ? name : "Player");
        account.id = strdup(id);
    } else if (!strncmp(line, "session ", 8) && line[8]) {
        account.session = strdup(line + 8);     /* the real game's /v3/profiles/sessions object */
        fprintf(stderr, "[net] sign-in: got the Ubisoft session from Ubisoft Connect\n");
    } else if (!strncmp(line, "ticket ", 7) && line[7]) {
        fprintf(stderr, "[net] sign-in: %s ticket from Ubisoft Connect\n", account.ticket ? "new" : "got the");
        account.ticket = strdup(line + 7);
    }
}
static void *account_follow(void *arg) {
    FILE *f = arg;
    char *line = NULL;
    size_t cap = 0;
    while (getline(&line, &cap, f) > 0) account_line(line);
    free(line);
    fclose(f);
    fprintf(stderr, "[net] sign-in: Ubisoft Connect is gone\n");
    return NULL;
}
static void account_load(void) {
    const char *s = getenv("PC_CONNECT_FD");
    FILE *f = s ? fdopen(atoi(s), "r") : NULL;
    char *line = NULL;
    size_t cap = 0;
    pthread_t t;
    if (!f) return;
    setvbuf(f, NULL, _IONBF, 0);
    while (!account.ticket && getline(&line, &cap, f) > 0) account_line(line);
    free(line);
    if (pthread_create(&t, NULL, account_follow, f) == 0) pthread_detach(t);
}

/* UPC answers later: the call returns a positive number and UPC_Update runs the callback. */
static struct { uint64_t fn, arg; int32_t result; } done[64];
static int done_count;
static int32_t upc_later(uint64_t fn, uint64_t arg, int32_t result) {
    static int32_t serial;
    pthread_mutex_lock(&mu);
    int ok = done_count < 64;
    if (ok) { done[done_count].fn = fn; done[done_count].arg = arg; done[done_count++].result = result; }
    int32_t id = ok ? ++serial : -5;
    pthread_mutex_unlock(&mu);
    return id;
}
static void w_upc_update(CPU64 *c, void *ud) {
    for (;;) {
        pthread_mutex_lock(&mu);
        if (!done_count) { pthread_mutex_unlock(&mu); break; }
        uint64_t fn = done[0].fn, arg = done[0].arg;
        int32_t result = done[0].result;
        memmove(done, done + 1, sizeof done[0] * (size_t)--done_count);
        pthread_mutex_unlock(&mu);
        rt_invoke_win64(c, fn, (uint64_t)(int64_t)result, arg, 0, 0, 0, 0);
    }
    c->rax = 0;
}
/* UPC_UserGet(context, user ID or null for the player, UPC_User **out, callback, argument).
   The game asks before it has signed in, when the ID and name are not known yet, and does
   not go on with an empty ID. So with the email sign-in: all zeros, which is nobody's. */
static void w_upc_user_get(CPU64 *c, void *ud) {
    static struct { uint64_t id, name; uint32_t relationship, pad; uint64_t presence; } me;
    const char *id = account.id, *who = P(c->rdx);
    if (id ? who && strcmp(who, id) : who || !signin.given) { c->rax = (uint32_t)-6; return; }   /* not found */
    me.id = (uint64_t)(uintptr_t)(id ? id : "00000000-0000-0000-0000-000000000000");
    me.name = (uint64_t)(uintptr_t)(id ? account.name : "Player");
    if (c->r8) W64(c->r8, (uint64_t)(uintptr_t)&me);
    c->rax = (uint32_t)upc_later(c->r9, win64_arg_i(c, 4), 0);
}
/* The game goes online only if it gets a ticket here. With the email sign-in this text stands
   in for one and is never sent: pc_auth_header replaces it. */
static uint64_t ticket(void) {
    const char *t = account.ticket;
    return (uint64_t)(uintptr_t)(t ? t : signin.given ? "email sign-in" : NULL);
}
static void w_upc_ticket(CPU64 *c, void *ud) { c->rax = ticket(); }
static void w_upc_ticket_ex(CPU64 *c, void *ud) {
    if (c->rdx) W64(c->rdx, ticket());
    c->rax = 0;
}
static void w_upc_no_event(CPU64 *c, void *ud) { c->rax = (uint32_t)-6; }   /* the queue is empty */

/* bool fn_7002ab5100({type, ticket} *, headers *) builds the Authorization header. For the
   PC client's ticket (type 2) use the library's email version instead,
   bool fn_7002ab5700(shared_ptr<string> *email, shared_ptr<string> *password, headers *). */
void fn_7002ab5100(CPU64 *c);
void fn_7002ab5700(CPU64 *c);
void pc_auth_header(CPU64 *c) {
    static atomic_int used;
    struct { uint64_t text, pad, len, cap; } str[2];        /* std::string, not inline */
    struct { uint64_t string, count; } ptr[2];
    if (!signin.given || R32(c->rcx) != 2) { fn_7002ab5100(c); return; }
    if (atomic_exchange(&used, 1)) {
        fprintf(stderr, "[net] sign-in details already used, not sent again\n");
        c->rax = 0;                                         /* "invalid input arguments" */
        c->rip = pop64(c);
        return;
    }
    for (int i = 0; i < 2; i++) {
        const char *t = i ? signin.password : signin.email;
        size_t n = strlen(t);
        str[i].text = (uint64_t)(uintptr_t)t;
        str[i].pad = 0;
        str[i].len = n;
        str[i].cap = n > 16 ? n : 16;                       /* 16 and up: text is a pointer */
        ptr[i].string = (uint64_t)(uintptr_t)&str[i];
        ptr[i].count = 0;                                   /* no owner, never freed */
    }
    c->r8 = c->rdx;
    c->rcx = (uint64_t)(uintptr_t)&ptr[0];
    c->rdx = (uint64_t)(uintptr_t)&ptr[1];
    fn_7002ab5700(c);
    memset_s(signin.text, sizeof signin.text, 0, sizeof signin.text);
    fprintf(stderr, "[net] sign-in details given to the game's login and erased here\n");
}
int pc_signing_in(void) { return signin.given; }

/* PC_NETTRACE=1: every call with its numbers and result, never the data. */
typedef struct { const char *name; RTShimFn fn; } NetCall;
static void w_traced(CPU64 *c, void *ud) {
    const NetCall *t = ud;
    uint64_t a = c->rcx, b = c->rdx, d = c->r8, caller = R64(c->rsp);
    t->fn(c, NULL);
    if (strstr("select WSAGetLastError WSASetLastError UPC_Update UPC_EventNextPoll", t->name)) return;
    fprintf(stderr, "[net] %.3f %s(%llx, %llx, %llx) -> %lld, error %d, from %llx\n",
            (double)clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1e9, t->name, a, b, d, (long long)(int64_t)c->rax, wsa_err, caller);
}

/* What the game asks and how it is answered: address without query and with IDs masked,
   status line, and Ubisoft's error number. Never headers or bodies.

   The native build cannot complete its own POST to /v3/profiles/sessions (its UPC ticket is
   un-gettable), so when the real game's session has been read (account.session) we answer that
   one request locally: the header callback for it is fed a 200 and the body callback the real
   session object, exactly as Ubisoft would. Everything after uses the real ubi_v1 ticket and
   session id, which Ubisoft accepts. Per curl handle we record whether its URL is that endpoint
   and which user-data pointer its body callback writes to, so the callbacks (reached by that
   pointer) know which request to answer. */
void fn_7002bdb380(CPU64 *);            /* curl_easy_setopt(handle, option, value) */
void fn_7002b4b540(CPU64 *);            /* header callback(data, size, count, userdata) */
void fn_7002b4b910(CPU64 *);            /* body callback, the same */

#define NMAP 512
typedef struct { uint64_t key, val; } MapEnt;
static MapEnt hmap[NMAP], dmap[NMAP], wmap[NMAP], imap[NMAP], pmap[NMAP];
/* hmap: handle -> is the sessions endpoint. dmap: user-data -> its handle.
   wmap: handle -> its body user-data. imap: user-data -> we are answering this request.
   pmap: handle -> its URL is a /parameters endpoint (only used by the PC_NET_DUMP debug dump). */
static int net_dump;            /* PC_NET_DUMP: dump /parameters bodies to stderr, to find the live host */
static int startup_trace;
static void map_set(MapEnt *m, uint64_t key, uint64_t val) {
    if (!key) return;
    int slot = -1;
    for (int i = 0; i < NMAP; i++) { if (m[i].key == key) { m[i].val = val; return; } if (slot < 0 && !m[i].key) slot = i; }
    if (slot < 0) slot = (int)(key % NMAP);
    m[slot].key = key; m[slot].val = val;
}
static uint64_t map_get(MapEnt *m, uint64_t key) {
    if (key) for (int i = 0; i < NMAP; i++) if (m[i].key == key) return m[i].val;
    return 0;
}
int pc_session_intercepted(uint64_t easy) {
    pthread_mutex_lock(&mu);
    int local = map_get(hmap, easy) && map_get(imap, map_get(wmap, easy));
    pthread_mutex_unlock(&mu);
    return local;
}
static int session_field_matches(const char *field, const char *value) {
    if (!account.session || !value) return 0;
    char key[64];
    snprintf(key, sizeof key, "\"%s\":\"", field);
    const char *s = strstr(account.session, key);
    if (!s) return 0;
    s += strlen(key);
    const char *end = strchr(s, '"');
    return end && strlen(value) == (size_t)(end - s) && !memcmp(s, value, end - s);
}
static void trace_request_identity(uint64_t list) {
    static int count;
    if (count++ >= 32) return;
    for (int n = 0; list && n < 128; n++, list = R64(list + 8)) {
        const char *s = P(R64(list));
        if (!s) continue;
        if (!strncasecmp(s, "Authorization:", 14)) {
            s += 14; while (*s == ' ') s++;
            int ubi = !strncasecmp(s, "ubi_v1 t=", 9);
            int scheme = !strncasecmp(s, "ubi_v1", 6) ? 1 : !strncasecmp(s, "uplaypc_v1", 10) ? 2 :
                         !strncasecmp(s, "Basic", 5) ? 3 : !strncasecmp(s, "rm_v1", 5) ? 4 : 0;
            fprintf(stderr, "[startup] request identity scheme=%d ubi-ticket=%d matches-session=%d\n",
                    scheme, ubi, ubi && session_field_matches("ticket", s + 9));
        } else if (!strncasecmp(s, "Ubi-SessionId:", 14)) {
            s += 14; while (*s == ' ') s++;
            fprintf(stderr, "[startup] request session-id matches-session=%d\n", session_field_matches("sessionId", s));
        }
    }
}

void pc_curl_setopt(CPU64 *c) {
    uint32_t opt = (uint32_t)c->rdx;
    const char *url = P(c->r8);
    if (opt == 10002 && url) {
        char out[400];
        size_t n = 0, run = 0;
        for (size_t i = 0; url[i] && url[i] != '?' && n < sizeof out - 1; i++) {
            run = isxdigit((unsigned char)url[i]) || url[i] == '-' ? run + 1 : 0;
            out[n++] = run > 6 ? '*' : url[i];
        }
        out[n] = 0;
        fprintf(stderr, "[net] request %s\n", out);
        int isparam = strstr(url, "/parameters") != NULL;
        pthread_mutex_lock(&mu);
        map_set(hmap, c->rcx, strstr(url, "/v3/profiles/sessions") != NULL);
        map_set(pmap, c->rcx, isparam);
        pthread_mutex_unlock(&mu);
        if (net_dump && isparam) fprintf(stderr, "[net] DUMP-FOR %s handle=%llx\n", out, (unsigned long long)c->rcx);
    } else if (opt == 10023 && startup_trace) {
        trace_request_identity(c->r8);
    } else if (opt == 10001 || opt == 10029) {          /* WRITEDATA (body) or HEADERDATA */
        pthread_mutex_lock(&mu);
        map_set(dmap, c->r8, c->rcx);
        if (opt == 10001) map_set(wmap, c->rcx, c->r8);
        pthread_mutex_unlock(&mu);
    }
    fn_7002bdb380(c);
}

/* Call the real callback once, leaving the return address in place so it can be called again. */
static void call_cb(CPU64 *c, uint64_t rsp, void (*fn)(CPU64 *), const char *p, size_t n, uint64_t ud) {
    c->rsp = rsp;
    c->rcx = (uint64_t)(uintptr_t)p;
    c->rdx = 1;
    c->r8 = n;
    c->r9 = ud;
    fn(c);
}

static _Thread_local int status;
void pc_http_header(CPU64 *c) {
    const char *p = P(c->rcx);
    size_t n = c->rdx * c->r8;
    uint64_t hu = c->r9, handle = map_get(dmap, hu), bu = map_get(wmap, handle);
    int sess = handle && map_get(hmap, handle);
    char *js = sess ? account.session : NULL;
    int is_status = n >= 5 && !memcmp(p, "HTTP/", 5);
    if (is_status) {
        pthread_mutex_lock(&mu);
        map_set(imap, hu, js ? 1 : 0);
        if (bu) map_set(imap, bu, js ? 1 : 0);
        pthread_mutex_unlock(&mu);
        if (js) {
            size_t jl = strlen(js);
            /* The SDK header callback obtains the status through its curl
               provider, rather than parsing the HTTP status line. Keep that
               status consistent with the locally supplied session response. */
            uint64_t provider = R64(hu + 0x78);
            pc_wrap_curl_getinfo(R64(R64(provider) + 0x40));
            if (startup_trace) fprintf(stderr, "[startup] session response handle=%llx header-data=%llx body-data=%llx bytes=%zu\n",
                                       (unsigned long long)handle, (unsigned long long)hu, (unsigned long long)bu, jl);
            char cl[64];
            int cln = snprintf(cl, sizeof cl, "Content-Length: %zu\r\n", jl);
            uint64_t rsp = c->rsp;
            call_cb(c, rsp, fn_7002b4b540, "HTTP/1.1 200 OK\r\n", 17, hu);
            call_cb(c, rsp, fn_7002b4b540, "Content-Type: application/json; charset=UTF-8\r\n", 47, hu);
            call_cb(c, rsp, fn_7002b4b540, cl, (size_t)cln, hu);
            call_cb(c, rsp, fn_7002b4b540, "\r\n", 2, hu);
            if (bu) call_cb(c, rsp, fn_7002b4b910, js, jl, bu);
            fprintf(stderr, "[net] sign-in: answered /v3/profiles/sessions with the real Ubisoft session\n");
            c->rax = n;
            return;
        }
        if (n > 12 && n < 200) {
            size_t v = 5;
            while (v < n && p[v] != ' ') v++;
            status = 0;
            for (v++; v < n && isdigit((unsigned char)p[v]); v++) status = status * 10 + p[v] - '0';
            fprintf(stderr, "[net] status %d\n", status);
        }
    } else if (map_get(imap, hu)) {                     /* drop the real headers of an answered request */
        c->rax = n;
        c->rip = pop64(c);
        return;
    }
    fn_7002b4b540(c);
}
void pc_http_body(CPU64 *c) {
    if (map_get(imap, c->r9)) {                         /* already answered locally; drop the real body */
        c->rax = c->rdx * c->r8;
        c->rip = pop64(c);
        return;
    }
    const char *p = P(c->rcx);
    size_t n = c->rdx * c->r8;
    if (net_dump) {                                     /* debug: dump the /parameters response bodies */
        uint64_t handle = map_get(dmap, c->r9);
        if (handle && map_get(pmap, handle)) {
            fprintf(stderr, "[net] DUMP-BODY handle=%llx %zu bytes:\n", (unsigned long long)handle, n);
            fwrite(p, 1, n, stderr);
            fputs("\n[net] DUMP-END\n", stderr);
        }
    }
    const char *e = status >= 400 ? memmem(p, n, "\"errorCode\":", 12) : NULL;
    if (e) {
        int code = 0;
        for (e += 12; e < p + n && (isdigit((unsigned char)*e) || *e == ' '); e++) if (*e != ' ') code = code * 10 + *e - '0';
        fprintf(stderr, "[net] Ubisoft error %d\n", code);
        if (startup_trace) {
            const char *words[] = { "ticket", "Ticket", "session", "Session", "application", "expired", "invalid", "Invalid", "signature", "Signature" };
            fprintf(stderr, "[startup] rejection keywords:");
            for (int i = 0; i < sizeof words / sizeof *words; i++)
                if (memmem(p, n, words[i], strlen(words[i]))) fprintf(stderr, " %s", words[i]);
            fputc('\n', stderr);
        }
    }
    const char *two = status == 200 ? memmem(p, n, "\"twoFactorAuthenticationTicket\":", 32) : NULL;
    if (two) {
        for (two += 32; two < p + n && *two == ' '; two++) {}
        if (two < p + n && *two == '"')                     /* otherwise null */
            fprintf(stderr, "[net] Ubisoft asks for a two-step verification code, which this build cannot give\n");
    }
    fn_7002b4b910(c);
}

void pc_register_net(void) {
#define R(n, f) do { if (trace) { static NetCall t; t = (NetCall){ n, f }; rt_register_shim(n, w_traced, &t); } \
                     else rt_register_shim(n, f, NULL); } while (0)
    int trace = getenv("PC_NETTRACE") != NULL;
    net_dump = getenv("PC_NET_DUMP") != NULL;
    startup_trace = getenv("PC_STARTUP_TRACE") != NULL;
    struct rlimit files = { MAX_FD, MAX_FD };       /* the game allocates sockets in advance */
    setrlimit(RLIMIT_NOFILE, &files);
    signin_load();
    account_load();
    R("socket", w_socket); R("WSASocketA", w_socket); R("closesocket", w_closesocket);
    R("bind", w_bind); R("listen", w_listen); R("accept", w_accept); R("connect", w_connect);
    R("getsockname", w_getsockname); R("getpeername", w_getpeername);
    R("send", w_send); R("recv", w_recv); R("shutdown", w_shutdown);
    R("sendto", w_no_udp); R("recvfrom", w_no_udp);
    R("ioctlsocket", w_ioctlsocket); R("setsockopt", w_setsockopt); R("getsockopt", w_getsockopt);
    R("select", w_select); R("WSAGetLastError", w_get_error); R("WSASetLastError", w_set_error);
    R("getaddrinfo", w_getaddrinfo); R("freeaddrinfo", w_freeaddrinfo); R("FreeAddrInfoW", w_freeaddrinfo);
    R("gethostbyname", w_gethostbyname);
    R("CertOpenSystemStoreA", w_cert_open); R("CertEnumCertificatesInStore", w_cert_next);
    R("CertGetIntendedKeyUsage", w_cert_usage); R("CertGetEnhancedKeyUsage", w_cert_ext_usage);
    R("CertFreeCertificateContext", w_true); R("CertCloseStore", w_true);
    R("UPC_TicketGet", w_upc_ticket); R("UPC_TicketGet_Extended", w_upc_ticket_ex);
    R("UPC_EventNextPoll", w_upc_no_event); R("UPC_Update", w_upc_update); R("UPC_UserGet", w_upc_user_get);
#undef R
}
