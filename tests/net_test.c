/* pc_net.c: what its log may show of an account, and when the session from the sign-in is still good. All data is made up. */
#include "../native/pc_net.c"
#include <assert.h>

const PcLibrary *pc_lib;
void rt_register_shim(const char *n, RTShimFn fn, void *ud) { (void)n; (void)fn; (void)ud; }
uint64_t rt_invoke_win64(CPU64 *c, uint64_t f, uint64_t a, uint64_t b, uint64_t d, uint64_t e, uint64_t g, uint64_t h) { abort(); }
void win32_set_last_error(uint32_t e) { (void)e; }
size_t win32_w16_to_u8(const uint16_t *f, char *t, size_t n) { abort(); }
void pc_queue_done(int fd, uint64_t ov, uint32_t bytes, uint32_t error) { abort(); }
RTLiftedFn pc_watch(uint64_t a, RTLiftedFn with) { return NULL; }
void pc_wrap_curl_getinfo(uint64_t t) { abort(); }
static void nothing(CPU64 *c) { (void)c; }
RTLiftedFn pc_lifted(uint64_t a) { return nothing; }

static char said[1 << 16];
static int real, tube[2];
static void listen_to(void) {
    fflush(stderr);
    real = dup(2);
    pipe(tube);
    dup2(tube[1], 2);
}
static const char *heard(void) {
    fflush(stderr);
    dup2(real, 2); close(real); close(tube[1]);
    ssize_t n = read(tube[0], said, sizeof said - 1);
    close(tube[0]);
    said[n > 0 ? n : 0] = 0;
    return said;
}
#define HAS(what) do { if (!strstr(said, what)) { printf("FAILED line %d: no %s in: %s\n", __LINE__, what, said); exit(1); } } while (0)
#define NOT(what) do { if (strstr(said, what)) { printf("FAILED line %d: %s in: %s\n", __LINE__, what, said); exit(1); } } while (0)

static void report(const char *s) { listen_to(); trace_report("x", s, strlen(s)); heard(); }
static void session(const char *server, const char *end) {
    char line[300];
    snprintf(line, sizeof line, "session {\"ticket\":\"T\",\"serverTime\":\"%s\",\"expiration\":\"%s\"}\n", server, end);
    listen_to(); account_line(line); heard();
}

int main(void) {
    static PcLibrary lib;
    pc_lib = &lib;
    /* addresses of requests */
    CPU64 c = { 0 };
    static const char url[] = "https://public.example.com/v3/users/abcdef12-3456-7890-abcd-ef1234567890/face/feed?x=secret";
    c.rcx = 77; c.rdx = 10002; c.r8 = (uint64_t)(uintptr_t)url;
    listen_to(); pc_curl_setopt(&c); heard();
    HAS("/v3/users/************************************/face/feed"); NOT("abc"); NOT("secret");

    /* reports */
    report("{\"clientIp\":\"10.20.30.4\",\"other\":\"fe80::1:2\",\"third\":\"::1\",\"at\":\"12:30:45\",\"n\":1234567890,\"level\":\"warning\",\"userName\":\"Someone\",\"count\":42}");
    NOT("10.20"); NOT("fe80"); NOT("::1"); NOT("1234567890"); NOT("Someone");
    HAS("12:30:45"); HAS("warning"); HAS("42"); HAS("clientIp");
    report("one\",\"level\":\"info\",\"id\":\"abc");        /* the middle of one: both ends are cut off */
    NOT("one"); NOT("abc"); HAS("info");

    /* the subscription, in pieces of every size */
    static const char answer[] = "{\"type\":\"premium\",\"ownerName\":\"Some \\\"One\\\"\",\"id\":\"0123-abcd\",\"until\":\"2099-01-01T00:00:00Z\",\"list\":[{\"price\":12.5}]}";
    for (size_t cut = 1; cut < sizeof answer - 1; cut++) {
        listen_to();
        for (size_t at = 0; at < sizeof answer - 1; at += cut) subscription_piece(5, answer + at, cut < sizeof answer - 1 - at ? cut : sizeof answer - 1 - at);
        heard();
        HAS("\"type\":\"premium\""); HAS("(future)"); HAS("(above 0)"); NOT("One"); NOT("0123"); NOT("12.5");
        for (int i = 0; i < 8; i++) assert(!answers[i].handle && !answers[i].p);
    }
    listen_to(); subscription_piece(5, answer, 30); subscription_forget(5); subscription_piece(5, answer, sizeof answer - 1); heard();
    HAS("(future)"); NOT("One");

    /* the session: by Ubisoft's clock, not the Mac's */
    assert(!session_now());
    session("2020-01-01T00:00:00.000Z", "2020-01-01T03:00:00.0000000Z");
    assert(session_now() && fabs(session_ends - up_time() - 3 * 3600) < 5);
    session("2020-01-01T03:00:01.000Z", "2020-01-01T03:00:00.000Z");
    listen_to(); assert(!session_now()); assert(!session_now()); heard();
    HAS("has expired"); NOT("\"T\"");
    session("nonsense", "nonsense");
    assert(session_now());
    puts("net: all well");
    return 0;
}
