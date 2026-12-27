"""Instrument normal Win64 guest calls in pinned lift64 output."""
import re

SITE = re.compile(
    rb'push64\(c, (0x[0-9a-f]+ULL)\); (rt_call\(c, [^;]+\);) '
    rb'if \(c->halted\) (return;|\{ rt_seh_pop\(_seh_slot\); return; \})')


def rewrite(source):
    def checked(match):
        nr, call, leave = match.groups()
        # A RET updates rip even when the saved return address changed.
        # Redispatch without pushing another return address. Once a RET
        # consumes an outer frame, let that frame check its own continuation.
        return (b'{ const uint64_t resume_sp = c->rsp; push64(c, ' + nr + b'); ' + call +
                b' while (!c->halted && c->rip != ' + nr +
                b' && c->rsp <= resume_sp) { rt_call(c, c->rip); }'
                b' if (c->halted || c->rip != ' + nr + b') ' + leave + b' }')
    result, count = SITE.subn(checked, source)
    if count != source.count(b'rt_call(c, '):
        raise ValueError('unrecognized normal call in lifted code')
    return result, count
